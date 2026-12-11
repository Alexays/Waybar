#pragma once

#include <fmt/args.h>
#include <fmt/format.h>
#include <glibmm/markup.h>
#include <gtkmm.h>
#include <gtkmm/eventbox.h>
#include <json/json.h>

#include <string>
#include <utility>

#include "IModule.hpp"
#include "util/coalescing_dispatcher.hpp"
#include "util/hover_latch.hpp"

namespace waybar {

class AModule : public IModule {
 public:
  static constexpr const char* MODULE_CLASS = "module";

  ~AModule() override;
  sigc::signal<void, AModule*> signal_updated;
  auto update() -> void override;
  virtual auto refresh(int shouldRefresh) -> void {};
  operator Gtk::Widget&() override;
  auto doAction(const std::string& name) -> void override;

  /// Emitting on this dispatcher triggers a update() call. It starts pending: Bar runs the first
  /// update from the main loop, so emits before it never write to the dispatcher pipe.
  util::CoalescingDispatcher dp{true};

  bool expandEnabled() const;

  /// Exported as WAYBAR_OUTPUT_NAME to the on-enter and on-leave commands
  void setOutputName(const std::string& name) { bar_output_name_ = name; }

  virtual void suspend() {};
  virtual void resume() {};
  bool shouldSuspend() const { return disable_on_sleep_; }

 protected:
  // Don't need to make an object directly
  // Derived classes are able to use it
  AModule(const Json::Value&, const std::string&, const std::string&, bool enable_click = false,
          bool enable_scroll = false);

  enum SCROLL_DIR { NONE, UP, DOWN, LEFT, RIGHT };

  SCROLL_DIR getScrollDir(GdkEventScroll* e);
  bool tooltipEnabled() const;

  // --- Generic format/tooltip resolution (config-only, usable by any module,
  // ALabel-derived or not). Prefers `<key>-<state>`, then `<key>`, then default.
  std::string resolveFormat(const std::string& defaultFormat, const std::string& state = "") const {
    if (!state.empty() && config_["format-" + state].isString()) {
      return config_["format-" + state].asString();
    }
    if (config_["format"].isString()) {
      return config_["format"].asString();
    }
    return defaultFormat;
  }

  const Json::Value& configuredTooltipFormat(const std::string& state) const {
    if (!state.empty()) {
      const auto& format = config_["tooltip-format-" + state];
      if (format.isString()) {
        return format;
      }
    }
    return config_["tooltip-format"];
  }

  std::string resolveTooltipFormat(const std::string& defaultFormat,
                                   const std::string& state = "") const {
    const auto& format = configuredTooltipFormat(state);
    return format.isString() ? format.asString() : defaultFormat;
  }

  // Generic tooltip for any widget: honors the `tooltip` toggle and
  // `tooltip-format`, formats with the given args and applies it. Lets modules
  // that are not ALabel-derived (e.g. gamemode) reuse the shared logic.
  template <typename... Args>
  void updateTooltip(Gtk::Widget& widget, const std::string& defaultFormat, Args&&... args) {
    if (!tooltipEnabled()) {
      return;
    }
    widget.set_tooltip_markup(fmt::format(fmt::runtime(resolveTooltipFormat(defaultFormat)),
                                          std::forward<Args>(args)...));
  }

  std::vector<int> pid_children_;
  const std::string name_;
  const Json::Value& config_;
  Gtk::EventBox event_box_;

  virtual void setCursor(std::string const& c);
  // Backward-compat overload for legacy numeric Gdk::CursorType configs (pre-0.16)
  virtual void setCursor(Gdk::CursorType const& c);

  virtual bool handleToggle(GdkEventButton* const& ev);
  virtual bool handleMouseEnter(GdkEventCrossing* const& ev);
  virtual bool handleMouseLeave(GdkEventCrossing* const& ev);
  // Called from AModule's handleMouseEnter and handleMouseLeave. A subclass
  // that overrides those without chaining up gets no on-enter or on-leave
  // unless it calls this itself, as Group does
  void handleCrossingEvent(GdkEventCrossing* const& ev, bool entering);
  void runCrossingEvent(bool entering);

  virtual bool handleScroll(GdkEventScroll*);
  virtual bool handleRelease(GdkEventButton* const& ev);

  bool disable_on_sleep_{false};
  GObject* menu_ = nullptr;

  // Maps a configured event name (e.g. "on-click-middle") to a built-in module
  // action name. Populated from the `actions` config section, and by modules
  // that interpret on-click* config values as internal actions (e.g.
  // wlr/taskbar). Entries here are dispatched through doAction() instead of
  // being run as shell commands.
  std::map<std::string, std::string> eventActionMap_;

 private:
  bool handleUserEvent(GdkEventButton* const& ev);
  const bool isTooltip;
  const bool isExpand;
  bool hasUserEvents_;
  gdouble distance_scrolled_y_;
  gdouble distance_scrolled_x_;
  sigc::connection cursor_timeout_conn_;
  // Resolved in the constructor: jsoncpp throws on a non-object value, and an
  // exception escaping a GTK signal handler aborts the bar
  const std::string on_enter_cmd_;
  const std::string on_leave_cmd_;
  // Custom already has an output_name_
  std::string bar_output_name_;
  util::HoverLatch hover_;
  static const inline std::map<std::pair<uint, GdkEventType>, std::string> eventMap_{
      {std::make_pair(1, GdkEventType::GDK_BUTTON_PRESS), "on-click"},
      {std::make_pair(1, GdkEventType::GDK_BUTTON_RELEASE), "on-click-release"},
      {std::make_pair(1, GdkEventType::GDK_2BUTTON_PRESS), "on-double-click"},
      {std::make_pair(1, GdkEventType::GDK_3BUTTON_PRESS), "on-triple-click"},
      {std::make_pair(2, GdkEventType::GDK_BUTTON_PRESS), "on-click-middle"},
      {std::make_pair(2, GdkEventType::GDK_BUTTON_RELEASE), "on-click-middle-release"},
      {std::make_pair(2, GdkEventType::GDK_2BUTTON_PRESS), "on-double-click-middle"},
      {std::make_pair(2, GdkEventType::GDK_3BUTTON_PRESS), "on-triple-click-middle"},
      {std::make_pair(3, GdkEventType::GDK_BUTTON_PRESS), "on-click-right"},
      {std::make_pair(3, GdkEventType::GDK_BUTTON_RELEASE), "on-click-right-release"},
      {std::make_pair(3, GdkEventType::GDK_2BUTTON_PRESS), "on-double-click-right"},
      {std::make_pair(3, GdkEventType::GDK_3BUTTON_PRESS), "on-triple-click-right"},
      {std::make_pair(8, GdkEventType::GDK_BUTTON_PRESS), "on-click-backward"},
      {std::make_pair(8, GdkEventType::GDK_BUTTON_RELEASE), "on-click-backward-release"},
      {std::make_pair(8, GdkEventType::GDK_2BUTTON_PRESS), "on-double-click-backward"},
      {std::make_pair(8, GdkEventType::GDK_3BUTTON_PRESS), "on-triple-click-backward"},
      {std::make_pair(9, GdkEventType::GDK_BUTTON_PRESS), "on-click-forward"},
      {std::make_pair(9, GdkEventType::GDK_BUTTON_RELEASE), "on-click-forward-release"},
      {std::make_pair(9, GdkEventType::GDK_2BUTTON_PRESS), "on-double-click-forward"},
      {std::make_pair(9, GdkEventType::GDK_3BUTTON_PRESS), "on-triple-click-forward"},
      {std::make_pair(10, GdkEventType::GDK_BUTTON_PRESS), "on-click-copy"}};
};

}  // namespace waybar
