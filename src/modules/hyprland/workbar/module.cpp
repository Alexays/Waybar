#include "modules/hyprland/workbar/module.hpp"

namespace waybar::modules::hyprland::workbar {

Module::Module(const std::string& id, const waybar::Bar& bar, const Json::Value& config) : AModule(config, "workbar", id), bar_(bar) {
  widget_.set_name("workbar");

  widget_.get_style_context()->add_class(MODULE_CLASS);

  if (!id.empty()) {
    widget_.get_style_context()->add_class(id);
  }

  event_box_.add(widget_);

  backend_.setUpdateCallback([this]() { dp.emit(); });

  dp.emit();
}

void Module::update() {
  widget_.setWorkspaces(backend_.getWorkspaces(bar_.output->name));

  AModule::update();
}

}  // namespace waybar::modules::hyprland::workbar