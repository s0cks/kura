#include "mcp/rx.h"

namespace uv {
LoopContext::LoopContext(uv_loop_t* loop) :
  loop_(loop) {
  uv_async_init(loop_, &async_, &OnAsync);
  async_.data = this;
  uv_unref(async_handle());
}

void LoopContext::Close() {
  if (!uv_is_closing(async_handle()))
    uv_close(async_handle(), nullptr);
}

void LoopContext::Post(std::function<void()> fn) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    queue_.push(std::move(fn));
  }
  uv_async_send(&async_);
}

void LoopContext::OnAsync(uv_async_t* handle) {
  auto* self = static_cast<LoopContext*>(handle->data);
  std::queue<std::function<void()>> batch{};
  {
    std::lock_guard<std::mutex> lock(self->mu_);
    std::swap(batch, self->queue_);
  }
  while (!batch.empty()) {
    batch.front()();
    batch.pop();
  }
}
}  // namespace uv
