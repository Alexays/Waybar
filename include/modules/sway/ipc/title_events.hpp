#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

#include "ipc.hpp"
#include "util/json.hpp"

namespace waybar::modules::sway {

enum class TitleUpdates { All, Focused, Ignore };

// Only skip events we know cannot affect the module. In particular, an i3-compatible
// compositor may omit focus information or send a payload we don't recognise.
inline bool needsTreeRefresh(uint32_t type, const std::string& payload, TitleUpdates titles) {
  if (titles == TitleUpdates::All || type != IPC_EVENT_WINDOW) {
    return true;
  }
  try {
    const auto event = util::JsonParser{}.parse(payload);
    if (!event.isObject() || !event["change"].isString() || event["change"].asString() != "title") {
      return true;
    }
    if (titles == TitleUpdates::Ignore) {
      return false;
    }
    const auto& container = event["container"];
    return !container.isObject() || !container["focused"].isBool() || container["focused"].asBool();
  } catch (const std::runtime_error&) {
    return true;
  }
}

}  // namespace waybar::modules::sway
