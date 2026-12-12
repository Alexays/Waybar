#pragma once

#include <json/json.h>

#include <regex>
#include <string>
#include <utility>
#include <vector>

namespace waybar::modules::sway {

struct WorkspaceState {
  bool focused = false;
  bool urgent = false;
  bool visible = false;
  bool empty = true;
  bool persistent = false;
};

WorkspaceState workspace_state(const Json::Value& node);
bool workspace_has_flag(const Json::Value& node, const std::string& flag);

// Configuration and regexes are parsed once; rendering does not touch GTK widgets.
class WorkspaceTooltip {
 public:
  explicit WorkspaceTooltip(const Json::Value& config);
  std::string render(const Json::Value& node, const std::string& icon,
                     const WorkspaceState& state) const;

 private:
  void windows(const Json::Value& node, std::vector<std::string>& result) const;
  std::string window_format_ = "{class} — {title}";
  std::string separator_ = "\n";
  Json::Value formats_;
  Json::Value icons_;
  std::vector<std::pair<std::regex, std::string>> title_rules_;
};

}  // namespace waybar::modules::sway
