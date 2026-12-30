#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_test_macros.hpp>
#else
#include <catch2/catch.hpp>
#endif

#include <sstream>

#include "modules/sway/tab_tree.hpp"

using waybar::modules::sway::tab_items;

TEST_CASE("Sway tabs follow the visible workspace of the bar's output", "[sway-tabs]") {
  std::istringstream input(R"({
    "nodes": [
      {"name":"DP-1","current_workspace":"2","nodes":[
        {"type":"workspace","name":"1","layout":"tabbed","nodes":[{"id":10}]},
        {"type":"workspace","name":"2","layout":"tabbed","focus":[22,21],"nodes":[
          {"id":21,"name":"Editor","app_id":"editor","urgent":true},
          {"id":22,"name":null,"window_properties":{"class":"XTerm"},"focused":true}
        ]}
      ]},
      {"name":"DP-2","current_workspace":"3","nodes":[
        {"type":"workspace","name":"3","layout":"tabbed","nodes":[{"id":30}]}
      ]}
    ]})");
  Json::Value root;
  input >> root;
  auto& ws = root["nodes"][0]["nodes"][1];

  SECTION("keep tree order, resolve XWayland classes and mark active and urgent tabs") {
    const auto items = tab_items(root, "DP-1");
    REQUIRE(items.size() == 2);
    CHECK(items[0].id == 21);
    CHECK(items[0].title == "Editor");
    CHECK(items[0].focus_id == items[0].id);
    CHECK(items[0].urgent);
    CHECK(items[1].title == "XTerm");
    CHECK(items[1].active);
    const auto other = tab_items(root, "DP-2");
    REQUIRE(other.size() == 1);
    CHECK(other.front().id == 30);
    CHECK(tab_items(root, "missing").empty());
  }

  SECTION("floating focus preserves the current tiling tab") {
    ws["focus"][0] = 99;
    ws["focus"][1] = 22;
    ws["floating_nodes"][0]["id"] = 99;
    ws["floating_nodes"][0]["focused"] = true;
    ws["nodes"][1]["focused"] = false;
    const auto items = tab_items(root, "DP-1");
    REQUIRE(items.size() == 2);
    CHECK(items[1].current);
    CHECK_FALSE(items[1].active);
  }

  SECTION("a grouped tab represents a single container and uses its focused leaf") {
    auto& group = ws["nodes"][1];
    group["focused"] = false;
    group["layout"] = "splith";
    group["focus"][0] = 32;
    group["nodes"][0]["id"] = 31;
    group["nodes"][1]["id"] = 32;
    group["nodes"][1]["focused"] = true;
    group["nodes"][1]["name"] = "Terminal";
    const auto items = tab_items(root, "DP-1");
    REQUIRE(items.size() == 2);
    CHECK(items[1].id == 22);
    CHECK(items[1].focus_id == 32);
    CHECK(items[1].title == "Terminal");
    CHECK(items[1].active);
    CHECK_FALSE(items[1].current);

    group["focus"][0] = 31;
    group["nodes"][0]["focused"] = true;
    group["nodes"][1]["focused"] = false;
    const auto changed = tab_items(root, "DP-1");
    REQUIRE(changed.size() == 2);
    CHECK(changed[1].id == items[1].id);
    CHECK(changed[1].focus_id == 31);

    // Switching away must not lose the window to restore on the next click.
    group["nodes"][0]["focused"] = false;
    ws["focus"][0] = 21;
    ws["focus"][1] = 22;
    ws["nodes"][0]["focused"] = true;
    const auto inactive = tab_items(root, "DP-1");
    REQUIRE(inactive.size() == 2);
    CHECK_FALSE(inactive[1].active);
    CHECK_FALSE(inactive[1].current);
    CHECK(inactive[1].focus_id == 31);
  }

  SECTION("fold line breaks and preserve literal markup in titles") {
    ws["nodes"][0]["name"] = "<Editor> & file\nline\rnext\u2028part\u2029end";
    const auto items = tab_items(root, "DP-1");
    REQUIRE(items.size() == 2);
    CHECK(items[0].title == "<Editor> & file line next part end");
  }

  SECTION("follow lone split children but ignore nested or empty strips") {
    const auto inner = ws;
    ws["nodes"].clear();
    CHECK(tab_items(root, "DP-1").empty());
    ws["layout"] = "splitv";
    ws["nodes"].append(inner);
    CHECK(tab_items(root, "DP-1").size() == 2);
    ws["layout"] = "stacked";
    CHECK(tab_items(root, "DP-1").empty());
    ws["layout"] = "splith";
    ws["nodes"].append(inner);
    CHECK(tab_items(root, "DP-1").empty());
  }
}
