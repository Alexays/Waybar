#include "modules/niri/workspace_icon.hpp"

namespace waybar::modules::niri {

std::string get_workspace_icon(const std::string& value, const Json::Value& workspace,
                               const Json::Value& icons) {
  if (!icons) return value;

  if (workspace["is_urgent"].asBool() && icons["urgent"]) return icons["urgent"].asString();
  if (workspace["is_focused"].asBool() && icons["focused"]) return icons["focused"].asString();
  if (workspace["is_active"].asBool() && icons["active"]) return icons["active"].asString();
  if (workspace["active_window_id"].isNull() && icons["empty"]) return icons["empty"].asString();

  if (workspace["name"]) {
    const auto& name = workspace["name"].asString();
    if (icons[name]) return icons[name].asString();
  }

  const auto idx = workspace["idx"].asString();
  if (icons[idx]) return icons[idx].asString();

  if (icons["default"]) return icons["default"].asString();

  return value;
}

}  // namespace waybar::modules::niri
