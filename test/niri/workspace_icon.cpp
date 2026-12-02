#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_test_macros.hpp>
#else
#include <catch2/catch.hpp>
#endif

#include "modules/niri/workspace_icon.hpp"

using waybar::modules::niri::get_workspace_icon;

namespace {

Json::Value makeIcons() {
  Json::Value icons(Json::objectValue);
  icons["urgent"] = "U";
  icons["focused"] = "F";
  icons["active"] = "A";
  icons["empty"] = "E";
  icons["default"] = "D";
  return icons;
}

Json::Value makeWorkspace() {
  Json::Value workspace(Json::objectValue);
  workspace["idx"] = 1;
  workspace["is_urgent"] = false;
  workspace["is_focused"] = false;
  workspace["is_active"] = false;
  workspace["active_window_id"] = 1;
  return workspace;
}

}  // namespace

TEST_CASE("focused icon takes precedence over active icon", "[niri][workspace_icon]") {
  const auto icons = makeIcons();
  auto workspace = makeWorkspace();
  workspace["is_focused"] = true;
  workspace["is_active"] = true;

  REQUIRE(get_workspace_icon("value", workspace, icons) == "F");
}

TEST_CASE("urgent icon takes precedence over focused and active icons", "[niri][workspace_icon]") {
  const auto icons = makeIcons();
  auto workspace = makeWorkspace();
  workspace["is_urgent"] = true;
  workspace["is_focused"] = true;
  workspace["is_active"] = true;

  REQUIRE(get_workspace_icon("value", workspace, icons) == "U");
}

TEST_CASE("active icon is used for a workspace active on its output", "[niri][workspace_icon]") {
  const auto icons = makeIcons();
  auto workspace = makeWorkspace();
  workspace["is_active"] = true;

  REQUIRE(get_workspace_icon("value", workspace, icons) == "A");
}

TEST_CASE("empty icon is used before fallback icons", "[niri][workspace_icon]") {
  const auto icons = makeIcons();
  auto workspace = makeWorkspace();
  workspace["active_window_id"] = Json::Value::nullRef;

  REQUIRE(get_workspace_icon("value", workspace, icons) == "E");
}
