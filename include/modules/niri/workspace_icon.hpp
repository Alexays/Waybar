#pragma once

#include <json/value.h>

#include <string>

namespace waybar::modules::niri {

std::string get_workspace_icon(const std::string& value, const Json::Value& workspace,
                               const Json::Value& icons);

}  // namespace waybar::modules::niri
