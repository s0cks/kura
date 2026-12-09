#ifndef KURA_MCP_RX_H
#define KURA_MCP_RX_H

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <rpp/rpp.hpp>
#include <uv.h>

namespace uv {
class LoopContext {
 private:
  uv_loop_t* loop_ = nullptr;
  uv_async_t async_{};
  std::mutex mu_{};
  std::queue<std::function<void()>> queue_{};

  inline auto async_handle() -> uv_handle_t* {
    return reinterpret_cast<uv_handle_t*>(&async_);
  }

  static void OnAsync(uv_async_t* handle);

 public:
  explicit LoopContext(uv_loop_t* loop);
  ~LoopContext() = default;

  inline auto GetLoop() const noexcept -> uv_loop_t* {
    return loop_;
  }

  void Close();
  void Post(std::function<void()> fn);
};

using LoopContextPtr = std::shared_ptr<LoopContext>;

class Scheduler {
 public:
  class worker_strategy {
   public:
    explicit worker_strategy(LoopContextPtr ctx) :
      ctx_(std::move(ctx)) {}

    template <rpp::schedulers::constraint::schedulable_handler Handler, typename... Args,
              rpp::schedulers::constraint::schedulable_fn<Handler, Args...> Fn>
    void defer_for(rpp::schedulers::duration duration, Fn&& fn, Handler&& handler, Args&&... args) const {
      auto step = std::make_shared<std::function<void()>>();
      *step = [ctx = ctx_, step, fn = std::forward<Fn>(fn), handler = std::forward<Handler>(handler),
               ... args = std::forward<Args>(args)]() mutable {
        if (handler.is_disposed()) {
          *step = nullptr;
          return;
        }

        if (auto next_delay = fn(handler, args...)) {
          ScheduleOnLoop(ctx, next_delay->value - now(), *step);
        } else {
          *step = nullptr;
        }
      };

      ctx_->Post([ctx = ctx_, duration, run = *step]() mutable {
        ScheduleOnLoop(ctx, duration, std::move(run));
      });
    }

    static rpp::schedulers::time_point now() {
      return rpp::schedulers::clock_type::now();
    }

   private:
    static void ScheduleOnLoop(LoopContextPtr ctx, rpp::schedulers::duration delay, std::function<void()> run) {
      if (delay <= rpp::schedulers::duration::zero()) {
        run();
        return;
      }

      struct TimerState {
        uv_timer_t timer{};
        std::function<void()> run;
      };

      auto* state = new TimerState{{}, std::move(run)};
      uv_timer_init(ctx->GetLoop(), &state->timer);
      state->timer.data = state;

      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(delay).count();
      uv_timer_start(
          &state->timer,
          [](uv_timer_t* h) {
            auto* st = static_cast<TimerState*>(h->data);
            auto fn = std::move(st->run);
            uv_close(reinterpret_cast<uv_handle_t*>(h), [](uv_handle_t* closed) {
              delete static_cast<TimerState*>(closed->data);
            });
            fn();
          },
          static_cast<uint64_t>(std::max<int64_t>(1, ms)), 0);
    }

    LoopContextPtr ctx_;
  };

  explicit Scheduler(LoopContextPtr ctx) :
    ctx_(std::move(ctx)) {}

  auto create_worker() const {
    return rpp::schedulers::worker<worker_strategy>{ctx_};
  }

  static rpp::schedulers::time_point now() {
    return rpp::schedulers::clock_type::now();
  }

 private:
  LoopContextPtr ctx_;
};
}  // namespace uv

#endif  // KURA_MCP_RX_H
