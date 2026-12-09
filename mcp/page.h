#ifndef KURA_MCP_PAGE_H
#define KURA_MCP_PAGE_H

#include <optional>
#include <rpp/rpp.hpp>
#include <string>
#include <uv.h>
#include <vector>

#include "jsonrpc.h"
#include "mcp/collection.h"
#include "mcp/cursor.h"
#include "mcp/rx.h"

namespace kura::mcp {
template <typename T>
struct PageResult {
  std::vector<T> items{};
  std::optional<std::string> next_cursor{};

  template <typename R>
  auto ToResponse(const jsonrpc::Id& id) const -> R {
    R response{};
    response.id = id;
    response.result.data = items;
    response.result.next_cursor = next_cursor;
    return response;
  }
};

template <typename T>
rpp::dynamic_observable<PageResult<T>> PaginateInMemory(const std::vector<T>& items, uint64_t catalog_version,
                                                        const std::optional<std::string>& raw_cursor,
                                                        size_t page_size) {
  size_t offset = 0;
  if (raw_cursor.has_value()) {
    auto tok = CursorToken::Decode(*raw_cursor);
    if (!tok || tok->catalog_version != catalog_version || tok->offset > items.size()) {
      return rpp::source::error<PageResult<T>>(
                 std::make_exception_ptr(std::invalid_argument("Invalid or expired cursor")))
          .as_dynamic();
    }
    offset = static_cast<size_t>(tok->offset);
  }

  const size_t end = std::min(offset + page_size, items.size());
  PageResult<T> page;
  page.items.assign(items.begin() + offset, items.begin() + end);

  if (end < items.size()) {
    page.next_cursor = CursorToken{catalog_version, end}.Encode();
  }
  return rpp::source::just(std::move(page)).as_dynamic();
}

template <typename T>
auto PaginateAsync(uv_loop_t* loop, const uv::Scheduler& uv_sched, const std::optional<std::string>& raw_cursor,
                   size_t page_size, const Collection<T>& collection) -> rpp::dynamic_observable<PageResult<T>> {
  const uint64_t catalog_version = collection.GetVersion();

  size_t offset = 0;
  if (raw_cursor.has_value()) {
    auto tok = CursorToken::Decode(*raw_cursor);
    if (!tok || tok->catalog_version != catalog_version) {
      return rpp::source::error<PageResult<T>>(
                 std::make_exception_ptr(std::invalid_argument("Invalid or expired cursor")))
          .as_dynamic();
    }
    offset = static_cast<size_t>(tok->offset);
  }

  const Collection<T>* col_ptr = &collection;
  return (rpp::source::create<PageResult<T>>([loop, offset, page_size, catalog_version, col_ptr](auto&& observer) {
            using ObserverT = std::decay_t<decltype(observer)>;

            struct WorkBaton {
              uv_work_t req{};
              const Collection<T>* collection;
              size_t offset;
              size_t page_size;
              uint64_t version;
              std::shared_ptr<std::atomic<bool>> cancelled;
              std::vector<T> rows;
              std::exception_ptr err;
              ObserverT obs;
            };

            auto cancelled = std::make_shared<std::atomic<bool>>(false);
            auto* baton = new WorkBaton{
                {},        col_ptr,         offset,
                page_size, catalog_version, cancelled,
                {},        nullptr,         std::forward<decltype(observer)>(observer),
            };
            baton->req.data = baton;

            baton->obs.set_upstream(rpp::make_callback_disposable([cancelled]() noexcept {
              cancelled->store(true, std::memory_order_release);
            }));

            uv_queue_work(
                loop, &baton->req,
                [](uv_work_t* req) {
                  auto* b = static_cast<WorkBaton*>(req->data);
                  if (b->cancelled->load(std::memory_order_acquire))
                    return;
                  try {
                    b->rows = b->collection->Query(Query<T>{
                        .offset = b->offset,
                        .limit = b->page_size + 1,
                        .cancelled = b->cancelled,
                    });
                  } catch (...) {
                    b->err = std::current_exception();
                  }
                },
                [](uv_work_t* req, int status) {
                  std::unique_ptr<WorkBaton> b(static_cast<WorkBaton*>(req->data));
                  if (b->cancelled->load(std::memory_order_acquire) || b->obs.is_disposed())
                    return;
                  if (status < 0) {
                    b->obs.on_error(std::make_exception_ptr(std::runtime_error(uv_strerror(status))));
                    return;
                  }
                  if (b->err) {
                    b->obs.on_error(b->err);
                    return;
                  }

                  PageResult<T> page;
                  if (b->rows.size() > b->page_size) {
                    b->rows.resize(b->page_size);
                    page.next_cursor = CursorToken{b->version, b->offset + b->page_size}.Encode();
                  }
                  page.items = std::move(b->rows);
                  b->obs.on_next(std::move(page));
                  b->obs.on_completed();
                });
          }) |
          rpp::operators::observe_on(uv_sched))
      .as_dynamic();
}

}  // namespace kura::mcp

#endif  // KURA_MCP_PAGE_H
