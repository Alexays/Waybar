#include "util/backlight_backend.hpp"

#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_test_macros.hpp>
#else
#include <catch2/catch.hpp>
#endif

using waybar::util::BacklightBackend;
using waybar::util::BacklightDevice;

TEST_CASE("Backlight selection gives exact names precedence over wildcard matches", "[backlight]") {
  const std::vector<BacklightDevice> devices{
      {"ddcci6", 25, 100, true},
      {"ddcci*", 50, 100, true},
  };

  REQUIRE(BacklightBackend::best_device(devices, "ddcci*") == &devices[1]);
}

TEST_CASE("Backlight selection uses the first wildcard match or automatic fallback", "[backlight]") {
  const std::vector<BacklightDevice> devices{
      {"ddcci8", 25, 100, true},
      {"ddcci6", 50, 200, true},
      {"intel_backlight", 500, 1000, true},
      {"white:kbd_backlight", 1000, 2000, true, "leds"},
  };

  REQUIRE(BacklightBackend::best_device(devices, "ddcci*") == &devices[0]);
  REQUIRE(BacklightBackend::best_device(devices, "missing*") == &devices[2]);
}
