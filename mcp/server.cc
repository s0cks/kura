#include "mcp/server.h"

#include <concepts>
#include <iostream>
#include <jansson.h>
#include <string_view>

namespace kura::mcp {
// void handle_request(McpServer& srv, const json& req) {
//
//     // 2. Resources (e.g., kura://skill, kura://explain/{id})
//     if (method == "resources/list") {
//         send_result(srv, id, {
//             {"resources", json::array({
//                 {
//                     {"uri", "kura://skill"},
//                     {"name", "Kura Language Skill Card"},
//                     {"description", "Concise syntax, MVU architecture, and distinct types reference"},
//                     {"mimeType", "text/plain"}
//                 }
//             })}
//         });
//         return;
//     }
//
//     if (method == "resources/read") {
//         const std::string uri = params.value("uri", "");
//         if (uri == "kura://skill") {
//             send_result(srv, id, {
//                 {"contents", json::array({
//                     {
//                         {"uri", uri},
//                         {"mimeType", "text/plain"},
//                         {"text", "# Kura Quick Reference\nPurely functional MVU UI DSL..."}
//                     }
//                 })}
//             });
//         } else {
//             send_error(srv, id, -32602, "Unknown resource URI");
//         }
//         return;
//     }
//
//     // 3. Tools (e.g., kura_explain, kura_check, kura_test)
//     if (method == "tools/list") {
//         send_result(srv, id, {
//             {"tools", json::array({
//                 {
//                     {"name", "kura_explain"},
//                     {"description", "Look up Kura compiler diagnostic or language concept documentation"},
//                     {"inputSchema", {
//                         {"type", "object"},
//                         {"properties", {
//                             {"topic", {
//                                 {"type", "string"},
//                                 {"description", "Error code (e.g. E0001) or concept name"}
//                             }}
//                         }},
//                         {"required", json::array({"topic"})}
//                     }}
//                 }
//             })}
//         });
//         return;
//     }
//
//     if (method == "tools/call") {
//         const std::string name = params.value("name", "");
//         const json args = params.value("arguments", json::object());
//
//         if (name == "kura_explain") {
//             const std::string topic = args.value("topic", "");
//             // Hook into Kura's packed Djot explain database here
//             send_result(srv, id, {
//                 {"content", json::array({
//                     {
//                         {"type", "text"},
//                         {"text", "Explanation for: " + topic}
//                     }
//                 })},
//                 {"isError", false}
//             });
//         } else {
//             send_error(srv, id, -32602, "Unknown tool: " + name);
//         }
//         return;
//     }
//
//     send_error(srv, id, -32601, "Method not found: " + method);
// }
//

//
//
//     if (method == "ping") {
//         send_result(srv, id, json::object());
//         return;
//     }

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

void Server::HandleRequest(const jsonrpc::Request& req) {
  //     const std::string method = req["method"].get<std::string>();
  //     const bool has_id = req.contains("id") && !req["id"].is_null();
  //     const json id = has_id ? req["id"] : json(nullptr);
  //     const json params = req.value("params", json::object());
  //
  //     // Notifications (no id -> must not send a response)
  //     if (!has_id) {
  //         if (method == "notifications/initialized") {
  //             srv.initialized = true;
  //         }
  //         return;
  //     }

  if (req.method == "initialize") {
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
  }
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
