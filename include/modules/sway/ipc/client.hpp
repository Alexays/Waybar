#pragma once

#include <sigc++/sigc++.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "ipc.hpp"
#include "title_events.hpp"
#include "util/SafeSignal.hpp"
#include "util/scoped_fd.hpp"
#include "util/sleeper_thread.hpp"

namespace waybar::modules::sway {

class Ipc {
 public:
  Ipc();
  ~Ipc();

  struct ipc_response {
    uint32_t size;
    uint32_t type;
    std::string payload;
  };

  ::waybar::SafeSignal<const struct ipc_response&> signal_event;
  ::waybar::SafeSignal<const struct ipc_response&> signal_cmd;

  void sendCmd(uint32_t type, const std::string& payload = "");
  void subscribe(const std::string& payload);
  void handleEvent();
  // Coalesce a batch into one query unless it contains only irrelevant title changes.
  void handleEvents(uint32_t type, TitleUpdates titles = TitleUpdates::All);
  void setWorker(std::function<void()>&& func);

 protected:
  static inline const std::string ipc_magic_ = "i3-ipc";
  static inline const size_t ipc_header_size_ = ipc_magic_.size() + 8;
  // Keeps a steady stream of events from postponing the query of handleEvents() forever
  static constexpr size_t max_events_per_query_ = 1000;

  static std::string getSocketPath();
  static int open(const std::string&);

  struct ipc_response send(int fd, uint32_t type, const std::string& payload = "");
  struct ipc_response recv(int fd);

  // Re-establish the event socket and re-subscribe after sway drops us, backing
  // off between attempts so we don't busy-loop while sway is unavailable.
  void reconnectEvent();

  std::string socketPath_;
  std::vector<std::string> subscribed_events_;
  std::atomic<bool> running_{true};

  util::ScopedFd fd_;
  util::ScopedFd fd_event_;
  std::mutex mutex_;
  util::SleeperThread thread_;
};

}  // namespace waybar::modules::sway
