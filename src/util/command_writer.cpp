#include "util/command_writer.hpp"

#include <spdlog/spdlog.h>

#include <utility>

#include "util/command.hpp"

namespace waybar::util {

CommandWriter::CommandWriter(std::function<void()> on_idle, Runner runner)
    : on_idle_(std::move(on_idle)), runner_(std::move(runner)) {
  thread_ = [this] { run(); };
}

int CommandWriter::runInShell(const std::string& command) {
  return command::execNoRead(command).exit_code;
}

void CommandWriter::submit(std::string command) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    next_ = std::move(command);
    busy_ = true;
  }
  thread_.wake_up();
}

void CommandWriter::run() {
  std::optional<std::string> command;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    command = std::exchange(next_, std::nullopt);
  }
  if (!command) {
    thread_.sleep();
    return;
  }
  if (const auto exit_code = runner_(*command); exit_code != 0) {
    spdlog::warn("'{}' exited with {}", *command, exit_code);
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    busy_ = next_.has_value();
  }
  if (!busy_) {
    on_idle_();
  }
}

}  // namespace waybar::util
