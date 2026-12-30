#include "modules/sway/tab_tree.hpp"

#include <utility>

#include "util/string.hpp"

namespace waybar::modules::sway {
namespace {

bool is_active(const Json::Value& node) {
  if (node["focused"].asBool()) {
    return true;
  }
  for (const auto& child : node["nodes"]) {
    if (is_active(child)) {
      return true;
    }
  }
  for (const auto& child : node["floating_nodes"]) {
    if (is_active(child)) {
      return true;
    }
  }
  return false;
}

// A workspace's focus stack can include floating windows before the active tiling child.
const Json::Value* focused_child(const Json::Value& node) {
  for (const auto& id : node["focus"]) {
    for (const auto& child : node["nodes"]) {
      if (child["id"].asInt64() == id.asInt64()) {
        return &child;
      }
    }
  }
  return nullptr;
}

const Json::Value& focused_leaf(const Json::Value& tab) {
  const Json::Value* node = &tab;
  while (!(*node)["nodes"].empty()) {
    const auto* child = focused_child(*node);
    node = child ? child : &(*node)["nodes"][0];
  }
  return *node;
}

std::string app_id(const Json::Value& window) {
  if (window["app_id"].isString()) {
    return window["app_id"].asString();
  }
  return window["window_properties"]["class"].asString();
}

// A tab strip represents a single layout spanning the entire workspace.
// Descend through redundant splits, but never choose one pane of a split.
const Json::Value* top_tabbed(const Json::Value& ws) {
  const Json::Value* node = &ws;
  while ((*node)["layout"].asString() != "tabbed") {
    auto layout = (*node)["layout"].asString();
    if ((layout != "splith" && layout != "splitv") || (*node)["nodes"].size() != 1) {
      return nullptr;
    }
    node = &(*node)["nodes"][0];
  }
  return (*node)["nodes"].empty() ? nullptr : node;
}

}  // namespace

std::vector<TabItem> tab_items(const Json::Value& root, const std::string& output_name) {
  const Json::Value* con = nullptr;
  for (const auto& output : root["nodes"]) {
    if (output["name"].asString() != output_name) {
      continue;
    }
    for (const auto& ws : output["nodes"]) {
      if (ws["type"] == "workspace" && ws["name"] == output["current_workspace"]) {
        con = top_tabbed(ws);
        break;
      }
    }
    break;
  }
  if (!con) {
    return {};
  }

  const auto* current = focused_child(*con);
  std::vector<TabItem> items;
  items.reserve((*con)["nodes"].size());
  for (const auto& tab : (*con)["nodes"]) {
    const auto& window = focused_leaf(tab);
    TabItem item{};
    item.id = tab["id"].asInt64();
    item.focus_id = window["id"].asInt64();
    item.app_id = app_id(window);
    item.title = window["name"].asString();
    if (item.title.empty()) {
      item.title = item.app_id.empty() ? "?" : item.app_id;
    }
    item.title = toSingleLine(std::move(item.title));
    item.active = is_active(tab);
    item.current = !item.active && &tab == current;
    item.urgent = tab["urgent"].asBool();
    items.push_back(std::move(item));
  }
  return items;
}

}  // namespace waybar::modules::sway
