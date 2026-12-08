#include "mcp/server.h"

#include <concepts>
#include <iostream>
#include <jansson.h>
#include <string_view>

namespace kura::mcp {
static inline void GetExplainInfo(std::vector<Tool>& tools) {
  json_t* input_scheme = json_object();
  if (input_scheme) {
    json_object_set(input_scheme, "type", json_string("object"));

    json_t* required = json_array();
    if (required) {
      json_array_append(required, json_string("code"));
      json_object_set(input_scheme, "required", required);
    }

    json_t* properties = json_object();
    if (properties) {
      json_t* code = json_object();
      if (code) {
        json_object_set(code, "type", json_string("string"));
        json_object_set(code, "description", json_string("The code to explain"));
        json_object_set(properties, "code", code);
      }
      json_object_set(input_scheme, "properties", properties);
    }
  }
  tools.push_back({
      "explain",
      "explain",
      "Explain an error code",
      input_scheme,
  });
}

Server::Server(ServerInfo info) :
  info_(std::move(info)) {
  Register("initialize", [this](const jsonrpc::Request& req) {
    InitializeResponse response{};
    response.id = req.id.value();
    response.result = InitializeData{
        .server_info = info_,
    };
    Send(response);
    return;
  });
  Register("ping", [this](const jsonrpc::Request& req) {
    jsonrpc::EmptyResponse response{};
    response.id = req.id.value();
    Send(response);
    return;
  });
  Register("tools/list", [this](const jsonrpc::Request& req) {
    ToolsListResponse response{};
    response.id = req.id.value();
    GetExplainInfo(response.result.tools);
    Send(response);
    return;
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
