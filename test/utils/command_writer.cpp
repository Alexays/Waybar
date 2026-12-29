#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_test_macros.hpp>
#else
#include <catch2/catch.hpp>
#endif

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

#include "util/command_writer.hpp"

namespace {

using waybar::util::CommandWriter;
using namespace std::chrono_literals;

// Stands in for the shell: records commands and holds each one until release().
class FakeShell {
 public:
  int run(const std::string& command) {
    std::unique_lock lock(mutex_);
    commands_.push_back(command);
    changed_.notify_all();
    changed_.wait_for(lock, 10s, [this] { return released_ >= commands_.size(); });
    return exit_code;
  }
  void idle() {
    std::lock_guard lock(mutex_);
    ++idle_;
    changed_.notify_all();
  }
  void release(size_t count) {
    std::lock_guard lock(mutex_);
    released_ += count;
    changed_.notify_all();
  }
  bool waitStarted(size_t count) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, 10s, [&] { return commands_.size() >= count; });
  }
  bool waitIdle(int count) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, 10s, [&] { return idle_ >= count; });
  }
  std::vector<std::string> commands() {
    std::lock_guard lock(mutex_);
    return commands_;
  }
  int idleCount() {
    std::lock_guard lock(mutex_);
    return idle_;
  }

  int exit_code = 0;

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<std::string> commands_;
  size_t released_ = 0;
  int idle_ = 0;
};

struct Harness {
  FakeShell shell;
  CommandWriter writer{[this] { shell.idle(); },
                       [this](const std::string& command) { return shell.run(command); }};
};

}  // namespace

TEST_CASE("CommandWriter does not wait for the command", "[command_writer]") {
  Harness h;
  h.writer.submit("a");  // returns while the shell still holds the command
  REQUIRE(h.shell.waitStarted(1));
  REQUIRE(h.writer.busy());
  REQUIRE(h.shell.idleCount() == 0);
  h.shell.release(1);
  REQUIRE(h.shell.waitIdle(1));
  REQUIRE_FALSE(h.writer.busy());
}

TEST_CASE("CommandWriter keeps only the newest waiting command", "[command_writer]") {
  Harness h;
  h.writer.submit("first");
  REQUIRE(h.shell.waitStarted(1));
  for (const auto* command : {"a", "b", "last"}) h.writer.submit(command);
  h.shell.release(1);
  REQUIRE(h.shell.waitStarted(2));
  REQUIRE(h.shell.idleCount() == 0);  // not idle between the two
  h.shell.release(1);
  REQUIRE(h.shell.waitIdle(1));
  REQUIRE(h.shell.commands() == std::vector<std::string>{"first", "last"});
}

TEST_CASE("CommandWriter goes on after a failing command", "[command_writer]") {
  Harness h;
  h.shell.exit_code = 3;
  h.shell.release(2);
  h.writer.submit("fails");
  REQUIRE(h.shell.waitIdle(1));
  h.writer.submit("next");
  REQUIRE(h.shell.waitIdle(2));
  REQUIRE(h.shell.commands() == std::vector<std::string>{"fails", "next"});
}
