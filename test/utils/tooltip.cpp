#include "util/tooltip.hpp"

#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_test_macros.hpp>
#else
#include <catch2/catch.hpp>
#endif

#include <pango/pangocairo.h>

#include <memory>
#include <string>

using waybar::util::limit_tooltip_markup;
using waybar::util::limit_tooltip_text;

namespace {

std::string repeat(const std::string& str, size_t count) {
  std::string result;
  for (size_t i = 0; i < count; ++i) {
    result += str;
  }
  return result;
}

std::string text(std::string str) {
  limit_tooltip_text(str);
  return str;
}

std::string markup(std::string str) {
  limit_tooltip_markup(str);
  return str;
}

}  // namespace

TEST_CASE("ellipsized tooltip paragraphs keep one line per window", "[tooltip]") {
  // Pango's paragraph ellipsization is what GtkLabel uses with wrapping disabled.
  // Exercise it without a display server, including markup and multibyte text.
  const auto unref = [](auto* object) { g_object_unref(object); };
  std::unique_ptr<PangoContext, decltype(unref)> context(
      pango_font_map_create_context(pango_cairo_font_map_get_default()), unref);
  std::unique_ptr<PangoLayout, decltype(unref)> layout(pango_layout_new(context.get()), unref);
  const auto title = repeat("日本語 &amp; a long title — ", 30);
  const auto str = "2:\n<b> " + title + "</b>\n Short title";
  pango_layout_set_markup(layout.get(), str.c_str(), -1);
  pango_layout_set_width(layout.get(), 300 * PANGO_SCALE);
  REQUIRE(pango_layout_get_line_count(layout.get()) > 3);
  pango_layout_set_ellipsize(layout.get(), PANGO_ELLIPSIZE_END);
  REQUIRE(pango_layout_is_ellipsized(layout.get()));
  REQUIRE(pango_layout_get_line_count(layout.get()) == 3);
  int width = 0;
  pango_layout_get_pixel_size(layout.get(), &width, nullptr);
  REQUIRE(width <= 300);
  const auto* last_line = pango_layout_get_line_readonly(layout.get(), 2);
  REQUIRE(std::string(pango_layout_get_text(layout.get()) + last_line->start_index,
                      last_line->length) == " Short title");
}

TEST_CASE("limit_tooltip_text", "[tooltip]") {
  SECTION("keeps text that GTK can wrap") {
    for (const std::string& str :
         {std::string(), std::string("Waybar"), repeat("word ", 800), repeat("中", 1000),
          repeat("a line\n", 127), repeat("https://example.org/path-", 100)}) {
      std::string copy = str;
      REQUIRE_FALSE(limit_tooltip_text(copy));
      REQUIRE(copy == str);
    }
  }

  SECTION("cuts a word that is too long for a line") {
    REQUIRE(text(repeat("W", 128)) == repeat("W", 128));
    REQUIRE(text(repeat("W", 129)) == repeat("W", 128) + "...");
    REQUIRE(text(repeat("W", 131)) == repeat("W", 128) + "...");
    REQUIRE(text("a title " + repeat("é", 3000) + " - app") ==
            "a title " + repeat("é", 128) + "...");
    // Spaces are not wrapped either
    REQUIRE(text(repeat(" ", 3000)).size() == 131);
    REQUIRE(text(repeat("\u00a0", 3000)) == repeat("\u00a0", 128) + "...");
  }

  SECTION("cuts after too many lines") {
    REQUIRE(text(repeat("\n", 3000)) == repeat("\n", 128) + "...");
    REQUIRE(text(repeat("a\r\n", 3000)) == repeat("a\r\n", 128) + "...");
    REQUIRE(text(repeat("a ", 3000)) == repeat("a ", 128) + "...");
    REQUIRE(text(repeat("a ", 3000)) == repeat("a ", 128) + "...");
  }

  SECTION("cuts too much text") {
    REQUIRE(text(repeat("W ", 2048)) == repeat("W ", 2048));
    REQUIRE(text(repeat("W ", 100000)) == repeat("W ", 2048) + "...");
  }

  SECTION("reads up to the first NUL, like GTK") {
    REQUIRE(text(repeat("W", 3000) + std::string(1, '\0') + "\xff") == repeat("W", 128) + "...");
  }

  SECTION("counts what precedes the first invalid byte, which is what Pango draws") {
    REQUIRE(text(repeat("W", 3000) + "\xff") == repeat("W", 128) + "...");
    const std::string str = repeat("W", 100) + "\xff" + repeat("W", 3000);
    REQUIRE(text(str) == str);
  }
}

TEST_CASE("ellipsized tooltip preparation bounds entries without dropping later rows",
          "[tooltip]") {
  using waybar::util::prepare_tooltip_markup;
  const auto input = "<b>" + repeat("é", 300) + "</b>\nSecond window";
  REQUIRE(prepare_tooltip_markup(input, true) == repeat("é", 128) + "...\nSecond window");
  // Existing callers retain the original wrapping-mode safety policy.
  REQUIRE(prepare_tooltip_markup(input) == repeat("é", 128) + "...");
  const auto many = prepare_tooltip_markup(repeat("window\n", 300), true);
  REQUIRE(std::count(many.begin(), many.end(), '\n') <= 128);
  REQUIRE(many.ends_with("..."));
  const auto huge = prepare_tooltip_markup(repeat("title ", 3000), true);
  REQUIRE(Glib::ustring(huge).size() <= waybar::util::tooltip_max_chars + 3);
}

TEST_CASE("limit_tooltip_markup", "[tooltip]") {
  SECTION("counts the text, not the markup") {
    for (const std::string& str :
         {std::string("<b>Waybar</b>"), repeat("&amp;", 128),
          "<span font_family=\"" + repeat("W", 200) + "\">a</span>", repeat("<b>word</b> ", 800),
          repeat("<a href=\"https://example.org\">link</a> ", 800)}) {
      REQUIRE(markup(str) == str);
    }
  }

  SECTION("drops the markup of a tooltip that is cut") {
    REQUIRE(markup("<b>" + repeat("&lt;", 3000) + "</b>") == repeat("&lt;", 128) + "...");
    REQUIRE(markup(repeat("<i>a</i>\n", 3000)) == repeat("a\n", 128) + "...");
    REQUIRE(markup("<a href=\"\">" + repeat("W", 3000) + "</a>") == repeat("W", 128) + "...");
    REQUIRE(markup(repeat("W", 3000) + std::string(1, '\0') + "<") == repeat("W", 128) + "...");
  }

  SECTION("leaves alone what GTK cannot parse") {
    const std::string str = "<b>" + repeat("W", 3000);
    REQUIRE(markup(str) == str);
  }
}
