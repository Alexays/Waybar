#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_test_macros.hpp>
#else
#include <catch2/catch.hpp>
#endif

#include "modules/sway/ipc/title_events.hpp"

using waybar::modules::sway::needsTreeRefresh;
using waybar::modules::sway::TitleUpdates;

TEST_CASE("Sway title changes only refresh modules that display them") {
  const auto focused = R"({"change":"title","container":{"focused":true}})";
  const auto background = R"({"change":"title","container":{"focused":false}})";

  CHECK(needsTreeRefresh(IPC_EVENT_WINDOW, background, TitleUpdates::All));
  CHECK_FALSE(needsTreeRefresh(IPC_EVENT_WINDOW, background, TitleUpdates::Focused));
  CHECK(needsTreeRefresh(IPC_EVENT_WINDOW, focused, TitleUpdates::Focused));
  CHECK_FALSE(needsTreeRefresh(IPC_EVENT_WINDOW, focused, TitleUpdates::Ignore));
}

TEST_CASE("Sway keeps other changes and ambiguous events") {
  CHECK(needsTreeRefresh(IPC_EVENT_WORKSPACE, R"({"change":"title"})", TitleUpdates::Ignore));
  CHECK(needsTreeRefresh(IPC_EVENT_WINDOW, R"({"change":"focus"})", TitleUpdates::Ignore));
  CHECK(needsTreeRefresh(IPC_EVENT_WINDOW, R"({"change":"title"})", TitleUpdates::Focused));
  CHECK(needsTreeRefresh(IPC_EVENT_WINDOW, R"({"change":"title","container":{"focused":0}})",
                         TitleUpdates::Focused));
  CHECK(needsTreeRefresh(IPC_EVENT_WINDOW, "{", TitleUpdates::Ignore));
}
