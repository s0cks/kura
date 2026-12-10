#ifndef KURA_MCP_SERVER_H
#define KURA_MCP_SERVER_H

#include <clang/AST/StmtIterator.h>
#include <jansson.h>
#include <memory>
#include <optional>
#include <rpp/rpp.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <uv.h>
#include <vector>

#include "jsonrpc.h"
#include "mcp/capabilities.h"
#include "mcp/page.h"
#include "mcp/rx.h"
#include "mcp/tools.h"

namespace jsonrpc {
struct Request {
  std::optional<jsonrpc::Id> id{};
  std::string_view method{};
  json_t* params = nullptr;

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

  json_t* params = json_object_get(doc, "params");

  json_t* id_node = json_object_get(doc, "id");
  if (!id_node || !json_is_integer(id_node))
    return {{
        std::nullopt,
        method_node ? std::string_view(json_string_value(method_node)) : std::string_view{},
        params,
    }};

  return {{
      json_integer_value(id_node),
      method_node ? std::string_view(json_string_value(method_node)) : std::string_view{},
      params,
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

struct InitializeData {
  std::string_view protocol_version = "2025-03-26";
  Capabilities capabilities{};
  ServerInfo server_info{};

  void ToJson(json_t* doc) const {
    json_object_set(doc, "protocolVersion", json_string(protocol_version.data()));

    if (auto* capabilities_node = json_object()) {
      capabilities.ToJson(capabilities_node);
      json_object_set_new(doc, "capabilities", capabilities_node);
    }

    json_t* serverInfo = json_object();
    if (!serverInfo)
      return;
    server_info >> serverInfo;
    json_object_set(doc, "serverInfo", serverInfo);
  }
};

using InitializeResponse = jsonrpc::TemplateResponse<InitializeData>;

class Server;
using ServerPtr = std::unique_ptr<Server>;

class Server : public jsonrpc::TemplateServer<jsonrpc::Request> {
  static inline auto GetRequestCursor(const jsonrpc::Request& rhs) -> std::optional<std::string> {
    if (!rhs.params || !json_is_object(rhs.params))
      return std::nullopt;

    if (auto* node = json_object_get(rhs.params, "cursor"); node && json_is_string(node))
      return std::string(json_string_value(node));

    return std::nullopt;
  }

 private:
  ServerInfo info_{};
  std::string read_buffer_{};
  bool initialized_ = false;
  bool stdin_eof_ = false;
  std::unordered_map<jsonrpc::Id, rpp::composite_disposable_wrapper> inflight_{};
  uv::LoopContextPtr loop_ctx_{};
  uv::Scheduler scheduler_;

  void MaybeShutdown();
  void HandleRequest(const jsonrpc::Request& req);
  void HandleNotificationCancelled(const jsonrpc::Id id);
  void HandleCallTool(const jsonrpc::Id& id, const std::string_view name, json_t* args);

  template <typename T, typename R>
  void HandleListCollection(const jsonrpc::Request& req, const Collection<T>& collection) {
    auto disp = rpp::composite_disposable_wrapper::make();
    inflight_[req.id.value()] = disp;
    PaginateAsync<T>(GetLoop().get(), scheduler_, GetRequestCursor(req), /*page_size=*/10, collection) |
        rpp::operators::finally([this, req]() noexcept {
          inflight_.erase(req.id.value());
          MaybeShutdown();
        }) |
        rpp::operators::subscribe(
            disp,
            [this, req](const PageResult<T>& page) {
              Send(page.template ToResponse<R>(req.id.value()));
            },
            [this, req](std::exception_ptr ep) {
              try {
                std::rethrow_exception(ep);
              } catch (const std::invalid_argument& e) {
                // SendError(req_id, -32602, e.what());
              } catch (const std::exception& e) {
                // SendError(req_id, -32603, e.what());
              }
            });
  }

  static void OnRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf);

 protected:
  void ReadStart() override;

 public:
  Server();
  ~Server() = default;

  auto IsInitialized() const -> bool {
    return initialized_;
  }

 public:
  static inline auto New() -> ServerPtr {
    return std::make_unique<Server>();
  }

  static auto Init(const ServerInfo info = {}) -> ServerPtr;
};
}  // namespace kura::mcp

#endif  // KURA_MCP_SERVER_H
