#pragma once

#include <pulse/volume.h>

#include <algorithm>
#include <cmath>

namespace waybar::util {

// Rounds up, as drivers that store whole percents (e.g. OSS) truncate what they are given.
inline pa_volume_t percent_to_volume(double percent) {
  return std::ceil(std::clamp(percent * PA_VOLUME_NORM / 100, 0.0, double{PA_VOLUME_MAX}));
}

inline pa_volume_t step_volume(pa_volume_t volume, double step) {
  // Drop the rounding of the last conversion so that it does not add up.
  const double percent = std::round(volume * 10000.0 / PA_VOLUME_NORM) / 100;
  return percent_to_volume(percent + step);
}

}  // namespace waybar::util
