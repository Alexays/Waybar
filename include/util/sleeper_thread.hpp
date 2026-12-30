#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <functional>
#include <thread>

#include "prepare_for_sleep.h"

namespace waybar::util {

/**
 * Defer pthread_cancel until the end of a current scope.
 *
 * Required to protect a scope where it's unsafe to raise `__forced_unwind` exception.
 * An example of these is a call of a method marked as `noexcept`; an attempt to cancel within such
 * a method may result in a `std::terminate` call.
 */
class CancellationGuard {
  int oldstate;

 public:
  CancellationGuard() { pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &oldstate); }
  ~CancellationGuard() { pthread_setcancelstate(oldstate, &oldstate); }
};

class SleeperThread {
 public:
  SleeperThread() = default;

  SleeperThread(std::function<void()> func)
      : thread_{[this, func] {
          while (do_run_.load(std::memory_order_relaxed)) {
            signal_.store(false, std::memory_order_relaxed);
            func();
          }
        }} {
    connection_ = prepare_for_sleep().connect([this](bool sleep) {
      if (not sleep) wake_up();
    });
  }

  SleeperThread& operator=(std::function<void()> func) {
    if (thread_.joinable()) {
      stop();
      thread_.join();
    }
    {
      std::lock_guard<std::mutex> lck(mutex_);
      do_run_.store(true, std::memory_order_relaxed);
      signal_.store(false, std::memory_order_relaxed);
    }
    thread_ = std::thread([this, func] {
      while (do_run_.load(std::memory_order_relaxed)) {
        signal_.store(false, std::memory_order_relaxed);
        func();
      }
    });
    if (connection_.empty()) {
      connection_ = prepare_for_sleep().connect([this](bool sleep) {
        if (not sleep) wake_up();
      });
    }
    return *this;
  }

  bool isRunning() const { return do_run_.load(std::memory_order_relaxed); }

  void join() {
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  auto sleep() {
    std::unique_lock lk(mutex_);
    CancellationGuard cancel_lock;
    return condvar_.wait(lk, [this] {
      return signal_.load(std::memory_order_relaxed) || !do_run_.load(std::memory_order_relaxed);
    });
  }

  auto sleep_for(std::chrono::system_clock::duration dur) {
    std::unique_lock lk(mutex_);
    CancellationGuard cancel_lock;

    condvar_.wait(lk, [this] {
      return !is_paused_ || signal_.load(std::memory_order_relaxed) ||
             !do_run_.load(std::memory_order_relaxed);
    });

    const auto awake = [this] {
      return signal_.load(std::memory_order_relaxed) || !do_run_.load(std::memory_order_relaxed);
    };
    constexpr auto max_time_point = std::chrono::steady_clock::time_point::max();
    auto now = std::chrono::steady_clock::now();
    if (now < max_time_point - dur) {
      return condvar_.wait_until(lk, now + dur, awake);
    }
    // No deadline ("once"). wait_until(max_time_point) would busy-loop with the mutex held on musl,
    // where libstdc++ converts the deadline to the system clock and overflows.
    condvar_.wait(lk, awake);
    return true;
  }

  auto sleep_until(
      std::chrono::time_point<std::chrono::system_clock, std::chrono::system_clock::duration>
          time_point) {
    std::unique_lock lk(mutex_);
    CancellationGuard cancel_lock;

    condvar_.wait(lk, [this] {
      return !is_paused_ || signal_.load(std::memory_order_relaxed) ||
             !do_run_.load(std::memory_order_relaxed);
    });

    return condvar_.wait_until(lk, time_point, [this] {
      return signal_.load(std::memory_order_relaxed) || !do_run_.load(std::memory_order_relaxed);
    });
  }

  void wake_up() {
    {
      std::lock_guard<std::mutex> lck(mutex_);
      signal_.store(true, std::memory_order_relaxed);
    }
    condvar_.notify_all();
  }

  void stop() {
    {
      std::lock_guard<std::mutex> lck(mutex_);
      signal_.store(true, std::memory_order_relaxed);
      do_run_.store(false, std::memory_order_relaxed);
    }
    condvar_.notify_all();
    auto handle = thread_.native_handle();
    // A self-stopping worker leaves the loop when its callback returns; a pending self-cancel
    // would instead fire at the next cancellation point, possibly inside a noexcept destructor.
    if (handle != 0 && thread_.get_id() != std::this_thread::get_id()) {
      // TODO: find a proper way to terminate thread...
      pthread_cancel(handle);
    }
  }

  void pause() {
    std::lock_guard<std::mutex> lock(mutex_);
    is_paused_ = true;
  }

  void resume() {
    std::lock_guard<std::mutex> lock(mutex_);
    is_paused_ = false;
    condvar_.notify_all();
  }

  ~SleeperThread() {
    connection_.disconnect();
    stop();
    if (thread_.joinable()) {
      thread_.join();
    }
  }

 private:
  std::thread thread_;
  std::condition_variable condvar_;
  std::mutex mutex_;
  std::atomic<bool> do_run_ = true;
  std::atomic<bool> signal_ = false;
  sigc::connection connection_;
  bool is_paused_{false};
};

}  // namespace waybar::util
