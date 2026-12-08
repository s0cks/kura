#ifndef KURA_MCP_SERVER_H
#define KURA_MCP_SERVER_H

#include <clang/AST/StmtIterator.h>
#include <jansson.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <uv.h>
#include <vector>

template <typename T>
concept convertible_to_json = requires(T value, json_t* doc) {
  { value >> doc };
};

namespace kura::mcp {
struct JsonDeleter {
  void operator()(json_t* doc) const {
    if (!doc)
      return;
    json_decref(doc);
  }
};

using JsonPtr = std::unique_ptr<json_t, JsonDeleter>;

namespace json {
static inline auto NewObject() -> JsonPtr {
  return JsonPtr(json_object());
}
}  // namespace json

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

struct EmptyResponse {
  json_int_t id{};

  void operator>>(json_t* doc) const {
    json_object_set(doc, "jsonrpc", json_string("2.0"));
    json_object_set(doc, "id", json_integer(id));
    json_object_set(doc, "result", json_object());
  }

  void operator>>(JsonPtr& doc) const {
    return operator>>(doc.get());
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

  void operator>>(JsonPtr& doc) const {
    return operator>>(doc.get());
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

struct ToolsCapabilities {
  bool list_changed = true;

  void operator>>(json_t* doc) const {
    json_object_set(doc, "listChanged", json_boolean(list_changed));
  }
};

struct Capabilities {
  ToolsCapabilities tools{};

  void operator>>(json_t* doc) const {
    json_t* tools_node = json_object();
    if (!tools_node)
      return;
    tools >> tools_node;
    json_object_set(doc, "tools", tools_node);
  }
};

struct InitializeData {
  std::string_view protocol_version = "2025-03-26";
  Capabilities capabilities{};
  ServerInfo server_info{};

  void operator>>(json_t* doc) const {
    json_object_set(doc, "protocolVersion", json_string(protocol_version.data()));

    json_t* capabilities_node = json_object();
    if (!capabilities_node)
      return;
    capabilities >> capabilities_node;
    json_object_set(doc, "capabilities", capabilities_node);

    json_t* serverInfo = json_object();
    if (!serverInfo)
      return;
    server_info >> serverInfo;
    json_object_set(doc, "serverInfo", serverInfo);
  }
};

using InitializeResponse = Response<InitializeData>;

struct Tool {
  std::string name{};
  std::string title{};
  std::string description{};
  json_t* input_scheme = nullptr;

  void operator>>(json_t* doc) const {
    json_object_set(doc, "name", json_string(name.data()));
    json_object_set(doc, "title", json_string(title.data()));
    json_object_set(doc, "description", json_string(description.data()));
    if (input_scheme)
      json_object_set(doc, "inputSchema", input_scheme);
  }
};

struct ToolsList {
  std::string result_type = "complete";
  uint64_t ttl = 300000;
  std::string cache_scope = "public";
  std::vector<Tool> tools{};

  void operator>>(json_t* doc) const {
    json_object_set(doc, "resultType", json_string(result_type.data()));
    json_object_set(doc, "ttlMs", json_integer(ttl));
    json_object_set(doc, "cacheScope", json_string(cache_scope.data()));

    json_t* tools_node = json_array();
    if (!tools_node)
      return;

    for (const auto& tool : tools) {
      json_t* tool_node = json_object();
      if (!tool_node)
        return;

      tool >> tool_node;
      json_array_append_new(tools_node, tool_node);
    }
    json_object_set(doc, "tools", tools_node);
  }
};

using ToolsListResponse = Response<ToolsList>;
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

  inline void Send(const JsonPtr& doc) {
    return Send(doc.get());
  }

  inline void Send(const jsonrpc::EmptyResponse& rhs) {
    auto doc = json::NewObject();
    if (!doc)
      return;
    rhs >> doc;
    Send(doc);
  }

  template <convertible_to_json T>
  inline void Send(const T& value) {
    auto doc = json::NewObject();
    if (!doc)
      return;
    value >> doc;
    Send(doc);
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
