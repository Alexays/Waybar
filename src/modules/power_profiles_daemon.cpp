#include "modules/power_profiles_daemon.hpp"

#include <fmt/args.h>
#include <glibmm.h>
#include <glibmm/variant.h>
#include <spdlog/spdlog.h>

#include <stdexcept>

namespace waybar::modules {

PowerProfilesDaemon::PowerProfilesDaemon(const std::string& id, const Json::Value& config)
    : ALabel(config, "power-profiles-daemon", id, "{icon}", 0, false, true),
      connected_(false),
      activeProfile_(availableProfiles_.end()) {
  if (config_["tooltip-format"].isString()) {
    tooltipFormat_ = config_["tooltip-format"].asString();
  } else {
    tooltipFormat_ =
        "Power profile: {profile}\nCPU driver: {cpu_driver}\nPlatform driver: {platform_driver}";
  }
  // Fasten your seatbelt, we're up for quite a ride. The rest of the
  // init is performed asynchronously. There's 2 callbacks involved.
  // Here's the overall idea:
  // 1. Async connect to the system bus.
  // 2. In the system bus connect callback, try to call
  //    org.freedesktop.DBus.Properties.GetAll to see if
  //    power-profiles-daemon is able to respond.
  // 3. In the GetAll callback, read the initial state from the reply,
  //    connect the activeProfile monitoring callback, consider the
  //    init to be successful. Meaning start drawing the module.
  //
  // There's sadly no other way around that, we have to try to call a
  // method on the proxy to see whether or not something's responding
  // on the other side.

  // NOTE: the DBus addresses are under migration. They should be
  // changed to org.freedesktop.UPower.PowerProfiles at some point.
  //
  // See
  // https://gitlab.freedesktop.org/upower/power-profiles-daemon/-/releases/0.20
  //
  // The old name is still announced for now. Let's rather use the old
  // addresses for compatibility sake.
  //
  // Revisit this in 2026, systems should be updated by then.

  Gio::DBus::Proxy::create_for_bus(Gio::DBus::BusType::BUS_TYPE_SYSTEM, "net.hadess.PowerProfiles",
                                   "/net/hadess/PowerProfiles", "net.hadess.PowerProfiles",
                                   sigc::mem_fun(*this, &PowerProfilesDaemon::busConnectedCb));
}

void PowerProfilesDaemon::busConnectedCb(Glib::RefPtr<Gio::AsyncResult>& r) {
  try {
    powerProfilesProxy_ = Gio::DBus::Proxy::create_for_bus_finish(r);
    using GetAllProfilesVar = Glib::Variant<std::tuple<Glib::ustring>>;
    auto callArgs = GetAllProfilesVar::create(std::make_tuple("net.hadess.PowerProfiles"));
    powerProfilesProxy_->call("org.freedesktop.DBus.Properties.GetAll",
                              sigc::mem_fun(*this, &PowerProfilesDaemon::getAllPropsCb), callArgs);
    // Connect active profile callback
  } catch (const std::exception& e) {
    spdlog::error("Failed to create the power profiles daemon DBus proxy: {}", e.what());
  } catch (const Glib::Error& e) {
    spdlog::error("Failed to create the power profiles daemon DBus proxy: {}",
                  std::string(e.what()));
  }
}

// Callback for the GetAll call.
//
// We're using this call to make sure power-profiles-daemon is
// available on the host and to retrieve the initial state.
void PowerProfilesDaemon::getAllPropsCb(Glib::RefPtr<Gio::AsyncResult>& r) {
  try {
    populateInitState(powerProfilesProxy_->call_finish(r));
    // Power-profiles-daemon responded something, we can assume it's
    // available, we can safely attach the activeProfile monitoring
    // now.
    connected_ = true;
    powerProfilesProxy_->signal_properties_changed().connect(
        sigc::mem_fun(*this, &PowerProfilesDaemon::profileChangedCb));
  } catch (const std::exception& err) {
    spdlog::error("Failed to query power-profiles-daemon via dbus: {}", err.what());
  } catch (const Glib::Error& err) {
    spdlog::error("Failed to query power-profiles-daemon via dbus: {}", std::string(err.what()));
  }
}

void PowerProfilesDaemon::populateInitState(const Glib::VariantContainerBase& getAllReply) {
  // The proxy's property cache is filled by a GetAll of its own that may have
  // failed even though ours succeeded, so read our (a{sv}) reply instead.
  if (!getAllReply.is_of_type(Glib::VariantType("(a{sv})"))) {
    throw std::runtime_error("Unexpected GetAll reply type: " + getAllReply.get_type_string());
  }
  Glib::Variant<std::map<Glib::ustring, Glib::VariantBase>> propsVariant;
  getAllReply.get_child(propsVariant);
  auto props = propsVariant.get();
  auto activeProfileProp = props.find("ActiveProfile");
  auto profilesProp = props.find("Profiles");
  if (activeProfileProp == props.end() || profilesProp == props.end()) {
    throw std::runtime_error("ActiveProfile or Profiles property missing from the GetAll reply");
  }

  // Retrieve current active profile
  auto profileStr =
      Glib::VariantBase::cast_dynamic<Glib::Variant<std::string>>(activeProfileProp->second);

  // Retrieve profiles list, it's aa{sv}.
  using ProfilesType = std::vector<std::map<Glib::ustring, Glib::Variant<std::string>>>;
  auto profilesVariant =
      Glib::VariantBase::cast_dynamic<Glib::Variant<ProfilesType>>(profilesProp->second);
  for (auto& variantDict : profilesVariant.get()) {
    Glib::ustring name;
    // Legacy single `Driver` property, still exposed by older
    // power-profiles-daemon versions.
    Glib::ustring driver;
    Glib::ustring cpuDriver;
    Glib::ustring platformDriver;
    if (auto p = variantDict.find("Profile"); p != variantDict.end()) {
      name = p->second.get();
    }
    if (auto d = variantDict.find("Driver"); d != variantDict.end()) {
      driver = d->second.get();
    }
    if (auto cd = variantDict.find("CpuDriver"); cd != variantDict.end()) {
      cpuDriver = cd->second.get();
    }
    if (auto pd = variantDict.find("PlatformDriver"); pd != variantDict.end()) {
      platformDriver = pd->second.get();
    }

    // Recent power-profiles-daemon versions split the single `Driver`
    // property into `CpuDriver` and `PlatformDriver`. When talking to an
    // older daemon that only exposes `Driver`, fall back to it so the new
    // {cpu_driver}/{platform_driver} placeholders still resolve.
    if (cpuDriver.empty()) {
      cpuDriver = driver;
    }
    if (platformDriver.empty()) {
      platformDriver = driver;
    }
    // Conversely, keep the legacy {driver} placeholder working against a
    // recent daemon that no longer exposes `Driver` by deriving it from
    // the CPU driver.
    if (driver.empty()) {
      driver = cpuDriver;
    }

    if (driver.empty()) {
      driver = "Unavailable";
      cpuDriver = "Unavailable";
      platformDriver = "Unavailable";
      spdlog::warn("Cannot find power profiles daemon driver.");
    }

    if (!name.empty()) {
      availableProfiles_.emplace_back(std::move(name), std::move(driver), std::move(cpuDriver),
                                      std::move(platformDriver));
    } else {
      spdlog::error(
          "Power profiles daemon: power-profiles-daemon sent us an empty power profile name. "
          "Something is wrong.");
    }
  }

  // Find the index of the current activated mode (to toggle)
  std::string str = profileStr.get();
  switchToProfile(str);
}

void PowerProfilesDaemon::profileChangedCb(
    const Gio::DBus::Proxy::MapChangedProperties& changedProperties,
    const std::vector<Glib::ustring>& invalidatedProperties) {
  // We're likely connected if this callback gets triggered.
  // But better be safe than sorry.
  if (connected_) {
    if (auto activeProfileVariant = changedProperties.find("ActiveProfile");
        activeProfileVariant != changedProperties.end()) {
      std::string activeProfile =
          Glib::VariantBase::cast_dynamic<Glib::Variant<std::string>>(activeProfileVariant->second)
              .get();
      switchToProfile(activeProfile);
    }
  }
}

// Look for the profile str in our internal profiles list. Using a
// vector to store the profiles ain't the smartest move
// complexity-wise, but it makes toggling between the mode easy. This
// vector is 3 elements max, we'll be fine :P
void PowerProfilesDaemon::switchToProfile(std::string const& str) {
  auto pred = [str](Profile const& p) { return p.name == str; };
  this->activeProfile_ = std::find_if(availableProfiles_.begin(), availableProfiles_.end(), pred);
  if (activeProfile_ == availableProfiles_.end()) {
    spdlog::error(
        "Power profile daemon: can't find the active profile {} in the available profiles list",
        str);
  }
  dp.emit();
}

auto PowerProfilesDaemon::update() -> void {
  if (connected_ && activeProfile_ != availableProfiles_.end()) {
    auto profile = (*activeProfile_);
    // Set label and tooltip
    updateLabelAndTooltip(format_, tooltipFormat_, fmt::arg("profile", profile.name),
                          // Legacy placeholder, kept for backward compatibility with existing
                          // configs.
                          fmt::arg("driver", profile.driver),
                          fmt::arg("cpu_driver", profile.cpuDriver),
                          fmt::arg("platform_driver", profile.platformDriver),
                          fmt::arg("icon", getIcon(0, profile.name)));

    // Set CSS class
    if (!currentStyle_.empty()) {
      label_.get_style_context()->remove_class(currentStyle_);
    }
    label_.get_style_context()->add_class(profile.name);
    currentStyle_ = profile.name;
    event_box_.set_visible(true);
  } else {
    event_box_.set_visible(false);
  }

  ALabel::update();
}

bool PowerProfilesDaemon::handleToggle(GdkEventButton* const& e) {
  // Let the user's configuration (on-click*, actions, menu...) handle the click first.
  if (ALabel::handleToggle(e)) return true;
  // Otherwise keep the default behavior: left click selects the next profile,
  // any other button selects the previous one.
  if (e->type == GdkEventType::GDK_BUTTON_PRESS) {
    if (e->button == 1) /* left click */ {
      selectNextProfile();
    } else {
      selectPreviousProfile();
    }
  }
  return true;
}

auto PowerProfilesDaemon::doAction(const std::string& name) -> void {
  if (const auto it = actionMap_.find(name); it != actionMap_.end()) {
    (this->*(it->second))();
  } else {
    spdlog::error("PowerProfilesDaemon. Unsupported action \"{0}\"", name);
  }
}

void PowerProfilesDaemon::selectNextProfile() {
  if (!connected_ || availableProfiles_.empty()) return;
  if (activeProfile_ == availableProfiles_.end()) {
    activeProfile_ = availableProfiles_.begin();
  }
  activeProfile_++;
  if (activeProfile_ == availableProfiles_.end()) {
    activeProfile_ = availableProfiles_.begin();
  }
  setActiveProfile();
}

void PowerProfilesDaemon::selectPreviousProfile() {
  if (!connected_ || availableProfiles_.empty()) return;
  if (activeProfile_ == availableProfiles_.end()) {
    activeProfile_ = availableProfiles_.begin();
  }
  if (activeProfile_ == availableProfiles_.begin()) {
    activeProfile_ = availableProfiles_.end();
  }
  activeProfile_--;
  setActiveProfile();
}

void PowerProfilesDaemon::setActiveProfile() {
  using VarStr = Glib::Variant<Glib::ustring>;
  using SetPowerProfileVar = Glib::Variant<std::tuple<Glib::ustring, Glib::ustring, VarStr>>;
  VarStr activeProfileVariant = VarStr::create(activeProfile_->name);
  auto callArgs = SetPowerProfileVar::create(
      std::make_tuple("net.hadess.PowerProfiles", "ActiveProfile", activeProfileVariant));
  powerProfilesProxy_->call("org.freedesktop.DBus.Properties.Set",
                            sigc::mem_fun(*this, &PowerProfilesDaemon::setPropCb), callArgs);
}

void PowerProfilesDaemon::setPropCb(Glib::RefPtr<Gio::AsyncResult>& r) {
  try {
    auto _ = powerProfilesProxy_->call_finish(r);
    dp.emit();
  } catch (const std::exception& e) {
    spdlog::error("Failed to set the active power profile: {}", e.what());
  } catch (const Glib::Error& e) {
    spdlog::error("Failed to set the active power profile: {}", std::string(e.what()));
  }
}

}  // namespace waybar::modules
