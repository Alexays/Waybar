#include "modules/sway/workspace_tooltip.hpp"

#include <fmt/format.h>
#include <glibmm/markup.h>
#include <spdlog/spdlog.h>

#include <iterator>

#include "util/regex_input.hpp"
#include "util/string.hpp"

namespace waybar::modules::sway {
namespace {
bool is_view(const Json::Value& node) {
  return node["app_id"].isString() || node["window"].isIntegral() ||
         node["window_properties"].isObject() || node["shell"].isString();
}

void collect_state(const Json::Value& node, WorkspaceState& state) {
  state.focused |= node["focused"].asBool();
  state.urgent |= node["urgent"].asBool();
  state.visible |= node["visible"].asBool();
  state.empty &= !is_view(node);
  for (const auto* children : {"nodes", "floating_nodes"}) {
    for (const auto& child : node[children]) {
      collect_state(child, state);
    }
  }
}

std::string escape(const std::string& text) {
  return Glib::Markup::escape_text(toSingleLine(text)).raw();
}

std::string format_window(const std::string& format, const std::string& title,
                          const std::string& window_class, const std::string& instance,
                          const std::string& icon) {
  try {
    return fmt::format(fmt::runtime(format), fmt::arg("title", escape(title)),
                       fmt::arg("class", escape(window_class)),
                       fmt::arg("instance", escape(instance)), fmt::arg("icon", icon));
  } catch (const fmt::format_error& e) {
    throw fmt::format_error(fmt::format(
        "tooltip-format-window \"{}\": {}. Supported placeholders: {{title}}, {{class}}, "
        "{{instance}}, {{icon}}",
        format, e.what()));
  }
}

std::string format_workspace(const std::string& format, const std::string& option,
                             const Json::Value& node, const std::string& icon,
                             const std::string& windows) {
  const auto value = node["name"].asString();
  const auto colon = value.find(':');
  const auto name = colon == std::string::npos ? value : value.substr(colon + 1);
  try {
    return fmt::format(fmt::runtime(format), fmt::arg("index", node["num"].asInt()),
                       fmt::arg("name", escape(name)), fmt::arg("workspace", escape(value)),
                       fmt::arg("output", escape(node["output"].asString())),
                       fmt::arg("icon", icon), fmt::arg("windows", windows));
  } catch (const fmt::format_error& e) {
    throw fmt::format_error(
        fmt::format("{} \"{}\": {}. Supported placeholders: {{workspace}}, {{index}}, {{name}}, "
                    "{{output}}, {{icon}}, {{windows}}",
                    option, format, e.what()));
  }
}
}  // namespace

bool workspace_has_flag(const Json::Value& node, const std::string& flag) {
  if (node[flag].asBool()) {
    return true;
  }
  for (const auto* children : {"nodes", "floating_nodes"}) {
    for (const auto& child : node[children]) {
      if (workspace_has_flag(child, flag)) {
        return true;
      }
    }
  }
  return false;
}

WorkspaceState workspace_state(const Json::Value& node) {
  WorkspaceState state;
  collect_state(node, state);
  state.visible |=
      node["output"].isString() && node["nodes"].empty() && node["floating_nodes"].empty();
  state.persistent = node["target_output"].isString();
  return state;
}

WorkspaceTooltip::WorkspaceTooltip(const Json::Value& config) {
  if (config["tooltip-format-window"].isString()) {
    window_format_ = config["tooltip-format-window"].asString();
  }
  if (config["tooltip-window-separator"].isString()) {
    separator_ = config["tooltip-window-separator"].asString();
  }
  if (config["tooltips"].isObject()) {
    formats_ = config["tooltips"];
  }
  if (config["tooltip-window-icons"].isObject()) {
    icons_ = config["tooltip-window-icons"];
  }
  // Fail once at configuration time, rather than on every window event.
  format_window(window_format_, "", "", "", "");
  for (const auto& key : formats_.getMemberNames()) {
    if (formats_[key].isString()) {
      format_workspace(formats_[key].asString(), fmt::format("tooltips[\"{}\"]", key),
                       Json::Value(), "", "");
    }
  }
  const auto& rules = config["tooltip-title-rewrite"];
  if (rules.isObject()) {
    for (const auto& key : rules.getMemberNames()) {
      if (!rules[key].isString()) {
        continue;
      }
      try {
        title_rules_.emplace_back(std::regex(key, std::regex_constants::icase),
                                  rules[key].asString());
      } catch (const std::regex_error& e) {
        spdlog::warn("Invalid tooltip-title-rewrite rule '{}': {}", key, e.what());
      }
    }
  }
}

void WorkspaceTooltip::windows(const Json::Value& node, std::vector<std::string>& result) const {
  if (is_view(node)) {
    auto title = node["name"].asString();
    for (const auto& [rule, replacement] : title_rules_) {
      try {
        util::RegexInput input(title);
        if (std::regex_match(input.begin(), input.end(), rule)) {
          std::string rewritten;
          std::regex_replace(std::back_inserter(rewritten), input.begin(), input.end(), rule,
                             replacement);
          title = std::move(rewritten);
        }
      } catch (const std::regex_error&) {
        // RegexInput bounds work on untrusted titles; leave expensive matches unchanged.
      }
    }
    const auto& app_id = node["app_id"];
    const auto window_class =
        app_id.isString() ? app_id.asString() : node["window_properties"]["class"].asString();
    const auto instance =
        app_id.isString() ? app_id.asString() : node["window_properties"]["instance"].asString();
    std::string icon;
    for (const auto& key : {window_class, instance, std::string("default")}) {
      if (!key.empty() && icons_[key].isString()) {
        icon = icons_[key].asString();
        break;
      }
    }
    result.push_back(format_window(window_format_, title, window_class, instance, icon));
  }
  for (const auto* children : {"nodes", "floating_nodes"}) {
    for (const auto& child : node[children]) {
      windows(child, result);
    }
  }
}

std::string WorkspaceTooltip::render(const Json::Value& node, const std::string& icon,
                                     const WorkspaceState& state) const {
  const auto value = node["name"].asString();
  const auto colon = value.find(':');
  const auto name = colon == std::string::npos ? value : value.substr(colon + 1);
  std::vector<std::string> keys;
  for (const auto& [active, key] :
       {std::pair{state.urgent, "urgent"}, std::pair{state.focused, "focused"}}) {
    if (active) {
      keys.push_back(fmt::format("{}:{}", key, value));
      keys.emplace_back(key);
    }
  }
  keys.push_back(value);
  if (name != value) keys.push_back(name);
  if (state.visible) keys.emplace_back("visible");
  if (state.empty) keys.emplace_back("empty");
  if (state.persistent) keys.emplace_back("persistent");
  keys.emplace_back("default");
  std::string format = state.empty ? "{workspace}" : "{workspace}:\n{windows}";
  for (const auto& key : keys) {
    if (formats_[key].isString()) {
      format = formats_[key].asString();
      break;
    }
  }
  if (format.empty()) {
    return "";
  }
  std::vector<std::string> entries;
  windows(node, entries);
  std::string joined;
  bool first = true;
  for (const auto& entry : entries) {
    if (entry.empty()) continue;
    if (!first) joined += separator_;
    joined += entry;
    first = false;
  }
  return format_workspace(format, "tooltip", node, icon, joined);
}

}  // namespace waybar::modules::sway
