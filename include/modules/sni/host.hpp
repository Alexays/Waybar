#pragma once

#include <dbus-status-notifier-watcher.h>
#include <giomm.h>
#include <glibmm/refptr.h>
#include <gtkmm/icontheme.h>
#include <json/json.h>

#include <tuple>

#include "bar.hpp"
#include "modules/sni/item.hpp"

namespace waybar::modules::SNI {

class Host {
 public:
  Host(std::size_t id, const Json::Value&, const Bar&, const std::vector<std::string>&,
       const std::function<void(std::unique_ptr<Item>&)>&,
       const std::function<void(std::unique_ptr<Item>&)>&, const std::function<void()>&,
       const std::function<void()>&);
  ~Host();

  void checkIgnoreList(const std::vector<std::string>& ignore_list,
                       const std::function<void(std::unique_ptr<Item>&)>& on_remove);

  void reorderItems();

  // The theme set with "icon-theme", or null
  const Glib::RefPtr<Gtk::IconTheme>& iconTheme() const { return icon_theme_; }

 private:
  void busAcquired(const Glib::RefPtr<Gio::DBus::Connection>&, const Glib::ustring&);
  void nameAppeared(const Glib::RefPtr<Gio::DBus::Connection>&, const Glib::ustring&,
                    const Glib::ustring&);
  void nameVanished(const Glib::RefPtr<Gio::DBus::Connection>&, const Glib::ustring&);
  static void proxyReady(GObject*, GAsyncResult*, gpointer);
  static void registerHost(GObject*, GAsyncResult*, gpointer);
  static void itemRegistered(SnWatcher*, const gchar*, gpointer);
  static void itemUnregistered(SnWatcher*, const gchar*, gpointer);
  void itemReady(Item&);
  void itemInvalidated(Item&);
  void removeItem(std::vector<std::unique_ptr<Item>>::iterator);
  void clearItems();

  static std::tuple<std::string, std::string> getBusNameAndObjectPath(const std::string&);
  void addRegisteredItem(const std::string& service);

  std::vector<std::unique_ptr<Item>> items_;
  const std::string bus_name_;
  const std::string object_path_;
  std::size_t bus_name_id_;
  // Only set by busAcquired(), which never runs without a session bus.
  std::size_t watcher_id_ = 0;
  GCancellable* cancellable_ = nullptr;
  SnWatcher* watcher_ = nullptr;
  // Unique name of the current owner of org.kde.StatusNotifierWatcher; the proxy is bound to it.
  Glib::ustring watcher_owner_;
  sigc::connection retry_connection_;
  unsigned retry_count_ = 0;
  const Json::Value& config_;
  const Bar& bar_;
  const std::vector<std::string> ignore_list_;
  const std::function<void(std::unique_ptr<Item>&)> on_add_;
  const std::function<void(std::unique_ptr<Item>&)> on_remove_;
  // Re-applies the configured ordering to the already-added tray widgets. This
  // must NOT re-run the add path (which would re-parent widgets and reconnect
  // signals); it only reorders existing children.
  const std::function<void()> on_reorder_;

  ItemOrderMap orders_;
  Glib::RefPtr<Gtk::IconTheme> icon_theme_;
  const std::function<void()> on_update_;
};

}  // namespace waybar::modules::SNI
