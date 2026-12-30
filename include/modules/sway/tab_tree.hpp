#pragma once

#include <json/json.h>

#include <cstdint>
#include <string>
#include <vector>

namespace waybar::modules::sway {

struct TabItem {
  int64_t id;
  int64_t focus_id;
  std::string app_id;
  std::string title;
  bool active;
  bool current;
  bool urgent;
};

std::vector<TabItem> tab_items(const Json::Value& root, const std::string& output_name);

}  // namespace waybar::modules::sway
