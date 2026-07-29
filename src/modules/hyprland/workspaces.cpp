#include "modules/hyprland/workspaces.hpp"

#include <glibmm/main.h>
#include <glibmm/markup.h>
#include <json/value.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <sstream>
#include <string>
#include <utility>

#include "util/regex_collection.hpp"
#include "util/string.hpp"

namespace waybar::modules::hyprland {

Workspaces::Workspaces(const std::string& id, const Bar& bar, const Json::Value& config)
    : AModule(config, "workspaces", id, false, false),
      m_bar(bar),
      m_box(bar.orientation, 0),
      m_ipc(IPC::inst()) {
  parseConfig(config);

  m_box.set_name("workspaces");
  if (!id.empty()) {
    m_box.get_style_context()->add_class(id);
  }
  m_box.get_style_context()->add_class(MODULE_CLASS);
  event_box_.add(m_box);

  setCurrentMonitorId();
  init();

  // Not in init(), which also runs on the IPC thread where GTK must not be touched.
  if (barScroll()) {
    auto& window = const_cast<Bar&>(m_bar).window;
    window.add_events(Gdk::SCROLL_MASK | Gdk::SMOOTH_SCROLL_MASK);
    m_scrollEventConnection_ =
        window.signal_scroll_event().connect(sigc::mem_fun(*this, &Workspaces::handleScroll));
  }

  registerIpc();

  // Only worth polling if this module actually renders windows.
  if (sortsWindowsByPosition() && (m_withWindows || m_enableTaskbar)) {
    m_windowPositionPoll = Glib::signal_timeout().connect(
        sigc::mem_fun(*this, &Workspaces::checkWindowPositions), m_windowSortInterval);
  }
}

Workspaces::~Workspaces() {
  if (m_scrollEventConnection_.connected()) {
    m_scrollEventConnection_.disconnect();
  }
  // Cancel any pending debounce timeout so it cannot fire on a freed `this`.
  // Runs on the main thread, same as where the timer is armed.
  if (m_debounceTimer.connected()) {
    m_debounceTimer.disconnect();
  }
  if (m_windowPositionPoll.connected()) {
    m_windowPositionPoll.disconnect();
  }
  m_ipc.unregisterForIPC(this);
  // wait for possible event handler to finish
  std::lock_guard<std::mutex> lg(m_mutex);
}

void Workspaces::init() {
  if (const auto active = parseWorkspaceIdentity(m_ipc.getSocket1JsonReply("activeworkspace"));
      active.has_value()) {
    m_activeWorkspaceIdentifier = active->address;
  }

  initializeWorkspaces();

  dp.emit();
}

Json::Value Workspaces::createMonitorWorkspaceData(std::string const& name,
                                                   std::string const& monitor) {
  spdlog::trace("Creating persistent workspace: {} on monitor {}", name, monitor);
  const WorkspaceSelector selector{name};

  Json::Value workspaceData;
  // There is no IPC payload behind a persistent-workspaces entry, so the
  // placeholder is keyed by the selector the user wrote until the live
  // workspace shows up and createWorkspace() adopts its identity. The name is
  // written in the shape Hyprland would report it, so that the Workspace
  // constructor never has to know about selector syntax.
  workspaceData["address"] = name;
  workspaceData["type"] = workspaceTypeName(selector.kind);
  workspaceData["name"] = selector.rawName();
  workspaceData["monitor"] = monitor;
  workspaceData["windows"] = 0;
  return workspaceData;
}

void Workspaces::createWorkspace(Json::Value const& workspace_data,
                                 Json::Value const& clients_data) {
  const auto identity = parseWorkspaceIdentity(workspace_data);
  if (!identity.has_value()) {
    spdlog::warn("Not creating workspace: payload carries no workspace identity");
    return;
  }
  const std::string& workspaceAddress = identity->address;
  spdlog::debug("Creating workspace {}", workspaceAddress);

  // avoid recreating existing workspaces
  auto workspace =
      std::ranges::find_if(m_workspaces, [&workspaceAddress](std::unique_ptr<Workspace> const& w) {
        return workspaceAddress == w->address();
      });

  if (workspace == m_workspaces.end()) {
    // A persistent-workspaces placeholder is keyed by the selector the user
    // wrote, which is not an address and so never matches above. Match it on
    // what it selects instead -- kind and display name, because a named
    // workspace `foo` and a special one `special:foo` both display `foo` and
    // must stay distinct.
    workspace = std::ranges::find_if(m_workspaces, [&](std::unique_ptr<Workspace> const& w) {
      return w->isPersistentConfig() && w->identity().matches(identity->asSelector());
    });

    if (workspace != m_workspaces.end()) {
      // The placeholder now has a live workspace behind it. Adopt its identity,
      // or every later address-keyed lookup -- clients, visibility, window
      // counts, destroy -- keeps missing the button the user can see.
      spdlog::debug("Persistent workspace {} adopting live address {}", (*workspace)->address(),
                    workspaceAddress);
      (*workspace)->setIdentity(*identity);
    }
  }

  if (workspace != m_workspaces.end()) {
    // don't recreate workspace, but update persistency if necessary
    const auto keys = workspace_data.getMemberNames();

    const auto* k = "persistent-rule";
    if (std::ranges::find(keys, k) != keys.end()) {
      spdlog::debug("Set dynamic persistency of workspace {} to: {}", workspaceAddress,
                    workspace_data[k].asBool() ? "true" : "false");
      (*workspace)->setPersistentRule(workspace_data[k].asBool());
    }

    k = "persistent-config";
    if (std::ranges::find(keys, k) != keys.end()) {
      spdlog::debug("Set config persistency of workspace {} to: {}", workspaceAddress,
                    workspace_data[k].asBool() ? "true" : "false");
      (*workspace)->setPersistentConfig(workspace_data[k].asBool());
    }

    return;
  }

  // create new workspace
  m_workspaces.emplace_back(std::make_unique<Workspace>(workspace_data, *this, clients_data));
  Gtk::Button& newWorkspaceButton = m_workspaces.back()->button();
  m_box.pack_start(newWorkspaceButton, false, false);
  sortWorkspaces();
  newWorkspaceButton.show_all();
}

void Workspaces::createWorkspacesToCreate() {
  for (const auto& [workspaceData, clientsData] : m_workspacesToCreate) {
    createWorkspace(workspaceData, clientsData);
  }
  if (!m_workspacesToCreate.empty()) {
    updateWindowCount();
    sortWorkspaces();
  }
  m_workspacesToCreate.clear();
}

/**
 *  Workspaces::doUpdate - update workspaces in UI thread.
 *
 * Note: some memberfields are modified by both UI thread and event listener thread, use m_mutex to
 *       protect these member fields, and lock should released before calling AModule::update().
 */
void Workspaces::doUpdate() {
  std::unique_lock lock(m_mutex);

  removeWorkspacesToRemove();
  createWorkspacesToCreate();
  updateWorkspaceStates();
  updateWindowCount();
  sortWorkspaces();

  bool anyWindowCreated = updateWindowsToCreate();

  if (anyWindowCreated) {
    dp.emit();
  }
}

void Workspaces::extendOrphans(const std::string& workspaceAddress,
                               Json::Value const& clientsJson) {
  spdlog::trace("Extending orphans with workspace {}", workspaceAddress);
  for (const auto& client : clientsJson) {
    const auto clientWorkspace = parseWorkspaceIdentity(client["workspace"]);
    if (clientWorkspace.has_value() && clientWorkspace->address == workspaceAddress) {
      registerOrphanWindow({client});
    }
  }
}

std::string Workspaces::getRewrite(const std::string& window_class,
                                   const std::string& window_title) {
  // Escaped before matching, so that $N captures are escaped too
  const std::string windowClass = Glib::Markup::escape_text(toSingleLine(window_class)).raw();
  const std::string windowTitle = Glib::Markup::escape_text(toSingleLine(window_title)).raw();
  std::string windowReprKey;
  if (windowRewriteConfigUsesTitle()) {
    windowReprKey = fmt::format("class<{}> title<{}>", windowClass, windowTitle);
  } else {
    windowReprKey = fmt::format("class<{}>", windowClass);
  }
  auto const rewriteRule = m_windowRewriteRules.get(windowReprKey);
  try {
    return fmt::format(fmt::runtime(rewriteRule), fmt::arg("class", windowClass),
                       fmt::arg("title", windowTitle));
  } catch (const fmt::format_error& e) {
    spdlog::warn("Formatting window-rewrite error: {}", e.what());
    return rewriteRule;
  }
}

std::vector<std::string> Workspaces::getVisibleWorkspaces() {
  std::vector<std::string> visibleWorkspaces;
  auto monitors = IPC::inst().getSocket1JsonReply("monitors");
  for (const auto& monitor : monitors) {
    if (const auto active = parseWorkspaceIdentity(monitor["activeWorkspace"]);
        active.has_value()) {
      visibleWorkspaces.push_back(active->address);
    }
    auto sws = monitor["specialWorkspace"];
    auto name = sws["name"].asString();
    if (!name.empty()) {
      if (const auto special = parseWorkspaceIdentity(sws); special.has_value()) {
        visibleWorkspaces.push_back(special->address);
      }
    }
  }
  return visibleWorkspaces;
}

void Workspaces::initializeWorkspaces() {
  spdlog::debug("Initializing workspaces");

  // if the workspace rules changed since last initialization, make sure we reset everything:
  for (auto& workspace : m_workspaces) {
    m_workspacesToRemove.push_back(workspace->address());
  }

  // get all current workspaces
  auto const workspacesJson = m_ipc.getSocket1JsonReply("workspaces");
  auto const clientsJson = m_ipc.getSocket1JsonReply("clients");

  for (const auto& workspaceJson : workspacesJson) {
    const auto identity = parseWorkspaceIdentity(workspaceJson);
    const std::string workspaceName = workspaceJson["name"].asString();
    const bool isSpecial = identity.has_value() && identity->kind == WorkspaceKind::Special;
    if ((allOutputs() || m_bar.output->name == workspaceJson["monitor"].asString()) &&
        (!isSpecial || showSpecial()) && !isWorkspaceIgnored(workspaceName)) {
      m_workspacesToCreate.emplace_back(workspaceJson, clientsJson);
    } else if (identity.has_value()) {
      extendOrphans(identity->address, clientsJson);
    }
  }

  spdlog::debug("Initializing persistent workspaces");
  if (m_persistentWorkspaceConfig.isObject()) {
    // a persistent workspace config is defined, so use that instead of workspace rules
    loadPersistentWorkspacesFromConfig(clientsJson);
  }
}

bool isDoubleSpecial(std::string const& workspace_name) {
  // Hyprland's IPC sometimes reports the creation of workspaces strangely named
  // `special:special:<some_name>`. This function checks for that and is used
  // to avoid creating (and then removing) such workspaces.
  // See hyprwm/Hyprland#3424 for more info.
  return workspace_name.find("special:special:") != std::string::npos;
}

bool Workspaces::isWorkspaceIgnored(std::string const& name) {
  for (auto& rule : m_ignoreWorkspaces) {
    if (std::regex_match(name, rule)) {
      return true;
      break;
    }
  }

  return false;
}

void Workspaces::loadPersistentWorkspacesFromConfig(Json::Value const& clientsJson) {
  spdlog::info("Loading persistent workspaces from Waybar config");
  const std::vector<std::string> keys = m_persistentWorkspaceConfig.getMemberNames();
  std::vector<std::string> persistentWorkspacesToCreate;

  const std::string currentMonitor = m_bar.output->name;
  const bool monitorInConfig = std::ranges::find(keys, currentMonitor) != keys.end();
  for (const std::string& key : keys) {
    // only add if either:
    // 1. key is the current monitor name
    // 2. key is "*" and this monitor is not already defined in the config
    bool canCreate = key == currentMonitor || (key == "*" && !monitorInConfig);
    const Json::Value& value = m_persistentWorkspaceConfig[key];
    spdlog::trace("Parsing persistent workspace config: {} => {}", key, value.toStyledString());

    if (value.isInt()) {
      // value is a number => create that many workspaces for this monitor
      if (canCreate) {
        int amount = value.asInt();
        spdlog::debug("Creating {} persistent workspaces for monitor {}", amount, currentMonitor);
        for (int i = 0; i < amount; i++) {
          persistentWorkspacesToCreate.emplace_back(std::to_string((m_monitorId * amount) + i + 1));
        }
      }
    } else if (value.isArray() && !value.empty()) {
      // value is an array => create defined workspaces for this monitor
      if (canCreate) {
        for (const Json::Value& workspace : value) {
          spdlog::debug("Creating workspace {} on monitor {}", workspace, currentMonitor);
          persistentWorkspacesToCreate.emplace_back(workspace.asString());
        }
      } else {
        // key is the workspace and value is array of monitors to create on
        for (const Json::Value& monitor : value) {
          if (monitor.isString() && monitor.asString() == currentMonitor) {
            persistentWorkspacesToCreate.emplace_back(key);
            break;
          }
        }
      }
    } else {
      // this workspace should be displayed on all monitors
      persistentWorkspacesToCreate.emplace_back(key);
    }
  }

  for (auto const& workspace : persistentWorkspacesToCreate) {
    auto workspaceData = createMonitorWorkspaceData(workspace, m_bar.output->name);
    workspaceData["persistent-config"] = true;
    m_workspacesToCreate.emplace_back(workspaceData, clientsJson);
  }
}

void Workspaces::onEvent(const std::string& ev) {
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto separator = ev.find(">>");
    if (separator == std::string::npos) {
      spdlog::warn("Malformed Hyprland workspace event: {}", ev);
      return;
    }
    std::string eventName = ev.substr(0, separator);
    std::string payload = ev.substr(separator + 2);

    if (eventName == "workspacev2") {
      onWorkspaceActivated(payload);
    } else if (eventName == "activespecial") {
      onSpecialWorkspaceActivated(payload);
    } else if (eventName == "destroyworkspacev2") {
      onWorkspaceDestroyed(payload);
    } else if (eventName == "changeworkspaceid") {
      onWorkspaceIdChanged(payload);
    } else if (eventName == "createworkspacev2") {
      onWorkspaceCreated(payload);
    } else if (eventName == "focusedmonv2") {
      onMonitorFocused(payload);
    } else if (eventName == "moveworkspacev2") {
      onWorkspaceMoved(payload);
    } else if (eventName == "openwindow") {
      onWindowOpened(payload);
    } else if (eventName == "closewindow") {
      onWindowClosed(payload);
    } else if (eventName == "movewindowv2") {
      onWindowMoved(payload);
    } else if (eventName == "urgent") {
      setUrgentWorkspace(payload);
    } else if (eventName == "renameworkspace") {
      onWorkspaceRenamed(payload);
    } else if (eventName == "windowtitlev2") {
      onWindowTitleEvent(payload);
    } else if (eventName == "activewindowv2") {
      onActiveWindowChanged(payload);
    } else if (eventName == "configreloaded") {
      onConfigReloaded();
    }
  }

  // Notify the main thread. dp (Glib::Dispatcher) is the only thread-safe way to
  // hand off to the GTK main loop; GLib timer state must never be touched from the
  // IPC listener thread. The debounce timer is owned entirely by the main-thread
  // update() path (see Workspaces::update).
  dp.emit();
}

void Workspaces::onReconnect() {
  std::lock_guard<std::mutex> lock(m_mutex);
  spdlog::info("Hyprland IPC reconnected, reinitializing hyprland/workspaces module...");
  init();
}

void Workspaces::onWorkspaceActivated(std::string const& payload) {
  const auto [workspaceAddress, _] = splitDoublePayload(payload);
  if (workspaceAddress.empty()) {
    return;
  }
  m_activeWorkspaceIdentifier = workspaceAddress;
}

void Workspaces::onSpecialWorkspaceActivated(std::string const& payload) {
  std::string name(begin(payload), begin(payload) + payload.find_first_of(','));
  m_activeSpecialWorkspaceName = workspaceDisplayName(name, WorkspaceKind::Special);
}

void Workspaces::onWorkspaceDestroyed(std::string const& payload) {
  const auto [workspaceAddress, workspaceName] = splitDoublePayload(payload);
  if (!isDoubleSpecial(workspaceName)) {
    m_workspacesToRemove.push_back(workspaceAddress);
  }
}

void Workspaces::onWorkspaceCreated(std::string const& payload, Json::Value const& clientsData) {
  spdlog::debug("Workspace created: {}", payload);

  const auto [workspaceAddress, _] = splitDoublePayload(payload);

  auto const workspaceRules = m_ipc.getSocket1JsonReply("workspacerules");
  auto const workspacesJson = m_ipc.getSocket1JsonReply("workspaces");

  for (auto workspaceJson : workspacesJson) {
    const auto currentIdentity = parseWorkspaceIdentity(workspaceJson);
    std::string workspaceName = workspaceJson["name"].asString();
    if (currentIdentity.has_value() && currentIdentity->matches(workspaceAddress)) {
      // This workspace name is more up-to-date than the one in the event payload.
      if (isWorkspaceIgnored(workspaceName)) {
        spdlog::trace("Not creating workspace because it is ignored: address={} name={}",
                      workspaceAddress, workspaceName);
        break;
      }

      if ((allOutputs() || m_bar.output->name == workspaceJson["monitor"].asString()) &&
          (showSpecial() || currentIdentity->kind != WorkspaceKind::Special) &&
          !isDoubleSpecial(workspaceName)) {
        for (Json::Value const& rule : workspaceRules) {
          auto ruleWorkspaceName = rule.isMember("defaultName")
                                       ? rule["defaultName"].asString()
                                       : rule["workspaceString"].asString();
          if (ruleWorkspaceName == workspaceName) {
            workspaceJson["persistent-rule"] = rule["persistent"].asBool();
            break;
          }
        }

        m_workspacesToCreate.emplace_back(workspaceJson, clientsData);
        break;
      }
    } else {
      extendOrphans(workspaceAddress, clientsData);
    }
  }
}

void Workspaces::onWorkspaceMoved(std::string const& payload) {
  spdlog::debug("Workspace moved: {}", payload);

  // Update active workspace
  if (const auto active = parseWorkspaceIdentity(m_ipc.getSocket1JsonReply("activeworkspace"));
      active.has_value()) {
    m_activeWorkspaceIdentifier = active->address;
  }

  if (allOutputs()) return;

  const auto [workspaceAddress, workspaceName, monitorName] = splitTriplePayload(payload);

  const auto subPayload = makePayload(workspaceAddress, workspaceName);

  if (m_bar.output->name == monitorName) {
    Json::Value clientsData = m_ipc.getSocket1JsonReply("clients");
    onWorkspaceCreated(subPayload, clientsData);
  } else {
    spdlog::debug("Removing workspace because it was moved to another monitor: {}", subPayload);
    onWorkspaceDestroyed(subPayload);
  }
}

void Workspaces::onWorkspaceRenamed(std::string const& payload) {
  spdlog::debug("Workspace renamed: {}", payload);
  const auto [workspaceAddress, newName] = splitDoublePayload(payload);

  if (auto workspace = findWorkspace(workspaceAddress); workspace != m_workspaces.end()) {
    (*workspace)->setName(workspaceDisplayName(newName, (*workspace)->kind()));
  }
}

void Workspaces::onWorkspaceIdChanged(std::string const& payload) {
  spdlog::debug("Workspace ID changed: {}", payload);

  const auto [oldAddress, newAddress] = splitDoublePayload(payload);

  if (oldAddress.empty() || newAddress.empty()) {
    spdlog::warn("Invalid workspace ID change payload: {}", payload);
    return;
  }

  if (auto workspace = findWorkspace(oldAddress); workspace != m_workspaces.end()) {
    spdlog::debug("Changing workspace address from {} to {}", (*workspace)->address(), newAddress);
    const bool wasActive = (*workspace)->identity().matches(m_activeWorkspaceIdentifier);
    (*workspace)->setAddress(newAddress);
    if (wasActive) {
      m_activeWorkspaceIdentifier = newAddress;
    }
  }

  updateWindowCount();
}

void Workspaces::onMonitorFocused(std::string const& payload) {
  spdlog::trace("Monitor focused: {}", payload);

  const auto [monitorName, workspaceAddress] = splitDoublePayload(payload);

  m_activeWorkspaceIdentifier = workspaceAddress;

  for (Json::Value& monitor : m_ipc.getSocket1JsonReply("monitors")) {
    if (monitor["name"].asString() == monitorName) {
      const auto name = monitor["specialWorkspace"]["name"].asString();
      m_activeSpecialWorkspaceName = workspaceDisplayName(name, WorkspaceKind::Special);
    }
  }
}

void Workspaces::onWindowOpened(std::string const& payload) {
  spdlog::trace("Window opened: {}", payload);
  updateWindowCount();
  const auto firstComma = payload.find(',');
  const auto secondComma =
      firstComma == std::string::npos ? std::string::npos : payload.find(',', firstComma + 1);
  const auto thirdComma =
      secondComma == std::string::npos ? std::string::npos : payload.find(',', secondComma + 1);
  if (firstComma == std::string::npos || secondComma == std::string::npos ||
      thirdComma == std::string::npos) {
    spdlog::warn("Malformed Hyprland openwindow payload: {}", payload);
    return;
  }

  std::string windowAddress = payload.substr(0, firstComma);
  std::string workspaceName = payload.substr(firstComma + 1, secondComma - firstComma - 1);
  std::string windowClass = payload.substr(secondComma + 1, thirdComma - secondComma - 1);
  std::string windowTitle = payload.substr(thirdComma + 1);

  bool isActive = m_currentActiveWindowAddress == windowAddress;
  m_windowsToCreate.emplace_back(workspaceName, windowAddress, windowClass, windowTitle, isActive);
}

void Workspaces::onWindowClosed(std::string const& addr) {
  spdlog::trace("Window closed: {}", addr);
  updateWindowCount();
  m_orphanWindowMap.erase(addr);

  // A window closed before the next update must not be inserted from the queues.
  std::erase_if(m_windowsToCreate,
                [&addr](auto const& window) { return window.getAddress() == addr; });
  const std::string jsonWindowAddress = fmt::format("0x{}", addr);
  for (auto& [_, clientsData] : m_workspacesToCreate) {
    if (!clientsData.isArray()) {
      continue;
    }
    for (Json::ArrayIndex i = 0; i < clientsData.size(); ++i) {
      if (clientsData[i]["address"].asString() == jsonWindowAddress) {
        Json::Value removed;
        clientsData.removeIndex(i, &removed);
        break;
      }
    }
  }

  for (auto& workspace : m_workspaces) {
    if (workspace->closeWindow(addr)) {
      break;
    }
  }
}

void Workspaces::onWindowMoved(std::string const& payload) {
  spdlog::trace("Window moved: {}", payload);
  updateWindowCount();
  auto [windowAddress, _, workspaceName] = splitTriplePayload(payload);

  WindowRepr windowRepr;

  // If the window was still queued to be created, just change its destination
  // and exit
  for (auto& window : m_windowsToCreate) {
    if (window.getAddress() == windowAddress) {
      window.moveToWorkspace(workspaceName);
      return;
    }
  }

  // Take the window's representation from the old workspace...
  for (auto& workspace : m_workspaces) {
    if (auto windowAddr = workspace->closeWindow(windowAddress); windowAddr != std::nullopt) {
      windowRepr = windowAddr.value();
      break;
    }
  }

  // ...if it was empty, check if the window is an orphan...
  if (windowRepr.empty() && m_orphanWindowMap.contains(windowAddress)) {
    windowRepr = m_orphanWindowMap[windowAddress];
  }

  // ...and then add it to the new workspace
  if (!windowRepr.empty()) {
    m_orphanWindowMap.erase(windowAddress);
    m_windowsToCreate.emplace_back(workspaceName, windowAddress, windowRepr);
  }
}

void Workspaces::onWindowTitleEvent(std::string const& payload) {
  spdlog::trace("Window title changed: {}", payload);
  std::optional<std::function<void(WindowCreationPayload)>> inserter;

  const auto [windowAddress, _] = splitDoublePayload(payload);

  // If the window was an orphan, rename it at the orphan's vector
  if (m_orphanWindowMap.contains(windowAddress)) {
    inserter = [this](WindowCreationPayload wcp) { this->registerOrphanWindow(std::move(wcp)); };
  } else {
    auto windowWorkspace = std::ranges::find_if(m_workspaces, [windowAddress](auto& workspace) {
      return workspace->containsWindow(windowAddress);
    });

    // If the window exists on a workspace, rename it at the workspace's window
    // map
    if (windowWorkspace != m_workspaces.end()) {
      inserter = [windowWorkspace](WindowCreationPayload wcp) {
        (*windowWorkspace)->insertWindow(std::move(wcp));
      };
    } else {
      auto queuedWindow =
          std::ranges::find_if(m_windowsToCreate, [&windowAddress](auto& windowPayload) {
            return windowPayload.getAddress() == windowAddress;
          });

      // If the window was queued, rename it in the queue
      if (queuedWindow != m_windowsToCreate.end()) {
        inserter = [queuedWindow](WindowCreationPayload wcp) { *queuedWindow = std::move(wcp); };
      }
    }
  }

  if (inserter.has_value()) {
    Json::Value clientsData = m_ipc.getSocket1JsonReply("clients");
    std::string jsonWindowAddress = fmt::format("0x{}", windowAddress);

    auto client = std::ranges::find_if(clientsData, [jsonWindowAddress](auto& client) {
      return client["address"].asString() == jsonWindowAddress;
    });

    if (client != clientsData.end() && !client->empty()) {
      (*inserter)({*client});
    }
  }
}

void Workspaces::onActiveWindowChanged(WindowAddress const& activeWindowAddress) {
  spdlog::trace("Active window changed: {}", activeWindowAddress);
  m_currentActiveWindowAddress = activeWindowAddress;

  for (auto& [address, window] : m_orphanWindowMap) {
    window.setActive(address == activeWindowAddress);
  }
  for (auto const& workspace : m_workspaces) {
    workspace->setActiveWindow(activeWindowAddress);
  }
  for (auto& window : m_windowsToCreate) {
    window.setActive(window.getAddress() == activeWindowAddress);
  }
}

void Workspaces::onConfigReloaded() {
  spdlog::info("Hyprland config reloaded, reinitializing hyprland/workspaces module...");
  init();
}

auto Workspaces::parseConfig(const Json::Value& config) -> void {
  const auto& configFormat = config["format"];
  m_formatBefore = configFormat.isString() ? configFormat.asString() : "{name}";
  m_withIcon = m_formatBefore.find("{icon}") != std::string::npos;
  m_withWindows = m_formatBefore.find("{windows}") != std::string::npos;

  if (m_withIcon && m_iconsMap.empty()) {
    populateIconsMap(config["format-icons"]);
  }

  m_withTooltip = tooltipEnabled();
  if (m_withTooltip && m_tooltipMap.empty()) {
    const Json::Value& tooltipFormats = config["tooltips"];
    for (const auto& name : tooltipFormats.getMemberNames()) {
      m_tooltipMap.emplace(name, tooltipFormats[name].asString());
    }
    // Without a default, selectString() returns the workspace name, used as a format string.
    m_tooltipMap.emplace("default", "{name}");
    m_tooltipMap.emplace("", "");
  }

  populateBoolConfig(config, "all-outputs", m_allOutputs);
  populateBoolConfig(config, "show-special", m_showSpecial);
  populateBoolConfig(config, "special-visible-only", m_specialVisibleOnly);
  populateBoolConfig(config, "persistent-only", m_persistentOnly);
  populateBoolConfig(config, "active-only", m_activeOnly);
  populateBoolConfig(config, "hide-active", m_hideActive);
  populateBoolConfig(config, "move-to-monitor", m_moveToMonitor);
  populateBoolConfig(config, "unique-icons", m_uniqueIcons);
  populateBoolConfig(config, "enable-bar-scroll", m_barScroll);

  m_persistentWorkspaceConfig = config.get("persistent-workspaces", Json::Value());
  populateSortByConfig(config);
  populateWindowSortByConfig(config);
  populateIgnoreWorkspacesConfig(config);
  populateFormatWindowSeparatorConfig(config);

  const auto& groupThreshold = config["window-rewrite-group-threshold"];
  if (groupThreshold.isInt()) {
    m_windowRewriteGroupThreshold = groupThreshold.asInt();
  }
  const auto& groupFormat = config["window-rewrite-group-format"];
  if (groupFormat.isString()) {
    m_windowRewriteGroupFormat = groupFormat.asString();
  }

  populateWindowRewriteConfig(config);
  populateMaxWindowsConfig(config);

  if (m_withWindows) {
    populateWorkspaceTaskbarConfig(config);
  }
  if (m_enableTaskbar) {
    auto parts = split(m_formatBefore, "{windows}", 1);
    m_formatBefore = parts[0];
    m_formatAfter = parts.size() > 1 ? parts[1] : "";
  }
}

auto Workspaces::populateIconsMap(const Json::Value& formatIcons) -> void {
  for (const auto& name : formatIcons.getMemberNames()) {
    m_iconsMap.emplace(name, formatIcons[name].asString());
  }
  m_iconsMap.emplace("", "");
}

auto Workspaces::populateBoolConfig(const Json::Value& config, const std::string& key, bool& member)
    -> void {
  const auto& configValue = config[key];
  if (configValue.isBool()) {
    member = configValue.asBool();
  }
}

auto Workspaces::populateSortByConfig(const Json::Value& config) -> void {
  const auto& configSortBy = config["sort-by"];
  if (configSortBy.isString()) {
    auto sortByStr = configSortBy.asString();
    try {
      m_sortBy = waybar::util::parseStringToEnum<SortMethod>(sortByStr, m_sortMap);
    } catch (const std::invalid_argument& e) {
      m_sortBy = SortMethod::DEFAULT;
      spdlog::warn(
          "Invalid string representation for sort-by. Falling back to default sort method.");
    }
  }
}

auto Workspaces::populateWindowSortByConfig(const Json::Value& config) -> void {
  const auto& configWindowSortBy = config["window-sort-by"];
  if (configWindowSortBy.isString()) {
    auto windowSortByStr = configWindowSortBy.asString();
    try {
      m_windowSortBy = util::parseStringToEnum<WindowSortMethod>(windowSortByStr, m_windowSortMap);
    } catch (const std::invalid_argument& e) {
      m_windowSortBy = WindowSortMethod::INSERTION;
      spdlog::warn("Invalid string representation for window-sort-by. Falling back to insertion.");
    }
  }

  const auto& configInterval = config["window-sort-interval"];
  if (configInterval.isInt()) {
    m_windowSortInterval = std::max(configInterval.asInt(), 50);
  }
}

auto Workspaces::populateIgnoreWorkspacesConfig(const Json::Value& config) -> void {
  auto ignoreWorkspaces = config["ignore-workspaces"];
  if (ignoreWorkspaces.isArray()) {
    for (const auto& workspaceRegex : ignoreWorkspaces) {
      if (workspaceRegex.isString()) {
        std::string ruleString = workspaceRegex.asString();
        try {
          const std::regex rule{ruleString, std::regex_constants::icase};
          m_ignoreWorkspaces.emplace_back(rule);
        } catch (const std::regex_error& e) {
          spdlog::error("Invalid rule {}: {}", ruleString, e.what());
        }
      } else {
        spdlog::error("Not a string: '{}'", workspaceRegex);
      }
    }
  }
}

auto Workspaces::populateFormatWindowSeparatorConfig(const Json::Value& config) -> void {
  const auto& formatWindowSeparator = config["format-window-separator"];
  m_formatWindowSeparator =
      formatWindowSeparator.isString() ? formatWindowSeparator.asString() : " ";
}

auto Workspaces::populateWindowRewriteConfig(const Json::Value& config) -> void {
  const auto& windowRewrite = config["window-rewrite"];
  if (!windowRewrite.isObject()) {
    spdlog::debug("window-rewrite is not defined or is not an object, using default rules.");
    return;
  }

  const auto& windowRewriteDefaultConfig = config["window-rewrite-default"];
  std::string windowRewriteDefault =
      windowRewriteDefaultConfig.isString() ? windowRewriteDefaultConfig.asString() : "?";

  m_windowRewriteRules = util::RegexCollection(
      windowRewrite, windowRewriteDefault,
      [this](std::string& window_rule) { return windowRewritePriorityFunction(window_rule); },
      true);
}

auto Workspaces::populateMaxWindowsConfig(const Json::Value& config) -> void {
  if (config["max-windows"].isInt()) {
    m_maxWindows = config["max-windows"].asInt();
    if (m_maxWindows < 0) {
      m_maxWindows = 0;
    }
  }
}

auto Workspaces::populateWorkspaceTaskbarConfig(const Json::Value& config) -> void {
  const auto& workspaceTaskbar = config["workspace-taskbar"];
  if (!workspaceTaskbar.isObject()) {
    spdlog::debug("workspace-taskbar is not defined or is not an object, using default rules.");
    return;
  }

  populateBoolConfig(workspaceTaskbar, "enable", m_enableTaskbar);
  populateBoolConfig(workspaceTaskbar, "update-active-window", m_updateActiveWindow);
  populateBoolConfig(workspaceTaskbar, "reverse-direction", m_taskbarReverseDirection);

  if (workspaceTaskbar["format"].isString()) {
    /* The user defined a format string, use it */
    std::string format = workspaceTaskbar["format"].asString();
    m_taskbarWithTitle = format.find("{title") != std::string::npos; /* {title} or {title.length} */
    auto parts = split(format, "{icon}", 1);
    m_taskbarFormatBefore = parts[0];
    if (parts.size() > 1) {
      m_taskbarWithIcon = true;
      m_taskbarFormatAfter = parts[1];
    }
  } else {
    /* The default is to only show the icon */
    m_taskbarWithIcon = true;
  }

  auto iconTheme = workspaceTaskbar["icon-theme"];
  if (iconTheme.isArray()) {
    for (auto& c : iconTheme) {
      m_iconLoader.add_custom_icon_theme(c.asString());
    }
  } else if (iconTheme.isString()) {
    m_iconLoader.add_custom_icon_theme(iconTheme.asString());
  }

  if (workspaceTaskbar["icon-size"].isInt()) {
    m_taskbarIconSize = workspaceTaskbar["icon-size"].asInt();
  }
  if (workspaceTaskbar["max-icons"].isInt()) {
    m_taskbarMaxIcons = workspaceTaskbar["max-icons"].asInt();
  }
  if (workspaceTaskbar["orientation"].isString() &&
      toLower(workspaceTaskbar["orientation"].asString()) == "vertical") {
    m_taskbarOrientation = Gtk::ORIENTATION_VERTICAL;
  }

  if (workspaceTaskbar["on-click-window"].isString()) {
    m_onClickWindow = workspaceTaskbar["on-click-window"].asString();
  }

  if (workspaceTaskbar["ignore-list"].isArray()) {
    for (auto& windowRegex : workspaceTaskbar["ignore-list"]) {
      std::string ruleString = windowRegex.asString();
      try {
        m_ignoreWindows.emplace_back(ruleString, std::regex_constants::icase);
      } catch (const std::regex_error& e) {
        spdlog::error("Invalid rule {}: {}", ruleString, e.what());
      }
    }
  }

  if (workspaceTaskbar["active-window-position"].isString()) {
    auto posStr = workspaceTaskbar["active-window-position"].asString();
    try {
      m_activeWindowPosition =
          util::parseStringToEnum<ActiveWindowPosition>(posStr, m_activeWindowPositionMap);
    } catch (const std::invalid_argument& e) {
      spdlog::warn(
          "Invalid string representation for active-window-position. Falling back to 'none'.");
      m_activeWindowPosition = ActiveWindowPosition::NONE;
    }
  }
}

void Workspaces::registerOrphanWindow(WindowCreationPayload create_window_payload) {
  if (!create_window_payload.isEmpty(*this)) {
    m_orphanWindowMap[create_window_payload.getAddress()] = create_window_payload.repr(*this);
  }
}

auto Workspaces::registerIpc() -> void {
  m_ipc.registerForIPC("workspacev2", this);
  m_ipc.registerForIPC("activespecial", this);
  m_ipc.registerForIPC("createworkspacev2", this);
  m_ipc.registerForIPC("destroyworkspacev2", this);
  m_ipc.registerForIPC("focusedmonv2", this);
  m_ipc.registerForIPC("changeworkspaceid", this);
  m_ipc.registerForIPC("moveworkspacev2", this);
  m_ipc.registerForIPC("renameworkspace", this);
  m_ipc.registerForIPC("openwindow", this);
  m_ipc.registerForIPC("closewindow", this);
  m_ipc.registerForIPC("movewindowv2", this);
  m_ipc.registerForIPC("urgent", this);
  m_ipc.registerForIPC("configreloaded", this);

  if (windowRewriteConfigUsesTitle() || m_taskbarWithTitle) {
    spdlog::info(
        "Registering for Hyprland's 'windowtitlev2' events because a user-defined window "
        "rewrite rule uses the 'title' field.");
    m_ipc.registerForIPC("windowtitlev2", this);
  }
  if (m_updateActiveWindow) {
    spdlog::info(
        "Registering for Hyprland's 'activewindowv2' events because 'update-active-window' is set "
        "to true.");
    m_ipc.registerForIPC("activewindowv2", this);
  }
}

void Workspaces::removeWorkspacesToRemove() {
  for (const auto& workspaceString : m_workspacesToRemove) {
    removeWorkspace(workspaceString);
  }
  m_workspacesToRemove.clear();
}

std::vector<std::unique_ptr<Workspace>>::iterator Workspaces::findWorkspace(
    std::string const& addressOrSelector) {
  auto workspace = std::ranges::find_if(m_workspaces, [&](std::unique_ptr<Workspace> const& w) {
    return addressOrSelector == w->address();
  });
  if (workspace != m_workspaces.end()) {
    return workspace;
  }

  // Not every identifier that reaches us is an address: a persistent-workspaces
  // placeholder is keyed by its selector until it adopts a live identity, and
  // Hyprland announces a named workspace by the `name:foo` selector it was
  // created with while reporting its address as `foo`. The address is tried
  // across the whole list first so that it wins over a selector match on some
  // other workspace.
  const WorkspaceSelector selector{addressOrSelector};
  return std::ranges::find_if(m_workspaces, [&](std::unique_ptr<Workspace> const& w) {
    return w->identity().matches(selector);
  });
}

void Workspaces::removeWorkspace(std::string const& workspaceString) {
  spdlog::debug("Removing workspace {}", workspaceString);

  auto workspace = findWorkspace(workspaceString);

  if (workspace == m_workspaces.end()) {
    // happens when a workspace on another monitor is destroyed
    return;
  }

  if ((*workspace)->isPersistentConfig()) {
    spdlog::trace("Not removing config persistent workspace address={} name={}",
                  (*workspace)->address(), (*workspace)->name());
    return;
  }

  m_box.remove(workspace->get()->button());
  m_workspaces.erase(workspace);
}

void Workspaces::setCurrentMonitorId() {
  // get monitor ID from name (used by persistent workspaces)
  m_monitorId = 0;
  auto monitors = m_ipc.getSocket1JsonReply("monitors");
  auto currentMonitor = std::ranges::find_if(monitors, [this](const Json::Value& m) {
    return m["name"].asString() == m_bar.output->name;
  });
  if (currentMonitor == monitors.end()) {
    spdlog::error("Monitor '{}' does not have an ID? Using 0", m_bar.output->name);
  } else {
    m_monitorId = (*currentMonitor)["id"].asInt();
    spdlog::trace("Current monitor ID: {}", m_monitorId);
  }
}

void Workspaces::sortSpecialCentered() {
  std::vector<std::unique_ptr<Workspace>> specialWorkspaces;
  std::vector<std::unique_ptr<Workspace>> hiddenWorkspaces;
  std::vector<std::unique_ptr<Workspace>> normalWorkspaces;

  for (auto& workspace : m_workspaces) {
    if (workspace->isSpecial()) {
      specialWorkspaces.push_back(std::move(workspace));
    } else {
      if (workspace->button().is_visible()) {
        normalWorkspaces.push_back(std::move(workspace));
      } else {
        hiddenWorkspaces.push_back(std::move(workspace));
      }
    }
  }
  m_workspaces.clear();

  size_t center = normalWorkspaces.size() / 2;

  m_workspaces.insert(m_workspaces.end(), std::make_move_iterator(normalWorkspaces.begin()),
                      std::make_move_iterator(normalWorkspaces.begin() + center));

  m_workspaces.insert(m_workspaces.end(), std::make_move_iterator(specialWorkspaces.begin()),
                      std::make_move_iterator(specialWorkspaces.end()));

  m_workspaces.insert(m_workspaces.end(),
                      std::make_move_iterator(normalWorkspaces.begin() + center),
                      std::make_move_iterator(normalWorkspaces.end()));

  m_workspaces.insert(m_workspaces.end(), std::make_move_iterator(hiddenWorkspaces.begin()),
                      std::make_move_iterator(hiddenWorkspaces.end()));
}

void Workspaces::sortWorkspaces() {
  std::ranges::sort(  //
      m_workspaces, [&](std::unique_ptr<Workspace>& a, std::unique_ptr<Workspace>& b) {
        // Helper comparisons
        auto isNameLess = a->name() < b->name();

        // Kind-based orderings live in workspace_identity.cpp so they can be
        // unit-tested.
        switch (m_sortBy) {
          case SortMethod::ID:
            return workspaceLessById(a->identity(), b->identity());
          case SortMethod::NAME:
            return isNameLess;
          case SortMethod::NUMBER:
            try {
              return std::stoi(a->name()) < std::stoi(b->name());
            } catch (const std::exception& e) {
              // Handle the exception if necessary.
              break;
            }
          case SortMethod::DEFAULT:
          default:
            return workspaceLessByDefault(a->identity(), b->identity());
        }

        // Return a default value if none of the cases match.
        return isNameLess;  // You can adjust this to your specific needs.
      });
  if (m_sortBy == SortMethod::SPECIAL_CENTERED) {
    this->sortSpecialCentered();
  }

  for (size_t i = 0; i < m_workspaces.size(); ++i) {
    m_box.reorder_child(m_workspaces[i]->button(), i);
  }
}

void Workspaces::setUrgentWorkspace(std::string const& windowaddress) {
  const Json::Value clientsJson = m_ipc.getSocket1JsonReply("clients");
  const std::string normalizedAddress =
      windowaddress.starts_with("0x") ? windowaddress : fmt::format("0x{}", windowaddress);
  std::string workspaceAddress;

  for (const auto& clientJson : clientsJson) {
    if (clientJson["address"].asString() == normalizedAddress) {
      if (const auto identity = parseWorkspaceIdentity(clientJson["workspace"]);
          identity.has_value()) {
        workspaceAddress = identity->address;
      }
      break;
    }
  }

  if (workspaceAddress.empty()) {
    return;
  }

  auto workspace =
      std::ranges::find_if(m_workspaces, [&workspaceAddress](std::unique_ptr<Workspace>& x) {
        return x->address() == workspaceAddress;
      });
  if (workspace != m_workspaces.end()) {
    workspace->get()->setUrgent();
  }
}

auto Workspaces::update() -> void {
  // Debounce rapid events (e.g. out-of-order create/destroy workspace events from
  // Hyprland) to prevent workspace button flicker. This runs on the GTK main thread
  // (invoked via the dp dispatcher), so arming the GLib timer here is thread-safe.
  // Each event pushes the timer back, but never past 50 ms after the oldest pending one.
  const auto now = std::chrono::steady_clock::now();
  if (m_debounceTimer.connected()) {
    if (now - m_debounceStart >= std::chrono::milliseconds(50)) {
      return;
    }
    m_debounceTimer.disconnect();
  } else {
    m_debounceStart = now;
  }
  m_debounceTimer = Glib::signal_timeout().connect(
      [this]() {
        doUpdate();
        AModule::update();
        return false;
      },
      7);
}

void Workspaces::updateWindowCount() {
  const Json::Value workspacesJson = m_ipc.getSocket1JsonReply("workspaces");
  for (auto const& workspace : m_workspaces) {
    auto workspaceJson = std::ranges::find_if(workspacesJson, [&](Json::Value const& x) {
      const auto identity = parseWorkspaceIdentity(x);
      return identity.has_value() && identity->address == workspace->address();
    });
    uint32_t count = 0;
    if (workspaceJson != workspacesJson.end()) {
      try {
        count = (*workspaceJson)["windows"].asUInt();
      } catch (const std::exception& e) {
        spdlog::error("Failed to update window count: {}", e.what());
      }
    }
    workspace->setWindows(count);
  }
}

bool Workspaces::updateWindowsToCreate() {
  bool anyWindowCreated = false;
  std::vector<WindowCreationPayload> notCreated;
  for (auto& windowPayload : m_windowsToCreate) {
    bool created = false;
    for (auto& workspace : m_workspaces) {
      if (workspace->onWindowOpened(windowPayload)) {
        created = true;
        anyWindowCreated = true;
        break;
      }
    }
    if (!created) {
      static auto const WINDOW_CREATION_TIMEOUT = 2;
      if (windowPayload.incrementTimeSpentUncreated() < WINDOW_CREATION_TIMEOUT) {
        notCreated.push_back(windowPayload);
      } else {
        registerOrphanWindow(windowPayload);
      }
    }
  }
  m_windowsToCreate.clear();
  m_windowsToCreate = notCreated;
  return anyWindowCreated;
}

void Workspaces::updateWorkspaceStates() {
  const std::vector<std::string> visibleWorkspaces = getVisibleWorkspaces();
  auto updatedWorkspaces = m_ipc.getSocket1JsonReply("workspaces");

  // A persistent-workspaces placeholder still carries the selector the user
  // wrote rather than a live address, so the active workspace is matched by
  // what it selects as well as by address.
  const auto activeIdentity = parseWorkspaceIdentity(m_ipc.getSocket1JsonReply("activeworkspace"));

  if (sortsWindowsByPosition()) {
    m_lastWindowPositions = queryWindowPositions();
  }

  for (auto& workspace : m_workspaces) {
    workspace->setActive(
        workspace->identity().matches(m_activeWorkspaceIdentifier) ||
        (activeIdentity.has_value() &&
         workspace->identity().matches(activeIdentity->asSelector())) ||
        (workspace->isSpecial() && workspace->name() == m_activeSpecialWorkspaceName));
    if (workspace->isActive() && workspace->isUrgent()) {
      workspace->setUrgent(false);
    }
    workspace->setVisible(std::ranges::find(visibleWorkspaces, workspace->address()) !=
                          visibleWorkspaces.end());
    std::string& workspaceIcon = m_iconsMap[""];
    if (m_withIcon) {
      workspaceIcon = workspace->selectString(m_iconsMap);
    }
    std::string& workspaceTooltip = m_tooltipMap[""];
    if (m_withTooltip) {
      workspaceTooltip = workspace->selectString(m_tooltipMap);
    }
    auto updatedWorkspace = std::ranges::find_if(updatedWorkspaces, [&workspace](const auto& w) {
      const auto identity = parseWorkspaceIdentity(w);
      return identity.has_value() && identity->address == workspace->address();
    });
    if (updatedWorkspace != updatedWorkspaces.end()) {
      workspace->setOutput((*updatedWorkspace)["monitor"].asString());
    }
    if (sortsWindowsByPosition()) {
      workspace->sortWindowsByPosition(m_lastWindowPositions,
                                       m_windowSortBy == WindowSortMethod::POSITION_FLOATING_LAST);
      // Sorting rewrites the order active-window-position established, so re-apply it on top.
      // Skipped until an active window is known, so this never clears the active flag.
      if (m_activeWindowPosition != ActiveWindowPosition::NONE &&
          !m_currentActiveWindowAddress.empty()) {
        workspace->setActiveWindow(m_currentActiveWindowAddress);
      }
    }
    workspace->update(workspaceIcon, workspaceTooltip);
  }
}

WindowPositions Workspaces::queryWindowPositions() const {
  WindowPositions positions;
  for (const auto& client : m_ipc.getSocket1JsonReply("clients")) {
    const auto& at = client["at"];
    if (!at.isArray() || at.size() < 2) {
      continue;
    }
    auto address = client["address"].asString();
    if (address.starts_with("0x")) {
      address = address.substr(2);
    }
    positions.emplace(std::move(address), WindowPosition{.floating = client["floating"].asBool(),
                                                         .x = at[0].asInt(),
                                                         .y = at[1].asInt()});
  }
  return positions;
}

// Hyprland emits no event when windows are rearranged within a workspace, so poll for it.
// Redraw only when something actually moved, which keeps an idle desktop free of updates.
bool Workspaces::checkWindowPositions() {
  try {
    auto positions = queryWindowPositions();
    if (positions != m_lastWindowPositions) {
      m_lastWindowPositions = std::move(positions);
      dp.emit();
    }
  } catch (const std::exception& e) {
    // Hyprland may be gone while this bar is still shutting down; keep the timer alive rather
    // than letting the exception escape into the GLib main loop.
    spdlog::debug("Failed to poll window positions: {}", e.what());
  }
  return true;
}

int Workspaces::windowRewritePriorityFunction(std::string const& window_rule) {
  // Rules that match against title are prioritized
  // Rules that don't specify if they're matching against either title or class are deprioritized
  bool const hasTitle = window_rule.find("title") != std::string::npos;
  bool const hasClass = window_rule.find("class") != std::string::npos;

  if (hasTitle && hasClass) {
    m_anyWindowRewriteRuleUsesTitle = true;
    return 3;
  }
  if (hasTitle) {
    m_anyWindowRewriteRuleUsesTitle = true;
    return 2;
  }
  if (hasClass) {
    return 1;
  }
  return 0;
}

template <typename... Args>
std::string Workspaces::makePayload(Args const&... args) {
  std::ostringstream result;
  bool first = true;
  ((result << (first ? "" : ",") << args, first = false), ...);
  return result.str();
}

std::pair<std::string, std::string> Workspaces::splitDoublePayload(std::string const& payload) {
  const auto separator = payload.find(',');
  if (separator == std::string::npos) {
    throw std::invalid_argument("Expected a two-part Hyprland payload");
  }
  const std::string part1 = payload.substr(0, separator);
  const std::string part2 = payload.substr(part1.size() + 1);
  return {part1, part2};
}

std::tuple<std::string, std::string, std::string> Workspaces::splitTriplePayload(
    std::string const& payload) {
  const size_t firstComma = payload.find(',');
  const size_t secondComma = payload.find(',', firstComma + 1);
  if (firstComma == std::string::npos || secondComma == std::string::npos) {
    throw std::invalid_argument("Expected a three-part Hyprland payload");
  }

  const std::string part1 = payload.substr(0, firstComma);
  const std::string part2 = payload.substr(firstComma + 1, secondComma - (firstComma + 1));
  const std::string part3 = payload.substr(secondComma + 1);

  return {part1, part2, part3};
}

bool Workspaces::handleScroll(GdkEventScroll* e) {
  // Ignore emulated scroll events on window
  if (gdk_event_get_pointer_emulated((GdkEvent*)e)) {
    return false;
  }

  // Check for custom scroll commands first; delegate to base class
  if (config_["on-scroll-up"].isString() || config_["on-scroll-down"].isString()) {
    return AModule::handleScroll(e);
  }

  auto dir = AModule::getScrollDir(e);
  if (dir == SCROLL_DIR::NONE) {
    return true;
  }

  if (dir == SCROLL_DIR::DOWN || dir == SCROLL_DIR::RIGHT) {
    if (allOutputs()) {
      IPC::dispatch("workspace", "e+1");
    } else {
      IPC::dispatch("workspace", "m+1");
    }
  } else if (dir == SCROLL_DIR::UP || dir == SCROLL_DIR::LEFT) {
    if (allOutputs()) {
      IPC::dispatch("workspace", "e-1");
    } else {
      IPC::dispatch("workspace", "m-1");
    }
  }

  return true;
}

}  // namespace waybar::modules::hyprland
