#include "modules/niri/workspace.hpp"

#include <gdkmm/pixbuf.h>
#include <giomm/desktopappinfo.h>
#include <giomm/icon.h>
#include <gtkmm/icontheme.h>
#include <gtkmm/image.h>
#include <spdlog/spdlog.h>

#include <algorithm>

#include "modules/niri/backend.hpp"
#include "modules/niri/workspaces.hpp"
#include "util/tooltip.hpp"

namespace waybar::modules::niri {

Workspace::Workspace(const Json::Value& workspace_data, Workspaces& manager)
    : manager_(manager),
      id_(workspace_data["id"].asUInt64()),
      box_(Gtk::ORIENTATION_HORIZONTAL, 0),
      taskbar_box_(Gtk::ORIENTATION_HORIZONTAL, 0) {
  if (manager_.config()["workspace-taskbar"]["orientation"].asString() == "vertical") {
    box_.set_orientation(Gtk::ORIENTATION_VERTICAL);
    taskbar_box_.set_orientation(Gtk::ORIENTATION_VERTICAL);
  }

  button_.add(box_);
  box_.pack_start(label_, false, false, 0);
  box_.pack_start(taskbar_box_, false, false, 0);

  button_.set_relief(Gtk::RELIEF_NONE);
  button_.get_style_context()->add_class("niri-workspace");

  // GtkButton raises its input window over its children every time it is mapped, so once the
  // workspace button is hidden and shown again (current-only) it takes every click meant for the
  // taskbar buttons inside it. Put it back under them, after GtkButton's own map.
  const auto& taskbar_cfg = manager_.config()["workspace-taskbar"];
  if (taskbar_cfg.isObject() && taskbar_cfg["enable"].asBool()) {
    button_.signal_map().connect(
        [this] {
          if (auto window = button_.get_event_window()) window->lower();
        },
        true);
  }

  if (!manager_.config()["disable-click"].asBool()) {
    const auto ws_id = id_;
    button_.signal_pressed().connect([ws_id] {
      try {
        Json::Value request(Json::objectValue);
        auto& action = (request["Action"] = Json::Value(Json::objectValue));
        auto& focusWorkspace = (action["FocusWorkspace"] = Json::Value(Json::objectValue));
        auto& reference = (focusWorkspace["reference"] = Json::Value(Json::objectValue));
        reference["Id"] = ws_id;
        IPC::send(request);
      } catch (const std::exception& e) {
        spdlog::error("Niri: error focusing workspace: {}", e.what());
      }
    });
  }

  button_.show_all();
}

void Workspace::update(const Json::Value& data, const std::vector<Json::Value>& all_windows,
                       const std::string& windows_str, std::size_t total) {
  // ── CSS classes ──────────────────────────────────────────────────────────
  auto style = button_.get_style_context();

  auto setClass = [&](const char* cls, bool on) {
    if (on)
      style->add_class(cls);
    else
      style->remove_class(cls);
  };

  setClass("focused", data["is_focused"].asBool());
  setClass("active", data["is_active"].asBool());
  setClass("urgent", data["is_urgent"].asBool());
  setClass("empty", data["active_window_id"].isNull());
  setClass("current_output",
           data["output"] && data["output"].asString() == manager_.bar().output->name);

  // ── Workspace label ───────────────────────────────────────────────────────
  std::string name;
  if (data["name"]) {
    name = data["name"].asString();
  } else {
    name = std::to_string(data["idx"].asUInt());
  }

  button_.set_name("niri-workspace-" + name);

  const auto& cfg = manager_.config();

  if (cfg["format"].isString()) {
    auto format = cfg["format"].asString();
    name = fmt::format(fmt::runtime(format), fmt::arg("icon", manager_.getIcon(name, data)),
                       fmt::arg("value", name), fmt::arg("name", data["name"].asString()),
                       fmt::arg("index", data["idx"].asUInt()),
                       fmt::arg("output", data["output"].asString()), fmt::arg("total", total),
                       fmt::arg("windows", windows_str));
  }

  if (!cfg["disable-markup"].asBool()) {
    label_.set_markup(name);
  } else {
    label_.set_text(name);
  }

  // ── Visibility ───────────────────────────────────────────────────────────
  const bool alloutputs = cfg["all-outputs"].asBool();
  if (cfg["current-only"].asBool()) {
    const auto* prop = alloutputs ? "is_focused" : "is_active";
    data[prop].asBool() ? button_.show() : button_.hide();
  } else if (cfg["hide-empty"].asBool()) {
    (data["active_window_id"].isNull() && !data["is_focused"].asBool()) ? button_.hide()
                                                                        : button_.show();
  } else {
    button_.show();
  }

  // ── Taskbar ───────────────────────────────────────────────────────────────
  const auto& taskbar_cfg = cfg["workspace-taskbar"];
  if (taskbar_cfg.isObject() && taskbar_cfg["enable"].asBool()) {
    std::vector<Json::Value> my_windows;
    for (const auto& win : all_windows) {
      if (win["workspace_id"].asUInt64() == id_) {
        my_windows.push_back(win);
      }
    }

    std::sort(my_windows.begin(), my_windows.end(), [](const Json::Value& a, const Json::Value& b) {
      const auto& la = a["layout"];
      const auto& lb = b["layout"];
      const bool ha = la.isObject() && la["pos_in_scrolling_layout"].isArray();
      const bool hb = lb.isObject() && lb["pos_in_scrolling_layout"].isArray();
      if (!ha && !hb) return false;
      if (!ha) return false;
      if (!hb) return true;
      const int col_a = la["pos_in_scrolling_layout"][0].asInt();
      const int col_b = lb["pos_in_scrolling_layout"][0].asInt();
      if (col_a != col_b) return col_a < col_b;
      return la["pos_in_scrolling_layout"][1].asInt() < lb["pos_in_scrolling_layout"][1].asInt();
    });

    rebuildTaskbar(my_windows);
    taskbar_box_.show();
    label_.hide();
  } else {
    taskbar_buttons_.clear();
    taskbar_box_.hide();
  }
}

// ── Taskbar rebuild ──────────────────────────────────────────────────────────

void Workspace::rebuildTaskbar(const std::vector<Json::Value>& my_windows) {
  std::erase_if(taskbar_buttons_, [&](const auto& entry) {
    return std::none_of(my_windows.begin(), my_windows.end(), [&](const Json::Value& win) {
      return win["id"].asUInt64() == entry.first;
    });
  });

  const auto& taskbar_cfg = manager_.config()["workspace-taskbar"];
  const int icon_size = taskbar_cfg["icon-size"].isInt() ? taskbar_cfg["icon-size"].asInt() : 16;

  int position = 0;
  for (const auto& win : my_windows) {
    const auto win_id = win["id"].asUInt64();
    const std::string app_id = win["app_id"].isString() ? win["app_id"].asString() : "";
    const std::string title = win["title"].isString() ? win["title"].asString() : app_id;
    const bool is_focused = win["is_focused"].asBool();

    const auto [it, is_new] = taskbar_buttons_.try_emplace(win_id);
    auto& entry = it->second;
    auto& btn = entry.button;
    if (is_new) {
      btn.set_relief(Gtk::RELIEF_NONE);
      btn.get_style_context()->add_class("niri-taskbar-btn");
      taskbar_box_.pack_start(btn, false, false, 0);
      btn.show();
    }
    taskbar_box_.reorder_child(btn, position++);

    if (is_focused) {
      btn.get_style_context()->add_class("focused");
    } else {
      btn.get_style_context()->remove_class("focused");
    }
    util::set_tooltip_markup(btn, Glib::Markup::escape_text(title));

    if (is_new || entry.app_id != app_id) {
      entry.app_id = app_id;
      auto pixbuf = loadIcon(app_id, icon_size);
      if (pixbuf) entry.image.set(pixbuf);
      Gtk::Widget& child = pixbuf ? static_cast<Gtk::Widget&>(entry.image) : entry.label;
      if (btn.get_child() != &child) {
        if (btn.get_child() != nullptr) btn.remove();
        btn.add(child);
        child.show();
      }
    }
    if (btn.get_child() == &entry.label) {
      // Three characters, not bytes, and none that break or widen the line
      std::string fallback;
      const char* p = (app_id.empty() ? title : app_id).c_str();
      for (int n = 0; n < 3 && *p != '\0'; p = g_utf8_next_char(p)) {
        const gunichar c = g_utf8_get_char_validated(p, -1);
        if (c == static_cast<gunichar>(-1) || c == static_cast<gunichar>(-2)) break;
        if (g_unichar_iscntrl(c) || c == 0x2028 || c == 0x2029) continue;
        fallback.append(p, g_utf8_next_char(p) - p);
        ++n;
      }
      if (fallback.empty()) fallback = "?";
      if (entry.label.get_text() != fallback) entry.label.set_text(fallback);
    }

    if (!is_new) continue;

    // Left click → focus window.
    btn.signal_clicked().connect([win_id] {
      try {
        Json::Value request(Json::objectValue);
        auto& action = (request["Action"] = Json::Value(Json::objectValue));
        auto& focusWindow = (action["FocusWindow"] = Json::Value(Json::objectValue));
        focusWindow["id"] = win_id;
        IPC::send(request);
      } catch (const std::exception& e) {
        spdlog::error("Niri: error focusing window {}: {}", win_id, e.what());
      }
    });

    // Middle click closes the window. GtkButton only pairs press and release for the primary
    // button, and a release on a button that did not see the press must not close its window.
    btn.signal_button_press_event().connect([&entry](GdkEventButton* event) -> bool {
      if (event->button == GDK_BUTTON_MIDDLE) entry.middle_pressed = true;
      return false;
    });
    btn.signal_button_release_event().connect([win_id, &entry](GdkEventButton* event) -> bool {
      if (event->button == GDK_BUTTON_MIDDLE) {
        if (!entry.middle_pressed) return true;
        entry.middle_pressed = false;
        try {
          Json::Value request(Json::objectValue);
          auto& action = (request["Action"] = Json::Value(Json::objectValue));
          auto& closeWindow = (action["CloseWindow"] = Json::Value(Json::objectValue));
          closeWindow["id"] = win_id;
          IPC::send(request);
        } catch (const std::exception& e) {
          spdlog::error("Niri: error closing window {}: {}", win_id, e.what());
        }
        return true;
      }
      return false;
    });
  }
}

// ── Icon loading ─────────────────────────────────────────────────────────────

Glib::RefPtr<Gdk::Pixbuf> Workspace::loadIcon(const std::string& app_id, int size) {
  if (app_id.empty()) return {};
  auto app_info = Gio::DesktopAppInfo::create(app_id + ".desktop");

  if (app_info) {
    auto icon = app_info->get_icon();
    if (icon) {
      auto theme = Gtk::IconTheme::get_default();
      auto icon_info = theme->lookup_icon(icon, size, Gtk::ICON_LOOKUP_FORCE_SIZE);

      if (icon_info) {
        try {
          return icon_info.load_icon();
        } catch (...) {
        }
      }
    }
  }

  auto theme = Gtk::IconTheme::get_default();

  auto tryLoad = [&](const std::string& name) -> Glib::RefPtr<Gdk::Pixbuf> {
    if (!theme->has_icon(name)) return {};
    try {
      return theme->load_icon(name, size, Gtk::ICON_LOOKUP_FORCE_SIZE);
    } catch (...) {
      return {};
    }
  };

  if (auto pb = tryLoad(app_id)) return pb;

  std::string lower = app_id;
  std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
  if (auto pb = tryLoad(lower)) return pb;

  auto dot = app_id.rfind('.');
  if (dot != std::string::npos) {
    std::string last = app_id.substr(dot + 1);
    std::transform(last.begin(), last.end(), last.begin(), ::tolower);
    if (auto pb = tryLoad(last)) return pb;
  }

  return {};
}

}  // namespace waybar::modules::niri