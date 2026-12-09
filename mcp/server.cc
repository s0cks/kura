#include "mcp/server.h"

#include <concepts>
#include <iostream>
#include <jansson.h>
#include <string_view>

#include "mcp/prompts.h"
#include "mcp/resources.h"
#include "mcp/tools.h"

namespace kura::mcp {
static ServerInfo server_info{};

auto Server::Init(const ServerInfo info) -> ServerPtr {
  InitTools();
  InitResources();
  InitPrompts();
  server_info = std::move(info);
  return std::make_unique<Server>();
}

static inline auto GetRequestUri(const jsonrpc::Request& rhs) -> std::optional<std::string> {
  if (!rhs.params)
    return std::nullopt;

  if (auto* uri_node = json_object_get(rhs.params, "uri"); uri_node && json_is_string(uri_node))
    return std::string(json_string_value(uri_node));

  return std::nullopt;
}

Server::Server() {
  Register("initialize", [this](const jsonrpc::Request& req) {
    InitializeResponse response{};
    response.id = req.id.value();
    response.result = InitializeData{
        .server_info = server_info,
    };
    return Send(response);
  });
  Register("ping", [this](const jsonrpc::Request& req) {
    jsonrpc::EmptyResponse response{};
    response.id = req.id.value();
    return Send(response);
  });
  // prompts
  Register("prompts/list", [this](const jsonrpc::Request& req) {
    PromptInfoListResponse response{};
    response.id = req.id.value();
    GetAvailablePrompts(response.result);
    return Send(response);
  });
  // tools
  Register("tools/list", [this](const jsonrpc::Request& req) {
    ToolsListResponse response{};
    response.id = req.id.value();
    GetAvailableTools(response.result);
    return Send(response);
  });
  // resources
  Register("resources/list", [this](const jsonrpc::Request& req) {
    ResourceListResponse response{};
    response.id = req.id.value();
    GetAvailableResources(response.result);
    return Send(response);
  });
  Register("resources/read", [this](const jsonrpc::Request& req) {
    ReadResourceResponse response{};
    response.id = req.id.value();

    const auto uri = GetRequestUri(req);
    if (!uri)
      return;  // TODO(@s0cks): invalid request

    if (const auto result = ReadResource(uri.value()))
      response.result = (*result);
    return Send(response);
  });
}

void Server::HandleRequest(const jsonrpc::Request& req) {
  if (!req.id.has_value()) {
    if (req.method == "notifications/initialized") {
      initialized_ = true;
      return;
    }
  }

  const auto route = GetRoute(req);
  if (!route)
    return;

  return (*route)(req);

  // TODO(@s0cks):
  //  - handle invalid messages and methods
  //  - tools/call
  //  - resources/list
  //  - resources/read
}

void Server::OnRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
  auto* srv = static_cast<Server*>(stream->data);
  if (nread > 0) {
    srv->read_buffer_.append(buf->base, static_cast<size_t>(nread));

    size_t pos = 0;
    while ((pos = srv->read_buffer_.find('\n')) != std::string::npos) {
      std::string line = srv->read_buffer_.substr(0, pos);
      srv->read_buffer_.erase(0, pos + 1);

      if (!line.empty() && line.back() == '\r')
        line.pop_back();

      if (line.empty())
        continue;

      json_error_t error{};
      json_t* doc = json_loads(line.data(), 0, &error);
      if (!doc) {
        std::cerr << "failed to parse json" << std::endl;
        continue;
      }

      const auto request = jsonrpc::DecodeRequest(doc);
      if (!request)
        return;
      srv->HandleRequest(*request);
    }
  } else if (nread < 0) {
    if (nread != UV_EOF)
      std::cerr << "stdin read error: " << uv_strerror(static_cast<int>(nread)) << '\n';

    uv_read_stop(stream);
    uv_close(srv->stdin_handle(), nullptr);
    uv_close(srv->stdout_handle(), nullptr);
  }

  std::free(buf->base);
}

void Server::ReadStart() {
  uv_read_start(stdin_stream(), &OnAlloc, &OnRead);
}
}  // namespace kura::mcp
