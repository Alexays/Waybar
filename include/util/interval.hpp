#pragma once

#include <chrono>

namespace waybar::util {

// "once" must survive conversion to the clock's finer ticks, both in
// SleeperThread::sleep_for and when aligning updates to a clock boundary.
inline constexpr auto kIntervalOnce =
    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::nanoseconds::max());

}  // namespace waybar::util
