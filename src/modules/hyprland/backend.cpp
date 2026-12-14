#include "modules/hyprland/backend.hpp"

#include <fmt/format.h>
#include <netdb.h>
#include <netinet/in.h>
#include <spdlog/spdlog.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "util/scoped_fd.hpp"
#include "util/string.hpp"

namespace waybar::modules::hyprland {

namespace {

// Quotes `s` as a Lua short string literal, which may not contain a raw newline.
std::string luaQuote(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 2);
  out += '"';
  for (const unsigned char c : s) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += static_cast<char>(c);
    } else if (c < 0x20) {
      out += fmt::format("\\{:03d}", static_cast<int>(c));
    } else {
      out += static_cast<char>(c);
    }
  }
  out += '"';
  return out;
}

}  // namespace

std::filesystem::path IPC::socketFolder_;
std::optional<bool> IPC::s_luaProtocolDetected_;

std::filesystem::path IPC::getSocketFolder(const char* instanceSig) {
  static std::mutex folderMutex;
  std::unique_lock lock(folderMutex);

  if (socketFolder_.empty()) {
    const char* xdgRuntimeDirEnv = std::getenv("XDG_RUNTIME_DIR");
    std::filesystem::path xdgRuntimeDir;
    // Only set path if env variable is set
    if (xdgRuntimeDirEnv != nullptr) {
      xdgRuntimeDir = std::filesystem::path(xdgRuntimeDirEnv);
    }

    if (!xdgRuntimeDir.empty() && std::filesystem::exists(xdgRuntimeDir / "hypr")) {
      socketFolder_ = xdgRuntimeDir / "hypr";
    } else {
      spdlog::warn("$XDG_RUNTIME_DIR/hypr does not exist, falling back to /tmp/hypr");
      socketFolder_ = std::filesystem::path("/tmp") / "hypr";
    }
  }

  return socketFolder_ / instanceSig;
}

IPC::IPC() {
  // will start IPC and relay events to parseIPC
  socketOwnerPid_ = getpid();
  ipcThread_ = std::thread([this]() { socketListener(); });
}

IPC::~IPC() {
  // Do no stop Hyprland IPC if a child process (with successful fork() but
  // failed exec()) exits.
  if (getpid() != socketOwnerPid_) return;

  running_.store(false, std::memory_order_relaxed);
  spdlog::info("Hyprland IPC stopping...");
  {
    std::lock_guard<std::mutex> lock(socketMutex_);
    if (socketfd_ != -1) {
      spdlog::trace("Shutting down socket");
      if (shutdown(socketfd_, SHUT_RDWR) == -1 && errno != ENOTCONN) {
        spdlog::error("Hyprland IPC: Couldn't shutdown socket");
      }
    }
  }
  reconnectCv_.notify_all();
  if (ipcThread_.joinable()) {
    ipcThread_.join();
  }
}

IPC& IPC::inst() {
  static IPC ipc;
  return ipc;
}

void IPC::socketListener() {
  // check for hyprland
  const char* his = getenv("HYPRLAND_INSTANCE_SIGNATURE");

  if (his == nullptr) {
    spdlog::warn("Hyprland is not running, Hyprland IPC will not be available.");
    return;
  }

  spdlog::info("Hyprland IPC starting");

  // Hyprland drops an event client that falls too far behind, so a closed stream does not mean
  // the compositor is gone: only a failing connect ends the listener.
  bool reconnected = false;
  while (readEvents(his, reconnected)) {
    spdlog::info("Hyprland IPC: reconnecting");
    std::unique_lock<std::mutex> lock(socketMutex_);
    if (reconnectCv_.wait_for(lock, std::chrono::seconds(2),
                              [this] { return !running_.load(std::memory_order_relaxed); })) {
      break;
    }
    reconnected = true;
  }
  spdlog::debug("Hyprland IPC stopped");
}

bool IPC::readEvents(const char* his, bool reconnected) {
  struct sockaddr_un addr = {};
  const int socketfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);

  if (socketfd == -1) {
    spdlog::error("Hyprland IPC: socketfd failed");
    return false;
  }

  addr.sun_family = AF_UNIX;

  auto socketPath = IPC::getSocketFolder(his) / ".socket2.sock";
  if (socketPath.native().size() >= sizeof(addr.sun_path)) {
    spdlog::error("Hyprland IPC: Socket path is too long: {}", socketPath.string());
    close(socketfd);
    return false;
  }
  strncpy(addr.sun_path, socketPath.c_str(), sizeof(addr.sun_path) - 1);

  int l = sizeof(struct sockaddr_un);

  if (connect(socketfd, (struct sockaddr*)&addr, l) == -1) {
    spdlog::error("Hyprland IPC: Unable to connect? {}", std::strerror(errno));
    close(socketfd);
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(socketMutex_);
    socketfd_ = socketfd;
  }

  if (reconnected) {
    notifyReconnect();
  }

  std::string pending;
  while (running_.load(std::memory_order_relaxed)) {
    std::array<char, 1024> buffer;  // Hyprland socket2 events are max 1024 bytes
    const ssize_t bytes_read = read(socketfd, buffer.data(), buffer.size());

    if (bytes_read == 0) {
      if (running_.load(std::memory_order_relaxed)) {
        spdlog::warn("Hyprland IPC: Socket closed by peer");
      }
      break;
    }

    if (bytes_read < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (!running_.load(std::memory_order_relaxed)) {
        break;
      }
      spdlog::error("Hyprland IPC: read failed: {}", std::strerror(errno));
      break;
    }

    pending.append(buffer.data(), static_cast<std::size_t>(bytes_read));
    for (auto newline_pos = pending.find('\n'); newline_pos != std::string::npos;
         newline_pos = pending.find('\n')) {
      std::string messageReceived = pending.substr(0, newline_pos);
      pending.erase(0, newline_pos + 1);
      if (messageReceived.empty()) {
        continue;
      }
      spdlog::debug("hyprland IPC received {}", messageReceived);

      try {
        parseIPC(messageReceived);
      } catch (std::exception& e) {
        spdlog::warn("Failed to parse IPC message: {}, reason: {}", messageReceived, e.what());
      } catch (...) {
        throw;
      }
    }
  }
  {
    std::lock_guard<std::mutex> lock(socketMutex_);
    if (socketfd_ != -1) {
      if (close(socketfd_) == -1) {
        spdlog::error("Hyprland IPC: Couldn't close socket");
      }
      socketfd_ = -1;
    }
  }
  return running_.load(std::memory_order_relaxed);
}

void IPC::notifyReconnect() {
  std::unique_lock lock(callbackMutex_);

  std::set<EventHandler*> notified;  // a handler is listed once per event it registered for
  for (auto& [eventname, handler] : callbacks_) {
    if (!notified.insert(handler).second) {
      continue;
    }
    try {
      handler->onReconnect();
    } catch (std::exception& e) {
      spdlog::warn("Hyprland IPC: failed to refresh a module after reconnecting: {}", e.what());
    }
  }
}

void IPC::parseIPC(const std::string& ev) {
  std::string request = ev.substr(0, ev.find_first_of('>'));
  std::unique_lock lock(callbackMutex_);

  for (auto& [eventname, handler] : callbacks_) {
    if (eventname == request) {
      handler->onEvent(ev);
    }
  }
}

void IPC::registerForIPC(const std::string& ev, EventHandler* ev_handler) {
  if (ev_handler == nullptr) {
    return;
  }

  std::unique_lock lock(callbackMutex_);
  callbacks_.emplace_back(ev, ev_handler);
}

void IPC::unregisterForIPC(EventHandler* ev_handler) {
  if (ev_handler == nullptr) {
    return;
  }

  std::unique_lock lock(callbackMutex_);

  for (auto it = callbacks_.begin(); it != callbacks_.end();) {
    auto& [eventname, handler] = *it;
    if (handler == ev_handler) {
      callbacks_.erase(it++);
    } else {
      ++it;
    }
  }
}

std::string IPC::getSocket1Reply(const std::string& rq) {
  // basically hyprctl

  util::ScopedFd serverSocket(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));

  if (serverSocket < 0) {
    throw std::runtime_error("Hyprland IPC: Couldn't open a socket (1)");
  }

  // get the instance signature
  auto* instanceSig = getenv("HYPRLAND_INSTANCE_SIGNATURE");

  if (instanceSig == nullptr) {
    throw std::runtime_error(
        "Hyprland IPC: HYPRLAND_INSTANCE_SIGNATURE was not set! (Is Hyprland running?)");
  }

  sockaddr_un serverAddress = {0};
  serverAddress.sun_family = AF_UNIX;

  std::string socketPath = IPC::getSocketFolder(instanceSig) / ".socket.sock";

  // Use snprintf to copy the socketPath string into serverAddress.sun_path
  const auto socketPathLength =
      snprintf(serverAddress.sun_path, sizeof(serverAddress.sun_path), "%s", socketPath.c_str());
  if (socketPathLength < 0 ||
      socketPathLength >= static_cast<int>(sizeof(serverAddress.sun_path))) {
    throw std::runtime_error("Hyprland IPC: Couldn't copy socket path (6)");
  }

  if (connect(serverSocket, reinterpret_cast<sockaddr*>(&serverAddress), sizeof(serverAddress)) <
      0) {
    throw std::runtime_error("Hyprland IPC: Couldn't connect to " + socketPath + ". (3)");
  }

  std::size_t totalWritten = 0;
  while (totalWritten < rq.length()) {
    const auto sizeWritten =
        write(serverSocket, rq.c_str() + totalWritten, rq.length() - totalWritten);

    if (sizeWritten < 0) {
      if (errno == EINTR) {
        continue;
      }
      spdlog::error("Hyprland IPC: Couldn't write (4)");
      return "";
    }
    if (sizeWritten == 0) {
      spdlog::error("Hyprland IPC: Socket write made no progress");
      return "";
    }
    totalWritten += static_cast<std::size_t>(sizeWritten);
  }

  std::array<char, 8192> buffer = {0};
  std::string response;
  ssize_t sizeWritten = 0;

  do {
    sizeWritten = read(serverSocket, buffer.data(), 8192);

    if (sizeWritten < 0) {
      spdlog::error("Hyprland IPC: Couldn't read (5)");
      return "";
    }
    response.append(buffer.data(), sizeWritten);
  } while (sizeWritten > 0);

  return response;
}

Json::Value IPC::getSocket1JsonReply(const std::string& rq) {
  std::string reply = getSocket1Reply("j/" + rq);

  if (reply.empty()) {
    return {};
  }

  // Hyprland answers some requests with plain text instead of JSON when it can't
  // serve them, e.g. "unsafe state" for activeworkspace while no monitor is
  // focused during an output removal. Treat that as no data instead of a parse
  // error, which would otherwise disable the module that made the request.
  const auto start = reply.find_first_not_of(" \t\r\n");
  if (start == std::string::npos || (reply[start] != '{' && reply[start] != '[')) {
    spdlog::debug("Hyprland IPC: no JSON for {}: {}", rq, reply);
    return {};
  }

  return parser_.parse(reply);
}

bool IPC::isLuaConfigProvider(const std::string& systemInfo) {
  // Hyprland reports which config manager it actually loaded in "systeminfo",
  // as a "configProvider: lua" / "configProvider: hyprlang" line. That is the
  // authoritative signal: the version alone is not enough, because Hyprland
  // only uses the Lua manager when the config file name ends in ".lua", so a
  // >= 0.54 instance started with a traditional hyprland.conf still speaks the
  // legacy dispatch protocol. The field landed together with the Lua config
  // manager in 0.55, so its absence means the instance predates Lua support
  // entirely and necessarily speaks the legacy protocol.
  static constexpr std::string_view key = "configProvider:";

  const size_t keyPos = systemInfo.find(key);
  if (keyPos == std::string::npos) {
    return false;
  }

  const size_t valuePos = keyPos + key.size();
  const size_t lineEnd = systemInfo.find('\n', valuePos);
  const std::string value = lineEnd == std::string::npos
                                ? systemInfo.substr(valuePos)
                                : systemInfo.substr(valuePos, lineEnd - valuePos);

  return trim(value) == "lua";
}

bool IPC::isLuaProtocol() {
  if (s_luaProtocolDetected_.has_value()) {
    return *s_luaProtocolDetected_;
  }

  // The query is read-only, so detection has none of the side effects of an
  // actual dispatch probe.
  bool luaProto = false;
  try {
    luaProto = isLuaConfigProvider(getSocket1Reply("systeminfo"));
  } catch (const std::exception& e) {
    spdlog::warn("Hyprland IPC: could not read systeminfo ({}), assuming legacy protocol",
                 e.what());
  }

  if (luaProto) {
    spdlog::info("Hyprland IPC: detected Lua-based dispatch protocol");
  } else {
    spdlog::info("Hyprland IPC: detected legacy dispatch protocol");
  }

  s_luaProtocolDetected_ = luaProto;
  return luaProto;
}

std::string IPC::buildLuaDispatch(const std::string& dispatcher, const std::string& arg) {
  // Map old-style dispatchers to the new Lua hl.dsp API.
  //
  // Old format:  dispatch workspace 1
  // New format:  /dispatch hl.dsp.focus({ workspace = "1" })
  //
  // Old format:  dispatch focusworkspaceoncurrentmonitor 2
  // New format:  /dispatch hl.dsp.focus({ workspace = "2", on_current_monitor = true })
  //
  // Old format:  dispatch togglespecialworkspace name
  // New format:  /dispatch hl.dsp.workspace.toggle_special("name")

  if (dispatcher == "workspace") {
    return "/dispatch hl.dsp.focus({ workspace = " + luaQuote(arg) + " })";
  }
  if (dispatcher == "focusworkspaceoncurrentmonitor") {
    return "/dispatch hl.dsp.focus({ workspace = " + luaQuote(arg) +
           ", on_current_monitor = true })";
  }
  if (dispatcher == "togglespecialworkspace") {
    if (arg.empty()) {
      return "/dispatch hl.dsp.workspace.toggle_special()";
    }
    return "/dispatch hl.dsp.workspace.toggle_special(" + luaQuote(arg) + ")";
  }

  // Fallback for any other dispatcher: try the old format wrapped in dispatch().
  // This may not work for all dispatchers, but it's a reasonable default.
  spdlog::warn("Hyprland IPC: unknown dispatcher '{}' in Lua mode, attempting generic format",
               dispatcher);
  return "/dispatch hl.dsp." + dispatcher + "(" + luaQuote(arg) + ")";
}

std::string IPC::dispatch(const std::string& dispatcher, const std::string& arg) {
  if (isLuaProtocol()) {
    return getSocket1Reply(buildLuaDispatch(dispatcher, arg));
  }
  // Legacy format: "dispatch <dispatcher> <arg>"
  std::string cmd = "dispatch " + dispatcher;
  if (!arg.empty()) {
    cmd += " " + arg;
  }
  return getSocket1Reply(cmd);
}

}  // namespace waybar::modules::hyprland
