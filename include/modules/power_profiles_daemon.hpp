#pragma once

#include <fmt/format.h>
#include <sigc++/trackable.h>

#include "ALabel.hpp"
#include "giomm/dbusproxy.h"

namespace waybar::modules {

struct Profile {
  std::string name;
  // Legacy driver field, kept for backward compatibility with the
  // `{driver}` format placeholder and with older power-profiles-daemon
  // versions that only expose a single `Driver` DBus property.
  std::string driver;
  std::string cpuDriver;
  std::string platformDriver;

  Profile(std::string n, std::string d, std::string cd, std::string pd)
      : name(std::move(n)),
        driver(std::move(d)),
        cpuDriver(std::move(cd)),
        platformDriver(std::move(pd)) {}
};

class PowerProfilesDaemon : public ALabel, public sigc::trackable {
 public:
  PowerProfilesDaemon(const std::string&, const Json::Value&);
  auto update() -> void override;
  void profileChangedCb(const Gio::DBus::Proxy::MapChangedProperties&,
                        const std::vector<Glib::ustring>&);
  void busConnectedCb(Glib::RefPtr<Gio::AsyncResult>& r);
  void getAllPropsCb(Glib::RefPtr<Gio::AsyncResult>& r);
  void setPropCb(Glib::RefPtr<Gio::AsyncResult>& r);
  void populateInitState(const Glib::VariantContainerBase& getAllReply);
  bool handleToggle(GdkEventButton* const& e) override;
  auto doAction(const std::string& name) -> void override;

 private:
  // Module actions
  void selectNextProfile();
  void selectPreviousProfile();
  // Ask power-profiles-daemon to switch to activeProfile_
  void setActiveProfile();
  // Module Action Map
  static inline const std::map<std::string, void (waybar::modules::PowerProfilesDaemon::*)()>
      actionMap_{{"next", &waybar::modules::PowerProfilesDaemon::selectNextProfile},
                 {"previous", &waybar::modules::PowerProfilesDaemon::selectPreviousProfile}};
  // True if we're connected to the dbug interface. False if we're
  // not.
  bool connected_;
  // Look for a profile name in the list of available profiles and
  // switch activeProfile_ to it.
  void switchToProfile(std::string const&);
  // Used to toggle/display the profiles
  std::vector<Profile> availableProfiles_;
  // Points to the active profile in the profiles list
  std::vector<Profile>::iterator activeProfile_;
  // Current CSS class applied to the label
  std::string currentStyle_;
  // Format string
  std::string tooltipFormat_;
  // DBus Proxy used to track the current active profile
  Glib::RefPtr<Gio::DBus::Proxy> powerProfilesProxy_;
};

}  // namespace waybar::modules
