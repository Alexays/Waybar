#pragma once

#include <json/value.h>

#include <string>

namespace waybar::modules::niri {

std::string getWorkspaceIcon(const std::string& value, const Json::Value& workspace,
                             const Json::Value& icons);

}  // namespace waybar::modules::niri
