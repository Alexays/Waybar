#pragma once

#include <fmt/format.h>

#include <fstream>
#include <optional>
#include <string>

#include "ALabel.hpp"
#include "util/sleeper_thread.hpp"

namespace waybar::modules {

class Temperature : public ALabel {
 public:
  Temperature(const std::string&, const Json::Value&);
  virtual ~Temperature() = default;
  auto update() -> void override;
  void suspend() override;
  void resume() override;

 private:
  float getTemperature();
  std::optional<int> getFanSpeed();
  bool isCritical(uint16_t);
  bool isWarning(uint16_t);

  std::string file_path_;
  std::string fan_path_;
  util::SleeperThread thread_;
};

}  // namespace waybar::modules
