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

#include "jsonrpc.h"

namespace jsonrpc {
struct Request {
  std::optional<jsonrpc::Id> id{};
  std::string_view method{};

  void ToJson(json_t* doc) const {
    if (id.has_value())
      json_object_set_new(doc, "id", json_integer(id.value()));
    json_object_set_new(doc, "method", json_string(method.data()));
  }
};

static inline auto DecodeRequest(json_t* doc) -> std::optional<Request> {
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
}  // namespace jsonrpc

namespace kura::mcp {
struct ServerInfo {
  // TODO(@s0cks): generate this at build time
  std::string_view name = "kura";
  std::string_view version = "0.1.0";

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

  void ToJson(json_t* doc) const {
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

using InitializeResponse = jsonrpc::TemplateResponse<InitializeData>;

struct Tool {
  std::string name{};
  std::string title{};
  std::string description{};
  json_t* input_scheme = nullptr;

  void ToJson(json_t* doc) const {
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

  void ToJson(json_t* doc) const {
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

      tool.ToJson(tool_node);
      json_array_append_new(tools_node, tool_node);
    }
    json_object_set(doc, "tools", tools_node);
  }
};

using ToolsListResponse = jsonrpc::TemplateResponse<ToolsList>;

struct Resource {
  std::string_view uri{};
  std::string_view name{};
  std::string_view title{};
  std::string_view description{};
  std::string_view mime_type{};

  void ToJson(json_t* doc) const {
    json_object_set_new(doc, "uri", json_string(uri.data()));
    json_object_set_new(doc, "name", json_string(name.data()));
    json_object_set_new(doc, "title", json_string(title.data()));
    json_object_set_new(doc, "description", json_string(description.data()));
    json_object_set_new(doc, "mimeType", json_string(mime_type.data()));
  }
};

struct Resources {
  std::string_view result_type = "complete";
  std::vector<Resource> resources{};
  uint64_t ttl = 300000;
  std::string cache_scope = "public";

  void ToJson(json_t* doc) const {
    json_object_set_new(doc, "ttlMs", json_integer(ttl));
    json_object_set_new(doc, "resultType", json_string(result_type.data()));
    json_object_set_new(doc, "cacheScope", json_string(cache_scope.data()));

    json_t* items = json_array();
    for (const auto& resource : resources) {
      json_t* item = json_object();
      resource.ToJson(item);
      json_array_append_new(items, item);
    }
    json_object_set_new(doc, "resources", items);
  }
};

using ResourcesResponse = jsonrpc::TemplateResponse<Resources>;

class Server;
using ServerPtr = std::unique_ptr<Server>;

class Server : public jsonrpc::TemplateServer<jsonrpc::Request> {
 private:
  ServerInfo info_{};
  std::string read_buffer_{};
  bool initialized_ = false;

  void HandleRequest(const jsonrpc::Request& req);

  static void OnRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf);

 protected:
  void ReadStart() override;

 public:
  explicit Server(ServerInfo info = {});
  ~Server() = default;

  auto IsInitialized() const -> bool {
    return initialized_;
  }

 public:
  static inline auto New() -> ServerPtr {
    return std::make_unique<Server>();
  }
};
}  // namespace kura::mcp

#endif  // KURA_MCP_SERVER_H
