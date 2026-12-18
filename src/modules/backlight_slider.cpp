#include "modules/backlight_slider.hpp"

#include "ASlider.hpp"

namespace waybar::modules {

BacklightSlider::BacklightSlider(const std::string& id, const Json::Value& config)
    : ASlider(config, "backlight-slider", id),
      interval_(config_["interval"].isUInt() ? config_["interval"].asUInt() : 1000),
      backend(interval_, config["device"].isString() ? config["device"].asString() : "",
              [this] { this->dp.emit(); }) {}

void BacklightSlider::update() {
  uint16_t brightness = backend.get_scaled_brightness();
  scale_.set_value(brightness);
}

void BacklightSlider::onValueChanged() {
  auto brightness = scale_.get_value();
  backend.set_scaled_brightness(brightness);
}

}  // namespace waybar::modules
