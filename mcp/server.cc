#include "mcp/server.h"

#include <concepts>
#include <iostream>
#include <jansson.h>
#include <string_view>

namespace kura::mcp {
void Server::Send(json_t* doc) {
  auto* wr = new WriteRequest();
  wr->data = json_dumps(doc, JSON_COMPACT);
  wr->data.append("\n");
  wr->buf = uv_buf_init(wr->data.data(), static_cast<unsigned int>(wr->data.size()));

  int rc = uv_write(&wr->handle, reinterpret_cast<uv_stream_t*>(&stdout_pipe_), &wr->buf, 1,
                    [](uv_write_t* req, int status) {
                      if (status < 0)
                        std::cerr << "mcp write error: " << uv_strerror(status) << '\n';
                      delete reinterpret_cast<WriteRequest*>(req);
                    });
  if (rc < 0) {
    std::cerr << "uv_write failed: " << uv_strerror(rc) << '\n';
    delete wr;
  }
}

static inline void GetExplainInfo(std::vector<jsonrpc::Tool>& tools) {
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

void Server::HandleRequest(const jsonrpc::Request& req) {
  if (!req.id.has_value()) {
    if (req.method == "notifications/initialized") {
      initialized_ = true;
      return;
    }
  }

  if (req.method == "ping") {
    jsonrpc::EmptyResponse response{.id = req.id.value()};
    Send(response);
    return;
  } else if (req.method == "initialize") {
    jsonrpc::InitializeResponse response{.id = req.id.value(),
                                         .value = jsonrpc::InitializeData{
                                             .server_info =
                                                 {
                                                     .name = "kura-mcp",
                                                     .version = "0.1.0",
                                                 },
                                         }};
    Send(response);
    return;
  } else if (req.method == "tools/list") {
    std::vector<jsonrpc::Tool> tools{};
    GetExplainInfo(tools);
    jsonrpc::ToolsListResponse response{.id = req.id.value(),
                                        .value = jsonrpc::ToolsList{
                                            .tools = tools,
                                        }};
    Send(response);
    return;
  }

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
    uv_close(reinterpret_cast<uv_handle_t*>(&srv->stdin_pipe_), nullptr);
    uv_close(reinterpret_cast<uv_handle_t*>(&srv->stdout_pipe_), nullptr);
  }

  std::free(buf->base);
}

Server::Server() :
  loop_(LoopPtr(uv_loop_new())) {
  uv_pipe_init(loop_.get(), &stdin_pipe_, 0);
  stdin_pipe_.data = this;
  uv_pipe_init(loop_.get(), &stdout_pipe_, 0);
  stdout_pipe_.data = this;
}

Server::~Server() = default;

auto Server::Run() -> int {
  if (int rc = uv_pipe_open(&stdin_pipe_, 0); rc < 0) {
    std::cerr << "failed to open stdin pipe: " << uv_strerror(rc);
    return EXIT_FAILURE;
  }

  if (int rc = uv_pipe_open(&stdout_pipe_, 1); rc < 0) {
    std::cerr << "failed to open stdout pipe: " << uv_strerror(rc);
    return EXIT_FAILURE;
  }

  uv_read_start(reinterpret_cast<uv_stream_t*>(&stdin_pipe_), &OnAlloc, &OnRead);

  const int code = uv_run(loop_.get(), UV_RUN_DEFAULT);
  uv_loop_close(loop_.get());
  return code;
}
}  // namespace kura::mcp
