#ifndef JSONRPC_H
#define JSONRPC_H

#include <functional>
#include <jansson.h>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <uv.h>

#ifndef JSONRPC_VERSION
#define JSONRPC_VERSION "2.0"
#endif  // JSONRPC_VERSION

template <typename T>
concept convertible_to_json = requires(const T value, json_t* doc) {
  { value.ToJson(doc) };
};

namespace jsonrpc {
using Id = json_int_t;

template <typename T>
concept is_request = convertible_to_json<T> && requires(const T value) {
  { value.id } -> std::convertible_to<std::optional<Id>>;
  { value.method } -> std::convertible_to<std::string_view>;
};

struct Error {
  int code{};
  std::string message{};

  void ToJson(json_t* doc) const {
    json_object_set_new(doc, "code", json_integer(code));
    json_object_set_new(doc, "message", json_string(message.data()));
  }
};

struct Response {
  Id id{};

  void ToJson(json_t* doc) const {
    json_object_set_new(doc, "id", json_integer(id));
    json_object_set_new(doc, "jsonrpc", json_string(JSONRPC_VERSION));
  }
};

struct EmptyResponse : public Response {
  void ToJson(json_t* doc) const {
    Response::ToJson(doc);
    json_object_set_new(doc, "result", json_object());
  }
};

struct ErrorResponse : Response {
  Error error{};
  json_t* data = nullptr;

  void ToJson(json_t* doc) const {
    Response::ToJson(doc);

    json_t* error_doc = json_object();
    if (error_doc) {
      error.ToJson(error_doc);
      json_object_set_new(doc, "error", error_doc);
    }

    if (data)
      json_object_set_new(doc, "data", data);
  }
};

template <convertible_to_json T>
struct TemplateResponse : Response {
  T result{};

  void ToJson(json_t* doc) const {
    Response::ToJson(doc);

    json_t* result_doc = json_object();
    if (result_doc) {
      result.ToJson(result_doc);
      json_object_set_new(doc, "result", result_doc);
    }
  }
};

struct JsonDeleter {
  void operator()(json_t* doc) const {
    if (!doc)
      return;
    json_decref(doc);
  }
};

using JsonPtr = std::unique_ptr<json_t, JsonDeleter>;

struct LoopDeleter {
  void operator()(uv_loop_t* rhs) const noexcept {
    if (!rhs)
      return;
    uv_loop_delete(rhs);
  }
};

using LoopPtr = std::unique_ptr<uv_loop_t, LoopDeleter>;

template <is_request Request>
class Router {
  struct StringHash {
    using is_transparent = void;
    auto operator()(const std::string_view value) const noexcept -> size_t {
      return std::hash<std::string_view>{}(value);
    }
  };

 public:
  using RouteHandler = std::function<void(const Request&)>;
  using RouteMap = std::unordered_map<std::string, RouteHandler, StringHash, std::equal_to<>>;

 private:
  RouteMap routes_{};

 public:
  Router() = default;
  Router(const Router&) = default;
  Router(Router&&) noexcept = default;
  ~Router() = default;

  void Insert(std::string_view method, RouteHandler handler) {
    routes_.insert_or_assign(std::string(method), std::move(handler));
  }

  [[nodiscard]] auto Search(const std::string_view method) const noexcept -> std::optional<RouteHandler> {
    const auto pos = routes_.find(method);
    if (pos == routes_.end())
      return std::nullopt;
    return pos->second;
  }

  Router& operator=(const Router&) = default;
  Router& operator=(Router&&) noexcept = default;
};

class Server {
  static inline auto NewJsonObject() -> JsonPtr {
    return JsonPtr(json_object());
  }

 private:
  LoopPtr loop_{};
  uv_pipe_t stdin_pipe_{};
  uv_pipe_t stdout_pipe_{};

 protected:
#define PIPE(Name)                                        \
  inline auto Name##_stream() -> uv_stream_t* {           \
    return reinterpret_cast<uv_stream_t*>(&Name##_pipe_); \
  }                                                       \
  inline auto Name##_handle() -> uv_handle_t* {           \
    return reinterpret_cast<uv_handle_t*>(&Name##_pipe_); \
  }

  PIPE(stdin);
  PIPE(stdout);
#undef PIPE

  void Send(json_t* doc);
  virtual void ReadStart() = 0;

  inline void Send(const JsonPtr& doc) {
    return Send(doc.get());
  }

  inline void Send(const EmptyResponse& rhs) {
    auto doc = NewJsonObject();
    if (doc) {
      rhs.ToJson(doc.get());
      return Send(doc);
    }
  }

  template <convertible_to_json T>
  inline void Send(const T& rhs) {
    JsonPtr doc = JsonPtr(json_object());
    if (doc) {
      rhs.ToJson(doc.get());
      return Send(doc);
    }
  }

  static inline void OnAlloc(uv_handle_t*, size_t suggested_size, uv_buf_t* buf) {
    buf->base = static_cast<char*>(std::malloc(suggested_size));
    buf->len = suggested_size;
  }

 public:
  Server();
  virtual ~Server();

  auto GetLoop() -> LoopPtr& {
    return loop_;
  }

  auto GetLoop() const -> const LoopPtr& {
    return loop_;
  }

  auto Run() -> int;
};

template <is_request Request>
class TemplateServer : public Server {
 private:
  Router<Request> router_{};

 protected:
  TemplateServer() = default;

  auto GetRoute(const std::string_view rhs) const -> std::optional<typename Router<Request>::RouteHandler> {
    return router_.Search(rhs);
  }

  inline auto GetRoute(const Request& rhs) const -> std::optional<typename Router<Request>::RouteHandler> {
    if (!rhs.id)
      return std::nullopt;
    return GetRoute(rhs.method);
  }

  inline void Register(const std::string_view method, Router<Request>::RouteHandler func) {
    return router_.Insert(method, func);
  }

 public:
  ~TemplateServer() override = default;
};
};  // namespace jsonrpc

#endif  // JSONRPC_H
