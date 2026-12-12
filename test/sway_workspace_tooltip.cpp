#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_test_macros.hpp>
#else
#include <catch2/catch.hpp>
#endif

#include <fmt/format.h>

#include "modules/sway/workspace_tooltip.hpp"
#include "util/tooltip.hpp"

using waybar::modules::sway::workspace_state;
using waybar::modules::sway::WorkspaceTooltip;

namespace {
std::string workspace_tooltip(const Json::Value& node, const Json::Value& config,
                              const std::string& icon) {
  return WorkspaceTooltip(config).render(node, icon, workspace_state(node));
}

Json::Value workspace() {
  Json::Value node;
  node["name"] = "1:dev";
  node["num"] = 1;
  node["output"] = "DP-1";
  return node;
}

Json::Value view(const std::string& title, const std::string& app_id) {
  Json::Value node;
  node["type"] = "con";
  node["name"] = title;
  node["app_id"] = app_id;
  return node;
}
}  // namespace

TEST_CASE("Sway tooltip traverses tiled and floating views, not named splits", "[sway][tooltip]") {
  auto ws = workspace();
  Json::Value split;
  split["name"] = "Named split";
  split["type"] = "con";
  split["nodes"].append(view("Full terminal title", "foot"));
  ws["nodes"].append(split);
  auto xwayland = view("Inbox", "unused");
  xwayland.removeMember("app_id");
  xwayland["window"] = 123;
  xwayland["window_properties"]["class"] = "Firefox";
  ws["floating_nodes"].append(xwayland);
  ws["nodes"].append(view("Classless title", ""));

  Json::Value config;
  config["window-rewrite"][".*"] = "icon";
  REQUIRE(workspace_tooltip(ws, config, "icon") ==
          "1:dev:\nfoot — Full terminal title\n — Classless title\nFirefox — Inbox");
  config["tooltip-format-window"] = "{title} ({class})";
  config["tooltip-window-separator"] = " | ";
  config["tooltips"]["default"] = "{index}/{name}/{workspace}/{output}/{icon}: {windows}";
  REQUIRE(
      workspace_tooltip(ws, config, "icon") ==
      "1/dev/1:dev/DP-1/icon: Full terminal title (foot) | Classless title () | Inbox (Firefox)");
}

TEST_CASE("Sway tooltip names its workspace field explicitly", "[sway][tooltip]") {
  auto ws = workspace();
  ws["name"] = "2:web<&>";
  Json::Value config;
  config["tooltips"]["default"] = "{workspace}|{name}";
  REQUIRE(workspace_tooltip(ws, config, "") == "2:web&lt;&amp;&gt;|web&lt;&amp;&gt;");
  config["tooltips"]["default"] = "{value}";
  REQUIRE_THROWS_AS(workspace_tooltip(ws, config, ""), fmt::format_error);
}

TEST_CASE("Sway tooltip escapes compositor text but permits configured markup", "[sway][tooltip]") {
  auto ws = workspace();
  ws["name"] = "2:<dev>&";
  ws["output"] = "<output>";
  ws["nodes"].append(view("<b>& \"title\" {title}", "app<&>"));
  Json::Value config;
  config["tooltips"]["default"] = "<b>{workspace}</b> {output}\n{windows}";
  REQUIRE(workspace_tooltip(ws, config, "") ==
          "<b>2:&lt;dev&gt;&amp;</b> &lt;output&gt;\n"
          "app&lt;&amp;&gt; — &lt;b&gt;&amp; &quot;title&quot; {title}");
}

TEST_CASE("Sway tooltip handles empty persistent workspaces and state selection",
          "[sway][tooltip]") {
  auto ws = workspace();
  ws["target_output"] = "DP-1";
  Json::Value config;
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev");
  config["tooltips"]["default"] = "default";
  config["tooltips"]["persistent"] = "persistent";
  REQUIRE(workspace_tooltip(ws, config, "") == "persistent");
  config["tooltips"]["empty"] = "";
  REQUIRE(workspace_tooltip(ws, config, "").empty());
  config["tooltips"]["1:dev"] = "named";
  REQUIRE(workspace_tooltip(ws, config, "") == "named");
  ws["nodes"].append(view("title", "app"));
  ws["nodes"][0]["focused"] = true;
  config["tooltips"]["focused"] = "focused";
  REQUIRE(workspace_tooltip(ws, config, "") == "focused");
  ws["nodes"][0]["urgent"] = true;
  config["tooltips"]["urgent:1:dev"] = "urgent named";
  REQUIRE(workspace_tooltip(ws, config, "") == "urgent named");
}

TEST_CASE("Sway tooltip state precedence includes nested floating windows", "[sway][tooltip]") {
  auto ws = workspace();
  Json::Value split;
  split["floating_nodes"].append(view("title", "app"));
  split["floating_nodes"][0]["urgent"] = true;
  split["floating_nodes"][0]["focused"] = true;
  ws["nodes"].append(split);
  ws["visible"] = true;
  Json::Value config;
  auto& formats = config["tooltips"];
  formats["default"] = "default";
  formats["visible"] = "visible";
  formats["dev"] = "trimmed";
  formats["1:dev"] = "full";
  formats["focused"] = "focused";
  formats["focused:1:dev"] = "focused named";
  formats["urgent"] = "urgent";
  formats["urgent:1:dev"] = "urgent named";
  for (const auto* key : {"urgent:1:dev", "urgent", "focused:1:dev", "focused", "1:dev", "dev",
                          "visible", "default"}) {
    CAPTURE(key);
    REQUIRE(workspace_tooltip(ws, config, "") == formats[key].asString());
    formats.removeMember(key);
  }
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\napp — title");
}

TEST_CASE("Sway tooltip uses safe defaults for wrong configuration types", "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("title", "app"));
  Json::Value config;
  config["tooltips"] = "not an object";
  config["tooltip-format-window"] = 42;
  config["tooltip-window-separator"] = false;
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\napp — title");
  config["tooltips"] = Json::Value(Json::objectValue);
  config["tooltips"]["1:dev"] = true;
  config["tooltips"]["default"] = "fallback";
  REQUIRE(workspace_tooltip(ws, config, "") == "fallback");
}

TEST_CASE("Sway tooltip handles null XWayland app IDs and missing metadata", "[sway][tooltip]") {
  auto ws = workspace();
  Json::Value x11;
  x11["type"] = "con";
  x11["app_id"] = Json::nullValue;
  x11["window"] = 123;
  x11["window_properties"]["class"] = "XTerm";
  x11["name"] = "X title";
  ws["nodes"].append(x11);
  Json::Value anonymous;
  anonymous["type"] = "con";
  anonymous["shell"] = "xdg_shell";
  ws["floating_nodes"].append(anonymous);
  Json::Value config;
  config["tooltip-format-window"] = "[{class}] {title}";
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n[XTerm] X title\n[] ");
  ws["nodes"][0]["app_id"] = "native-id";
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n[native-id] X title\n[] ");
}

TEST_CASE("Sway tooltip preserves Unicode and long titles without button rewrites",
          "[sway][tooltip]") {
  auto ws = workspace();
  const auto title = std::string(4096, 'x') + " — 日本語 🦊";
  ws["nodes"].append(view(title, "app"));
  Json::Value config;
  config["format"] = "{icon}";
  config["window-rewrite"][".*"] = "compact";
  config["window-rewrite-default"] = "compact";
  config["format-window-separator"] = "button separator";
  REQUIRE(workspace_tooltip(ws, config, "icon") == "1:dev:\napp — " + title);
  config["disable-markup"] = true;
  ws["nodes"][0]["name"] = "<unsafe>&";
  REQUIRE(workspace_tooltip(ws, config, "icon") == "1:dev:\napp — &lt;unsafe&gt;&amp;");
}

TEST_CASE("Sway tooltip handles empty separators and suppressed window text", "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("first", "app"));
  ws["floating_nodes"].append(view("second", "app"));
  Json::Value config;
  config["tooltip-format-window"] = "{title}";
  config["tooltip-window-separator"] = "";
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\nfirstsecond");
  config["tooltip-format-window"] = "";
  config["tooltips"]["empty"] = "wrong: workspace still has windows";
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n");
  config["tooltips"]["default"] = "";
  REQUIRE(workspace_tooltip(ws, config, "").empty());
}

TEST_CASE("Sway tooltip tracks windows moved between workspaces", "[sway][tooltip]") {
  auto source = workspace();
  auto destination = workspace();
  destination["name"] = "2:web";
  source["nodes"].append(view("moved", "app"));
  Json::Value config;
  REQUIRE(workspace_tooltip(source, config, "") == "1:dev:\napp — moved");
  REQUIRE(workspace_tooltip(destination, config, "") == "2:web");
  destination["floating_nodes"].append(source["nodes"][0]);
  source["nodes"].clear();
  REQUIRE(workspace_tooltip(source, config, "") == "1:dev");
  REQUIRE(workspace_tooltip(destination, config, "") == "2:web:\napp — moved");
  destination["floating_nodes"][0]["app_id"] = "new-app";
  destination["output"] = "DP-2";
  config["tooltips"]["default"] = "{output}: {windows}";
  REQUIRE(workspace_tooltip(destination, config, "") == "DP-2: new-app — moved");
}

TEST_CASE("Sway tooltip exposes native app IDs and XWayland instances", "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("native title", "org.example.App"));
  ws["nodes"][0]["window_properties"]["instance"] = "not-native";
  Json::Value x11;
  x11["window"] = 123;
  x11["window_properties"]["class"] = "XTerm";
  x11["window_properties"]["instance"] = "terminal<&>";
  x11["name"] = "X title";
  ws["floating_nodes"].append(x11);
  Json::Value config;
  config["tooltip-format-window"] = "{title} [{instance}] ({class})";
  REQUIRE(workspace_tooltip(ws, config, "") ==
          "1:dev:\nnative title [org.example.App] (org.example.App)\n"
          "X title [terminal&lt;&amp;&gt;] (XTerm)");
  ws["floating_nodes"][0]["window_properties"].removeMember("instance");
  config["tooltip-format-window"] = "[{instance}]";
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n[org.example.App]\n[]");
}

TEST_CASE("Sway tooltip glyph lookup prefers class then instance then default", "[sway][tooltip]") {
  auto ws = workspace();
  Json::Value x11;
  x11["window"] = 123;
  x11["window_properties"]["class"] = "XTerm";
  x11["window_properties"]["instance"] = "terminal<&>";
  x11["name"] = "title";
  ws["nodes"].append(x11);
  Json::Value config;
  config["tooltip-format-window"] = "{icon} {title}";
  auto& icons = config["tooltip-window-icons"];
  icons["XTerm"] = "";
  icons["terminal<&>"] = "instance glyph";
  icons["default"] = "fallback";
  REQUIRE(workspace_tooltip(ws, config, "workspace icon") == "1:dev:\n title");
  icons.removeMember("XTerm");
  REQUIRE(workspace_tooltip(ws, config, "workspace icon") == "1:dev:\ninstance glyph title");
  icons.removeMember("terminal<&>");
  REQUIRE(workspace_tooltip(ws, config, "workspace icon") == "1:dev:\nfallback title");
  icons["xterm"] = "wrong case";
  icons["XTerm"] = 42;
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\nfallback title");
  icons["XTerm"] = "";
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n title");
  icons.removeMember("XTerm");
  icons.removeMember("default");
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n title");
  icons = false;
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n title");
}

TEST_CASE("Sway tooltip glyphs use raw app IDs and stay independent of workspace icons",
          "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("<title>", "app<&>"));
  Json::Value config;
  config["tooltips"]["default"] = "{icon}: {windows}";
  config["tooltip-format-window"] = "{icon} {title}";
  config["tooltip-window-icons"]["app<&>"] = "<b></b>";
  config["window-rewrite"][".*"] = "button rewrite";
  REQUIRE(workspace_tooltip(ws, config, "workspace icon") ==
          "workspace icon: <b></b> &lt;title&gt;");
  ws["nodes"][0]["app_id"] = "other-app";
  REQUIRE(workspace_tooltip(ws, config, "workspace icon") == "workspace icon:  &lt;title&gt;");
}

TEST_CASE("Sway tooltip title rewrites strip the last spaced em dash suffix", "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("Project — document — Firefox", "firefox"));
  ws["floating_nodes"].append(view("日本語 🦊 — Browser", "browser"));
  ws["nodes"].append(view("Unchanged title", "foot"));
  Json::Value config;
  config["tooltip-format-window"] = "{title}";
  config["tooltip-title-rewrite"]["(.*) — .*"] = "$1";
  config["window-rewrite"][".*"] = "button icon";
  REQUIRE(workspace_tooltip(ws, config, "") ==
          "1:dev:\nProject — document\nUnchanged title\n日本語 🦊");
  REQUIRE(ws["nodes"][0]["name"].asString() == "Project — document — Firefox");
}

TEST_CASE("Sway tooltip Firefox documentation example matches its app ID and suffix",
          "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("Project — notes — Mozilla Firefox", "org.mozilla.firefox"));
  ws["floating_nodes"].append(view("Terminal — project", "foot"));
  Json::Value config;
  config["tooltip-format-window"] = "{icon} {title} [{instance}]";
  config["tooltip-title-rewrite"]["(.*) — Mozilla Firefox"] = "$1";
  config["tooltip-window-icons"]["org.mozilla.firefox"] = "";
  config["tooltip-window-icons"]["foot"] = "";
  REQUIRE(workspace_tooltip(ws, config, "") ==
          "1:dev:\n Project — notes [org.mozilla.firefox]\n Terminal — project [foot]");
  ws["nodes"][0]["name"] = "Mozilla Firefox — Project";
  REQUIRE(workspace_tooltip(ws, config, "") ==
          "1:dev:\n Mozilla Firefox — Project [org.mozilla.firefox]\n Terminal — project "
          "[foot]");
}

TEST_CASE("Sway tooltip title rewrites escape replacements and tolerate invalid rules",
          "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("<document> — App", "app"));
  Json::Value config;
  config["tooltip-format-window"] = "{title} [{class}]";
  config["tooltip-title-rewrite"]["(.*) — .*"] = "<b>$1</b>";
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n&lt;b&gt;&lt;document&gt;&lt;/b&gt; [app]");
  config["tooltip-title-rewrite"] = false;
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n&lt;document&gt; — App [app]");
  config["tooltip-title-rewrite"] = Json::Value(Json::objectValue);
  config["tooltip-title-rewrite"]["["] = "invalid regex";
  config["tooltip-title-rewrite"][".*"] = 42;
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n&lt;document&gt; — App [app]");
  config["tooltip-title-rewrite"][".*"] = "";
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\n [app]");
}

TEST_CASE("Sway tooltip validates format placeholders", "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("title", "app"));
  Json::Value config;
  const auto error_message = [&]() -> std::string {
    try {
      workspace_tooltip(ws, config, "");
    } catch (const fmt::format_error& e) {
      return e.what();
    }
    return "";
  };

  SECTION("unknown per-window placeholder identifies the option and supported fields") {
    config["tooltip-format-window"] = "{title} [{unknown}]";
    const auto message = error_message();
    REQUIRE(message.find("tooltip-format-window \"{title} [{unknown}]\"") != std::string::npos);
    REQUIRE(message.find("Supported placeholders: {title}, {class}, {instance}, {icon}") !=
            std::string::npos);
  }
  SECTION("unknown workspace placeholder identifies the selected tooltip key") {
    config["tooltips"]["1:dev"] = "{instance}";
    const auto message = error_message();
    REQUIRE(message.find("tooltips[\"1:dev\"] \"{instance}\"") != std::string::npos);
    REQUIRE(message.find("Supported placeholders: {workspace}, {index}, {name}, {output}, {icon}, "
                         "{windows}") != std::string::npos);
  }
  SECTION("malformed format retains option context") {
    config["tooltip-format-window"] = "{title";
    REQUIRE(error_message().find("tooltip-format-window \"{title\"") != std::string::npos);
  }
}

TEST_CASE("Sway tooltip safety pipeline preserves windows after long titles", "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view(std::string(300, 'x'), "browser"));
  ws["floating_nodes"].append(view("Later terminal", "foot"));
  Json::Value config;
  config["tooltip-format-window"] = "{title}";
  const auto rendered = workspace_tooltip(ws, config, "");
  const auto bounded = waybar::util::prepare_tooltip_markup(rendered, true);
  REQUIRE(bounded == "1:dev:\n" + std::string(128, 'x') + "...\nLater terminal");
  REQUIRE(bounded.size() < rendered.size());
}

TEST_CASE("Sway tooltip normalizes application line breaks but keeps format newlines",
          "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("Title\nwith\rbreaks\u2028and\u2029separators", "app\nclass"));
  Json::Value config;
  config["tooltip-format-window"] = "{title} [{class}] [{instance}]";
  REQUIRE(workspace_tooltip(ws, config, "") ==
          "1:dev:\nTitle with breaks and separators [app class] [app class]");
}

TEST_CASE("Sway tooltip caches configuration and skips explicitly disabled content",
          "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("Title — App", "app"));
  Json::Value config;
  config["tooltip-format-window"] = "{title}";
  config["tooltip-title-rewrite"]["(.*) — App"] = "$1";
  WorkspaceTooltip renderer(config);
  config["tooltip-title-rewrite"]["(.*) — App"] = "changed";
  REQUIRE(renderer.render(ws, "", workspace_state(ws)) == "1:dev:\nTitle");
  config["tooltips"]["default"] = "";
  WorkspaceTooltip disabled(config);
  ws["nodes"][0]["name"] = Json::Value(Json::objectValue);
  REQUIRE(disabled.render(ws, "", workspace_state(ws)).empty());
}

TEST_CASE("Sway tooltip and button share empty-workspace visibility fallback", "[sway][tooltip]") {
  auto ws = workspace();
  const auto state = workspace_state(ws);
  REQUIRE(state.empty);
  REQUIRE(state.visible);
  Json::Value config;
  config["tooltips"]["visible"] = "visible workspace";
  REQUIRE(WorkspaceTooltip(config).render(ws, "", state) == "visible workspace");
}

TEST_CASE("Sway tooltip reflects fresh tree snapshots", "[sway][tooltip]") {
  auto ws = workspace();
  ws["nodes"].append(view("old", "app"));
  Json::Value config;
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\napp — old");
  ws["nodes"][0]["name"] = "new";
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev:\napp — new");
  ws["nodes"].clear();
  REQUIRE(workspace_tooltip(ws, config, "") == "1:dev");
  ws["name"] = "renamed";
  REQUIRE(workspace_tooltip(ws, config, "") == "renamed");
}
