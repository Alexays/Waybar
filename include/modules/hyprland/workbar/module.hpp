#pragma once

#include "AModule.hpp"
#include "modules/hyprland/workbar/backend.hpp"
#include "modules/hyprland/workbar/widget.hpp"
#include "bar.hpp"

namespace waybar::modules::hyprland::workbar {

class Module : public AModule {
 public:
  Module(const std::string& id, const waybar::Bar& bar, const Json::Value& config);

  void update() override;

 private:
  const waybar::Bar& bar_;
  Backend backend_;
  Widget widget_;
};

}  // namespace waybar::modules::hyprland::workbar