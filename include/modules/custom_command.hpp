#pragma once

#include <json/json.h>

#include <string>

#include "util/command.hpp"

namespace waybar::modules {

// A queued update may run while the next exec is still in progress. Publishing the empty
// result of a successful exec-if would hide the module until exec finishes.
inline util::command::res run_custom_command(const Json::Value& config,
                                             const std::string& output_name) {
  if (config["exec-if"].isString()) {
    auto check = util::command::execNoRead(config["exec-if"].asString());
    if (check.exit_code != 0) {
      return check;
    }
  }
  if (config["exec"].isString()) {
    return util::command::exec(config["exec"].asString(), output_name);
  }
  return {0, ""};
}

}  // namespace waybar::modules
