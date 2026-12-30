#include "util/audio_volume.hpp"

#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_test_macros.hpp>
#else
#include <catch2/catch.hpp>
#endif

using waybar::util::percent_to_volume;
using waybar::util::step_volume;

// PulseAudio's OSS driver keeps whole percents and truncates in both directions.
static int oss_percent(pa_volume_t volume) { return volume * 100 / PA_VOLUME_NORM; }
static pa_volume_t oss_volume(int percent) { return percent * PA_VOLUME_NORM / 100; }

TEST_CASE("Volume scroll moves by whole percents on truncating drivers", "[audio]") {
  for (double step : {1.0, 1.0005, 1.0017}) {
    for (int percent = 0; percent < 100; ++percent) {
      REQUIRE(oss_percent(step_volume(oss_volume(percent), step)) == percent + 1);
    }
  }
  for (int percent = 100; percent > 0; --percent) {
    REQUIRE(oss_percent(step_volume(oss_volume(percent), -1)) == percent - 1);
  }
}

TEST_CASE("Volume percents survive truncating drivers", "[audio]") {
  for (int percent = 0; percent <= 100; ++percent) {
    REQUIRE(oss_percent(percent_to_volume(percent)) == percent);
  }
  REQUIRE(percent_to_volume(100) == PA_VOLUME_NORM);
}

TEST_CASE("Fractional volume steps do not drift", "[audio]") {
  pa_volume_t volume = 0;
  for (int i = 0; i < 1000; ++i) {
    volume = step_volume(volume, 0.1);
  }
  REQUIRE(volume == PA_VOLUME_NORM);
  for (int i = 0; i < 1000; ++i) {
    volume = step_volume(volume, -0.1);
  }
  REQUIRE(volume == PA_VOLUME_MUTED);
}

TEST_CASE("Volume scroll stops at the lower limit", "[audio]") {
  REQUIRE(step_volume(100, -1) == PA_VOLUME_MUTED);
}
