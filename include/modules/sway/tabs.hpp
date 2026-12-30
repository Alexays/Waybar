#pragma once

#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/image.h>
#include <gtkmm/label.h>
#include <gtkmm/scrolledwindow.h>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "AModule.hpp"
#include "modules/sway/ipc/client.hpp"
#include "modules/sway/tab_tree.hpp"
#include "util/icon_loader.hpp"
#include "util/json.hpp"

namespace waybar {
class Bar;
}  // namespace waybar

namespace waybar::modules::sway {

class Tabs : public AModule, public sigc::trackable {
 public:
  Tabs(const std::string& id, const Bar& bar, const Json::Value& config);
  ~Tabs() override = default;
  auto update() -> void override;

 private:
  struct Entry {
    Gtk::Button button;
    Gtk::Box content;
    Gtk::Image icon;
    Gtk::Label label;
    std::string app_id;
    int64_t focus_id = -1;
    int position = -1;
  };

  void onCmd(const struct Ipc::ipc_response& res);
  void setupEntry(Entry& entry, int64_t id);
  void sendCommand(int64_t id, const char* command);
  void loadIcon(Entry& entry);
  void scrollToFocus();

  const Bar& bar_;
  const int icon_size_;
  Gtk::ScrolledWindow scroll_;
  Gtk::Box box_;
  int64_t focus_id_ = -1;
  std::map<int64_t, Entry> entries_;
  IconLoader icon_loader_;
  std::vector<TabItem> items_;
  util::JsonParser parser_;
  Ipc ipc_;
};

}  // namespace waybar::modules::sway
