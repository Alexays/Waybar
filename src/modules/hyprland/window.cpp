#include "modules/hyprland/window.hpp"

#include <fmt/format.h>
#include <glibmm/fileutils.h>
#include <glibmm/keyfile.h>
#include <glibmm/miscutils.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <shared_mutex>
#include <vector>

#include "modules/hyprland/backend.hpp"
#include "modules/hyprland/workspace_identity.hpp"
#include "util/css_class.hpp"
#include "util/rewrite_string.hpp"
#include "util/sanitize_str.hpp"
#include "util/string.hpp"

namespace waybar::modules::hyprland {

std::shared_mutex windowIpcSmtx;

Window::Window(const std::string& id, const Bar& bar, const Json::Value& config)
    : AAppIconLabel(config, "window", id, "{title}", 0, true), bar_(bar), m_ipc(IPC::inst()) {
  separateOutputs_ = config["separate-outputs"].asBool();

  update();

  // register for hyprland ipc
  std::unique_lock<std::shared_mutex> windowIpcUniqueLock(windowIpcSmtx);
  m_ipc.registerForIPC("activewindow", this);
  m_ipc.registerForIPC("closewindow", this);
  m_ipc.registerForIPC("movewindow", this);
  m_ipc.registerForIPC("changefloatingmode", this);
  m_ipc.registerForIPC("fullscreen", this);
  m_ipc.registerForIPC("activespecial", this);
  windowIpcUniqueLock.unlock();
}

Window::~Window() {
  std::unique_lock<std::shared_mutex> windowIpcUniqueLock(windowIpcSmtx);
  m_ipc.unregisterForIPC(this);
}

auto Window::update() -> void {
  std::shared_lock<std::shared_mutex> windowIpcShareLock(windowIpcSmtx);

  queryActiveWorkspace();

  std::string windowName =
      waybar::util::sanitize_string(toSingleLine(workspace_.last_window_title));
  const std::string initialTitle =
      waybar::util::sanitize_string(toSingleLine(windowData_.initial_title));
  const std::string className = waybar::util::sanitize_string(toSingleLine(windowData_.class_name));
  const std::string initialClass =
      waybar::util::sanitize_string(toSingleLine(windowData_.initial_class_name));
  std::string windowAddress = workspace_.last_window;

  windowData_.title = windowName;

  std::string label_text;
  if (!format_.empty()) {
    label_.show();

    // If the focused window name is empty and fallback is configured, use fallback text
    std::string displayTitle = windowName;
    if (displayTitle.empty() && config_["fallback"].isString()) {
      displayTitle = config_["fallback"].asString();
    }

    label_text = waybar::util::rewriteString(
        fmt::format(fmt::runtime(format_), fmt::arg("title", displayTitle),
                    fmt::arg("initialTitle", initialTitle), fmt::arg("class", className),
                    fmt::arg("initialClass", initialClass)),
        config_["rewrite"]);
    setLabelMarkup(label_text);
  } else {
    label_.hide();
  }

  if (tooltipEnabled()) {
    std::string tooltip_format;
    if (config_["tooltip-format"].isString()) {
      tooltip_format = config_["tooltip-format"].asString();
    }
    if (!tooltip_format.empty()) {
      setTooltipMarkup(fmt::format(fmt::runtime(tooltip_format), fmt::arg("title", windowName),
                                   fmt::arg("initialTitle", initialTitle),
                                   fmt::arg("class", className),
                                   fmt::arg("initialClass", initialClass)));
    } else if (!label_text.empty()) {
      setTooltipMarkup(label_text);
    }
  }

  if (focused_) {
    image_.show();
  } else {
    image_.hide();
  }

  setClass("empty", workspace_.windows == 0);
  setClass("solo", solo_);
  setClass("floating", allFloating_);
  setClass("swallowing", swallowing_);
  setClass("fullscreen", fullscreen_);
  setClass("special", workspace_.special);

  // lastSoloClass_ is only ever a class this module added, so nothing else is removed
  if (soloClass_ != lastSoloClass_) {
    if (!lastSoloClass_.empty()) {
      bar_.window.get_style_context()->remove_class(lastSoloClass_);
      spdlog::trace("Removing solo class: {}", lastSoloClass_);
      lastSoloClass_.clear();
    }
    if (waybar::util::add_app_id_class(bar_.window.get_style_context(), soloClass_)) {
      spdlog::trace("Adding solo class: {}", soloClass_);
      lastSoloClass_ = soloClass_;
    }
  }

  AAppIconLabel::update();
}

auto Window::getActiveWorkspace() -> Workspace { return getActiveWorkspace(""); }

auto Window::getActiveWorkspace(const std::string& monitorName) -> Workspace {
  const auto monitors = IPC::inst().getSocket1JsonReply("monitors");
  if (monitors.isArray()) {
    auto monitor = std::ranges::find_if(monitors, [&](const Json::Value& monitor) {
      return monitorName.empty() ? monitor["focused"].asBool() : monitor["name"] == monitorName;
    });
    if (monitor == std::end(monitors)) {
      spdlog::warn("Monitor not found: {}", monitorName);
      return Workspace{
          .address = "",
          .windows = 0,
          .last_window = "",
          .last_window_title = "",
      };
    }
    // An inactive special workspace still parses into an identity: it reports
    // an empty name, and id 0 on the legacy schema.
    auto special = parseWorkspaceIdentity((*monitor)["specialWorkspace"]);
    if (special.has_value() && ((*monitor)["specialWorkspace"]["name"].asString().empty() ||
                                special->address.empty() || special->address == "0")) {
      special.reset();
    }
    const auto active =
        special.has_value() ? special : parseWorkspaceIdentity((*monitor)["activeWorkspace"]);
    if (!active.has_value()) {
      return Workspace{
          .address = "",
          .windows = 0,
          .last_window = "",
          .last_window_title = "",
      };
    }

    const auto workspaces = IPC::inst().getSocket1JsonReply("workspaces");
    if (workspaces.isArray()) {
      auto workspace = std::ranges::find_if(workspaces, [&](const Json::Value& workspace) {
        const auto identity = parseWorkspaceIdentity(workspace);
        return identity.has_value() && identity->address == active->address;
      });
      if (workspace == std::end(workspaces)) {
        spdlog::warn("No workspace with address {}", active->address);
        return Workspace{
            .address = "",
            .windows = 0,
            .last_window = "",
            .last_window_title = "",
        };
      }
      auto result = Workspace::parse(*workspace);
      result.special = special.has_value();
      return result;
    };
  };

  return {};
}

auto Window::Workspace::parse(const Json::Value& value) -> Window::Workspace {
  return Workspace{
      .address = parseWorkspaceIdentity(value).value_or(WorkspaceIdentity{}).address,
      .windows = value["windows"].asInt(),
      .last_window = value["lastwindow"].asString(),
      .last_window_title = value["lastwindowtitle"].asString(),
  };
}

auto Window::WindowData::parse(const Json::Value& value) -> Window::WindowData {
  return WindowData{.floating = value["floating"].asBool(),
                    .monitor = value["monitor"].asInt(),
                    .class_name = value["class"].asString(),
                    .initial_class_name = value["initialClass"].asString(),
                    .title = value["title"].asString(),
                    .initial_title = value["initialTitle"].asString(),
                    .fullscreen = value["fullscreen"].asBool(),
                    .grouped = !value["grouped"].empty()};
}

void Window::queryActiveWorkspace() {
  if (separateOutputs_) {
    workspace_ = getActiveWorkspace(this->bar_.output->name);
  } else {
    workspace_ = getActiveWorkspace();
  }

  focused_ = false;
  windowData_ = WindowData{};
  allFloating_ = false;
  swallowing_ = false;
  fullscreen_ = false;
  solo_ = false;
  soloClass_.clear();

  if (workspace_.windows <= 0) {
    return;
  }

  const auto clients = m_ipc.getSocket1JsonReply("clients");
  if (!clients.isArray()) {
    return;
  }

  std::vector<Json::Value> workspaceWindows;
  std::ranges::copy_if(clients, std::back_inserter(workspaceWindows),
                       [&](const Json::Value& window) {
                         const auto identity = parseWorkspaceIdentity(window["workspace"]);
                         return identity.has_value() && identity->address == workspace_.address &&
                                window["mapped"].asBool();
                       });

  // A pinned window keeps its focus across a workspace switch, so the new workspace holds it
  // without reporting it as its last window (#4625)
  if (workspace_.last_window == "0x0" && !workspaceWindows.empty()) {
    const auto& lastFocused = *std::ranges::min_element(
        workspaceWindows, {},
        [](const Json::Value& window) { return window["focusHistoryID"].asInt(); });
    workspace_.last_window = lastFocused["address"].asString();
    workspace_.last_window_title = lastFocused["title"].asString();
  }

  auto activeWindow = std::ranges::find_if(clients, [&](const Json::Value& window) {
    return window["address"] == workspace_.last_window;
  });

  if (activeWindow == std::end(clients)) {
    return;
  }

  focused_ = true;
  windowData_ = WindowData::parse(*activeWindow);
  updateAppIconName(windowData_.class_name, windowData_.initial_class_name);
  swallowing_ = std::ranges::any_of(workspaceWindows, [&](const Json::Value& window) {
    return !window["swallowing"].isNull() && window["swallowing"].asString() != "0x0";
  });
  std::vector<Json::Value> visibleWindows;
  std::ranges::copy_if(workspaceWindows, std::back_inserter(visibleWindows),
                       [&](const Json::Value& window) { return !window["hidden"].asBool(); });
  solo_ =
      1 == std::count_if(visibleWindows.begin(), visibleWindows.end(),
                         [&](const Json::Value& window) { return !window["floating"].asBool(); });
  allFloating_ = std::ranges::all_of(
      visibleWindows, [&](const Json::Value& window) { return window["floating"].asBool(); });
  fullscreen_ = windowData_.fullscreen;

  // Fullscreen windows look like they are solo
  if (fullscreen_) {
    solo_ = true;
  }

  if (solo_) {
    soloClass_ = windowData_.class_name;
  }
}

void Window::onEvent(const std::string& ev) { dp.emit(); }

void Window::onReconnect() { dp.emit(); }

void Window::setClass(const std::string& classname, bool enable) {
  if (enable) {
    if (!bar_.window.get_style_context()->has_class(classname)) {
      bar_.window.get_style_context()->add_class(classname);
    }
  } else {
    bar_.window.get_style_context()->remove_class(classname);
  }
}

}  // namespace waybar::modules::hyprland
