#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

#include "util/sleeper_thread.hpp"

namespace waybar::util {

/**
 * Runs commands on a worker thread, one at a time. A command submitted while
 * another runs replaces the one that is waiting, so only the newest is kept.
 */
class CommandWriter {
 public:
  // Runs a command to completion and returns its exit code.
  using Runner = std::function<int(const std::string&)>;

  // on_idle is invoked from the worker thread once no command runs or waits.
  explicit CommandWriter(std::function<void()> on_idle, Runner runner = runInShell);

  void submit(std::string command);
  bool busy() const { return busy_; }

 private:
  static int runInShell(const std::string& command);
  void run();

  std::function<void()> on_idle_;
  Runner runner_;
  std::mutex mutex_;
  std::optional<std::string> next_;
  std::atomic<bool> busy_ = false;
  SleeperThread thread_;  // last: joined before the members it uses are destroyed
};

}  // namespace waybar::util
