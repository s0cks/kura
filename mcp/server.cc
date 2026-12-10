#include "mcp/server.h"

#include <concepts>
#include <iostream>
#include <jansson.h>
#include <string_view>

#include "mcp/page.h"
#include "mcp/prompts.h"
#include "mcp/resources.h"
#include "mcp/rx.h"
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

void Server::HandleNotificationCancelled(jsonrpc::Id target_id) {
  if (auto it = inflight_.find(target_id); it != inflight_.end()) {
    it->second.dispose();
    inflight_.erase(it);
  }
}

Server::Server() :
  scheduler_(std::make_shared<uv::LoopContext>(GetLoop().get())) {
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
    if (!req.id.has_value())
      return;
    HandleListCollection<PromptInfo, PromptInfoListResponse>(req, GetPrompts());
  });
  // tools
  Register("tools/list", [this](const jsonrpc::Request& req) {
    if (!req.id.has_value())
      return;
    HandleListCollection<Tool, ToolsListResponse>(req, GetTools());
  });
  Register("tools/call", [this](const jsonrpc::Request& req) {
    // TODO(@s0cks): check name param
    std::string name(json_string_value(json_object_get(req.params, "name")));
    HandleCallTool(req.id.value(), name, json_object_get(req.params, "arguments"));
  });
  // resources
  Register("resources/list", [this](const jsonrpc::Request& req) {
    if (!req.id.has_value())
      return;
    HandleListCollection<Resource, ResourceListResponse>(req, GetResources());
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

using ToolResultResponse = jsonrpc::TemplateResponse<ToolResult>;

void Server::HandleCallTool(const jsonrpc::Id& id, const std::string_view name, json_t* args) {
  const auto result = CallTool(name, args);
  if (!result)
    return;

  ToolResultResponse response{};
  response.id = id;
  response.result = (*result);
  return Send(response);
}

void Server::HandleRequest(const jsonrpc::Request& req) {
  if (!req.id.has_value()) {
    if (req.method == "notifications/initialized") {
      initialized_ = true;
      return;
    }

    if (req.method == "notifications/cancelled" && req.params && json_is_object(req.params)) {
      if (auto* rid = json_object_get(req.params, "requestId"); rid && json_is_integer(rid))
        HandleNotificationCancelled(json_integer_value(rid));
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
    if (!uv_is_closing(srv->stdin_handle()))
      uv_close(srv->stdin_handle(), nullptr);

    srv->stdin_eof_ = true;
    srv->MaybeShutdown();
  }

  std::free(buf->base);
}

void Server::MaybeShutdown() {
  if (!stdin_eof_ || !inflight_.empty())
    return;

  if (loop_ctx_)
    loop_ctx_->Close();

  if (stdout_handle() && !uv_is_closing(stdout_handle()))
    uv_close(stdout_handle(), nullptr);

  uv_walk(
      GetLoop().get(),
      [](uv_handle_t* h, void*) {
        if (!uv_is_closing(h) && uv_has_ref(h))
          std::cerr << "open ref handle: " << uv_handle_type_name(h->type) << '\n';
      },
      nullptr);
}

void Server::ReadStart() {
  uv_read_start(stdin_stream(), &OnAlloc, &OnRead);
}
}  // namespace kura::mcp
