#include "modules/sway/tabs.hpp"

#include <fmt/format.h>
#include <spdlog/spdlog.h>

#include <unordered_set>

#include "bar.hpp"
#include "util/tooltip.hpp"

namespace waybar::modules::sway {

Tabs::Tabs(const std::string& id, const Bar& bar, const Json::Value& config)
    : AModule(config, "tabs", id, false, false),
      bar_(bar),
      icon_size_(config["icon-size"].isInt() && config["icon-size"].asInt() > 0
                     ? config["icon-size"].asInt()
                     : 18),
      box_(bar.orientation, 0) {
  scroll_.set_name(name_);
  if (!id.empty()) {
    scroll_.get_style_context()->add_class(id);
  }
  scroll_.get_style_context()->add_class(MODULE_CLASS);
  bool horizontal = bar.orientation == Gtk::ORIENTATION_HORIZONTAL;
  scroll_.set_policy(horizontal ? Gtk::POLICY_EXTERNAL : Gtk::POLICY_NEVER,
                     horizontal ? Gtk::POLICY_NEVER : Gtk::POLICY_EXTERNAL);
  scroll_.set_propagate_natural_width(true);
  scroll_.set_propagate_natural_height(true);
  scroll_.set_shadow_type(Gtk::SHADOW_NONE);
  scroll_.add(box_);
  box_.signal_size_allocate().connect([this](Gtk::Allocation& /*alloc*/) { scrollToFocus(); });
  event_box_.add(scroll_);

  if (config_["icon-theme"].isArray()) {
    for (const auto& theme : config_["icon-theme"]) {
      if (theme.isString()) {
        icon_loader_.add_custom_icon_theme(theme.asString());
      }
    }
  } else if (config_["icon-theme"].isString()) {
    icon_loader_.add_custom_icon_theme(config_["icon-theme"].asString());
  }

  // Layout changes can be silent. Follow bindings and let scripts request a refresh via tick.
  ipc_.subscribe(R"(["window","workspace","binding","tick"])");
  ipc_.signal_cmd.connect(sigc::mem_fun(*this, &Tabs::onCmd));
  ipc_.signal_cmd.set_max_queued_events(1);
  ipc_.sendCmd(IPC_GET_TREE);
  ipc_.setWorker([this] {
    try {
      ipc_.handleEvents(IPC_GET_TREE);
    } catch (const std::exception& e) {
      spdlog::error("Tabs: {}", e.what());
    }
  });
}

void Tabs::onCmd(const struct Ipc::ipc_response& res) {
  if (res.type != IPC_GET_TREE) {
    return;
  }
  try {
    // SafeSignal delivers replies on the GTK thread.
    items_ = tab_items(parser_.parse(res.payload), bar_.output->name);
    dp.emit();
  } catch (const std::exception& e) {
    spdlog::error("Tabs: {}", e.what());
  }
}

void Tabs::sendCommand(int64_t id, const char* command) {
  try {
    ipc_.sendCmd(IPC_COMMAND, fmt::format("[con_id={}] {}", id, command));
  } catch (const std::exception& e) {
    spdlog::error("Tabs: {}", e.what());
  }
}

void Tabs::loadIcon(Entry& entry) {
  const auto& mapping = config_["app_ids-mapping"];
  auto app_id = entry.app_id;
  if (mapping.isObject() && mapping[app_id].isString()) {
    app_id = mapping[app_id].asString();
  }
  auto info = IconLoader::get_app_info_from_app_id_list(app_id);
  if (!info || !icon_loader_.image_load_icon(entry.icon, info, icon_size_)) {
    entry.icon.set_from_icon_name("application-x-executable", Gtk::ICON_SIZE_BUTTON);
    entry.icon.set_pixel_size(icon_size_);
  }
}

void Tabs::setupEntry(Entry& entry, int64_t id) {
  entry.button.set_relief(Gtk::RELIEF_NONE);
  entry.content.set_spacing(6);
  entry.content.pack_start(entry.icon, false, false);
  entry.label.set_ellipsize(Pango::ELLIPSIZE_END);
  entry.label.set_xalign(0);
  entry.label.set_single_line_mode(true);
  entry.content.pack_start(entry.label, true, true);
  entry.button.add(entry.content);

  // A split keeps its button when focus moves between its children.
  entry.button.signal_clicked().connect([this, &entry] { sendCommand(entry.focus_id, "focus"); });
  entry.button.signal_button_press_event().connect(
      [this, &entry, id](GdkEventButton* ev) {
        // Closing a split would close every window in the tab.
        if (ev->type != GDK_BUTTON_PRESS || ev->button != 2 || entry.focus_id != id) {
          return false;
        }
        sendCommand(id, "kill");
        return true;
      },
      false);

  entry.icon.signal_realize().connect([this, &entry] { loadIcon(entry); });
  box_.pack_start(entry.button, expandEnabled(), expandEnabled());
  entry.button.show_all();
}

void Tabs::scrollToFocus() {
  auto it = entries_.find(focus_id_);
  if (it == entries_.end()) {
    return;
  }
  auto alloc = it->second.button.get_allocation();
  bool horizontal = bar_.orientation == Gtk::ORIENTATION_HORIZONTAL;
  auto adj = horizontal ? scroll_.get_hadjustment() : scroll_.get_vadjustment();
  auto start = horizontal ? alloc.get_x() : alloc.get_y();
  auto size = horizontal ? alloc.get_width() : alloc.get_height();
  adj->clamp_page(start, start + size);
}

auto Tabs::update() -> void {
  std::unordered_set<int64_t> ids;
  for (const auto& item : items_) {
    ids.insert(item.id);
  }
  std::erase_if(entries_, [&](auto& pair) {
    if (ids.contains(pair.first)) {
      return false;
    }
    box_.remove(pair.second.button);
    return true;
  });

  int position = 0;
  int64_t focus_id = -1;
  bool reorder = false;
  for (const auto& item : items_) {
    if (item.active || item.current) {
      focus_id = item.id;
    }
    auto [it, inserted] = entries_.try_emplace(item.id);
    auto& entry = it->second;
    entry.focus_id = item.focus_id;
    if (inserted) {
      entry.app_id = item.app_id;
      setupEntry(entry, item.id);
    } else if (entry.app_id != item.app_id) {
      entry.app_id = item.app_id;
      if (entry.icon.get_realized()) {
        loadIcon(entry);
      }
    }
    if (entry.label.get_text() != item.title) {
      entry.label.set_text(item.title);
      if (tooltipEnabled()) {
        util::set_tooltip_markup(entry.button, Glib::Markup::escape_text(item.title));
      }
    }
    auto style = entry.button.get_style_context();
    auto set_class = [&](const char* name, bool enabled) {
      if (enabled) {
        style->add_class(name);
      } else {
        style->remove_class(name);
      }
    };
    set_class("active", item.active);
    set_class("current", item.current);
    set_class("urgent", item.urgent);

    // Moving a button can also shift the buttons that follow it.
    reorder = reorder || entry.position != position;
    if (reorder) {
      box_.reorder_child(entry.button, position);
    }
    entry.position = position++;
  }

  if (focus_id != focus_id_) {
    focus_id_ = focus_id;
    scrollToFocus();
  }

  // Hide the whole module when there is nothing to show, so its margins go too.
  event_box_.set_visible(!items_.empty());
  AModule::update();
}

}  // namespace waybar::modules::sway
