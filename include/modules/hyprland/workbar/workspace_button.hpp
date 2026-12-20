#pragma once

#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/image.h>
#include <gtkmm/label.h>

#include <memory>
#include <unordered_map>
#include <vector>

#include "modules/hyprland/workbar/model.hpp"
#include "modules/hyprland/workbar/window_icon.hpp"
#include "modules/hyprland/workbar/workspace_number.hpp"
#include "util/icon_loader.hpp"

namespace waybar::modules::hyprland::workbar {

class WorkspaceButton : public Gtk::Box {
 public:
  WorkspaceButton(const WorkspaceState& workspace, const IconLoader& icon_loader, int icon_size);
  int id() const;

  void setWorkspace(const WorkspaceState& workspace);

 private:
  const IconLoader& icon_loader_;
  int icon_size_;
  Gtk::Box box_;
  Gtk::Box icons_;

  WorkspaceNumber number_;

  std::unordered_map<std::string, std::unique_ptr<WindowIcon>> window_icons_;
};

}  // namespace waybar::modules::hyprland::workbar
