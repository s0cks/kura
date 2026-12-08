#ifndef KURA_MCP_SERVER_H
#define KURA_MCP_SERVER_H

#include <jansson.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <uv.h>

template <typename T>
concept convertible_to_json = requires(T value, json_t* doc) {
  { value >> doc };
};

namespace kura::mcp {
namespace jsonrpc {

struct Request {
  std::optional<json_int_t> id{};
  std::string_view method{};
};

static inline auto DecodeRequest(json_t* doc) -> std::optional<jsonrpc::Request> {
  if (!doc || !json_is_object(doc))
    return std::nullopt;

  json_t* version_node = json_object_get(doc, "jsonrpc");
  if (!version_node || !json_is_string(version_node) || std::string_view(json_string_value(version_node)) != "2.0")
    return std::nullopt;

  json_t* method_node = json_object_get(doc, "method");
  if (method_node && !json_is_string(method_node))
    return std::nullopt;

  json_t* id_node = json_object_get(doc, "id");
  if (!id_node || !json_is_integer(id_node))
    return {{
        std::nullopt,
        method_node ? std::string_view(json_string_value(method_node)) : std::string_view{},
    }};

  return {{
      json_integer_value(id_node),
      method_node ? std::string_view(json_string_value(method_node)) : std::string_view{},
  }};
}

struct Error {
  int code = 0;
  std::string_view message{};

  void operator>>(json_t* doc) const {
    json_object_set(doc, "code", json_integer(code));
    json_object_set(doc, "message", json_string(message.data()));
  }
};

template <convertible_to_json T>
struct Response {
  json_int_t id{};
  T value{};

  void operator>>(json_t* doc) const {
    json_object_set(doc, "jsonrpc", json_string("2.0"));
    json_object_set(doc, "id", json_integer(id));

    json_t* value_node = json_object();
    if (!value_node)
      return;
    value >> value_node;
    json_object_set(doc, "result", value_node);
  }

  void operator>>(json_t* doc) const
    requires std::convertible_to<T, Error>
  {
    json_object_set(doc, "jsonrpc", json_string("2.0"));
    json_object_set(doc, "id", json_integer(id));

    json_t* value_node = json_object();
    if (!value_node)
      return;
    value >> value_node;
    json_object_set(doc, "error", value_node);
  }
};

struct ServerInfo {
  std::string_view name{};
  std::string_view version{};

  void operator>>(json_t* doc) const {
    json_object_set(doc, "name", json_string(name.data()));
    json_object_set(doc, "version", json_string(version.data()));
  }
};

struct InitializeData {
  std::string_view protocol_version = "2025-03-26";
  ServerInfo server_info{};

  void operator>>(json_t* doc) const {
    json_object_set(doc, "protocolVersion", json_string(protocol_version.data()));

    json_t* capabilities = json_object();
    if (!capabilities)
      return;
    json_object_set(doc, "capabilities", capabilities);

    json_t* serverInfo = json_object();
    if (!serverInfo)
      return;
    server_info >> serverInfo;
    json_object_set(doc, "serverInfo", serverInfo);
  }
};

using InitializeResponse = Response<InitializeData>;
}  // namespace jsonrpc

class Server;
using ServerPtr = std::unique_ptr<Server>;

struct LoopDeleter {
  void operator()(uv_loop_t* rhs) const noexcept {
    if (!rhs)
      return;
    uv_loop_delete(rhs);
  }
};

using LoopPtr = std::unique_ptr<uv_loop_t, LoopDeleter>;

struct WriteRequest {
  uv_write_t handle{};
  std::string data{};
  uv_buf_t buf{};
};

class Server {
 private:
  LoopPtr loop_{};
  uv_pipe_t stdin_pipe_{};
  uv_pipe_t stdout_pipe_{};
  std::string read_buffer_{};
  bool initialized_ = false;

  auto loop() -> LoopPtr& {
    return loop_;
  }

  void Send(json_t* doc);
  void HandleRequest(const jsonrpc::Request& req);

  template <convertible_to_json T>
  inline void Send(const T& value) {
    json_t* doc = json_object();
    if (!doc)
      return;
    value >> doc;
    Send(doc);
    json_decref(doc);
  }

  static inline void OnAlloc(uv_handle_t*, size_t suggested_size, uv_buf_t* buf) {
    buf->base = static_cast<char*>(std::malloc(suggested_size));
    buf->len = suggested_size;
  }

  static void OnRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf);

 public:
  explicit Server();
  ~Server();

  auto GetLoop() const -> const LoopPtr& {
    return loop_;
  }

  auto IsInitialized() const -> bool {
    return initialized_;
  }

  auto Run() -> int;

 public:
  static inline auto New() -> ServerPtr {
    return std::make_unique<Server>();
  }
};
}  // namespace kura::mcp

#endif  // KURA_MCP_SERVER_H
