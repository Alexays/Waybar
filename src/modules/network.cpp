#include "modules/network.hpp"

#include <glibmm.h>
#include <glibmm/variant.h>
#include <linux/if.h>
#include <linux/if_link.h>
#include <netlink/netlink.h>
#include <spdlog/spdlog.h>
#include <sys/eventfd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "util/format.hpp"
#include "util/netlink.hpp"
#include "util/string.hpp"
#ifdef WANT_RFKILL
#include "util/rfkill.hpp"
#endif

namespace {
using namespace waybar::util;
constexpr const char* DEFAULT_FORMAT = "{ifname}";

constexpr const char* NM_DBUS_NAME = "org.freedesktop.NetworkManager";
constexpr const char* NM_DBUS_PATH = "/org/freedesktop/NetworkManager";
constexpr const char* NM_DBUS_IFACE_DEVICE = "org.freedesktop.NetworkManager.Device";

// Subset of NMDeviceState (nm-dbus-interface.h) that we care about. The
// activating states form the contiguous range [PREPARE, SECONDARIES]; anything
// outside it is either settled or inactive.
constexpr uint32_t NM_DEVICE_STATE_PREPARE = 40;
constexpr uint32_t NM_DEVICE_STATE_SECONDARIES = 90;

// NMConnectivityState.
constexpr uint32_t NM_CONNECTIVITY_PORTAL = 2;
constexpr uint32_t NM_CONNECTIVITY_LIMITED = 3;

bool nmStateIsActivating(uint32_t state) {
  return state >= NM_DEVICE_STATE_PREPARE && state <= NM_DEVICE_STATE_SECONDARIES;
}

// PORTAL ("traffic is being intercepted") and LIMITED ("connected to a network,
// but it has no access to the Internet") are the two that mean the link is up
// but the internet is not reachable through it.
//
// NONE is deliberately excluded. It means "the host is not connected to any
// network", which disconnected and linked already cover -- and NM publishes it
// as the starting value of an activation, clearing it to FULL a couple of
// milliseconds *after* the device reaches ACTIVATED. Treating it as limited put
// a one-frame "no-internet" flash at the end of every reconnect.
bool nmConnectivityIsLimited(uint32_t connectivity) {
  return connectivity == NM_CONNECTIVITY_PORTAL || connectivity == NM_CONNECTIVITY_LIMITED;
}
}  // namespace

constexpr const char* NETDEV_FILE =
    "/proc/net/dev";  // std::ifstream does not take std::string_view as param
std::optional<std::pair<unsigned long long, unsigned long long>>
waybar::modules::Network::readBandwidthUsage() {
  std::ifstream netdev(NETDEV_FILE);
  if (!netdev) {
    spdlog::warn("Failed to open netdev file {}", NETDEV_FILE);
    return {};
  }

  std::string line;
  // skip the headers (first two lines)
  std::getline(netdev, line);
  std::getline(netdev, line);

  unsigned long long receivedBytes = 0ull;
  unsigned long long transmittedBytes = 0ull;
  while (std::getline(netdev, line)) {
    std::istringstream iss(line);

    std::string ifacename;
    iss >> ifacename;  // ifacename contains "eth0:"
    if (ifacename.empty()) continue;
    ifacename.pop_back();  // remove trailing ':'
    if (ifacename != ifname_) {
      continue;
    }

    // The rest of the line consists of whitespace separated counts divided
    // into two groups (receive and transmit). Each group has the following
    // columns: bytes, packets, errs, drop, fifo, frame, compressed, multicast
    //
    // We only care about the bytes count, so we'll just ignore the 7 other
    // columns.
    unsigned long long r = 0ull;
    unsigned long long t = 0ull;
    // Read received bytes
    iss >> r;
    // Skip all the other columns in the received group
    for (int colsToSkip = 7; colsToSkip > 0; colsToSkip--) {
      // skip whitespace between columns
      while (iss.peek() == ' ') {
        iss.ignore();
      }
      // skip the irrelevant column
      while (iss.peek() != ' ') {
        iss.ignore();
      }
    }
    // Read transmit bytes
    iss >> t;

    receivedBytes += r;
    transmittedBytes += t;
  }

  return {{receivedBytes, transmittedBytes}};
}

uint32_t waybar::modules::Network::readLinkSpeed() const {
  auto path = fmt::format("/sys/class/net/{}/speed", ifname_);
  std::ifstream sysfs_speed(path);

  if (!sysfs_speed) return 0;

  // Read into a signed type: /sys/class/net/<if>/speed reports -1 when there is
  // no carrier. Extracting -1 into an unsigned type would wrap to a huge value
  // (and would not set failbit), so use a signed type and validate the result.
  int64_t speed = 0;
  sysfs_speed >> speed;

  if (sysfs_speed.fail() || speed < 0)  // read fails on incompatible devices
    return 0;

  return static_cast<uint32_t>(speed);
}

waybar::modules::Network::Network(const std::string& id, const Json::Value& config)
    : ALabel(config, "network", id, DEFAULT_FORMAT, 60) {
  // Start with some "text" in the module's label_. update() will then
  // update it. Since the text should be different, update() will be able
  // to show or hide the event_box_. This is to work around the case where
  // the module start with no text, but the event_box_ is shown.
  label_.set_markup("<s></s>");

  if (config_["family"] == "ipv6") {
    addr_pref_ = IPV6;
  } else if (config["family"] == "ipv4_6") {
    addr_pref_ = IPV4_6;
  }

  auto bandwidth = readBandwidthUsage();
  if (bandwidth.has_value()) {
    bandwidth_down_total_ = bandwidth->first;
    bandwidth_up_total_ = bandwidth->second;
  } else {
    bandwidth_down_total_ = 0;
    bandwidth_up_total_ = 0;
  }
  bandwidth_last_sample_time_ = std::chrono::steady_clock::now();

  if (!config_["interface"].isString()) {
    // "interface" isn't configured, then try to guess the external
    // interface currently used for internet.
    want_route_dump_ = true;
  } else {
    // Look for an interface that match "interface"
    // and then find the address associated with it.
    want_link_dump_ = true;
    want_addr_dump_ = true;
  }

  want_nm_connecting_ = wantsNMState("connecting");
  want_nm_limited_ = wantsNMState("no-internet");
  if (config_["connecting-min-duration"].isUInt()) {
    nm_connecting_min_ = std::chrono::milliseconds(config_["connecting-min-duration"].asUInt());
  }

  createEventSocket();
  createInfoSocket();

  // Ask for a dump of interfaces and then addresses to populate our
  // information. First the interface dump, and once done, the callback
  // will be called again which will ask for addresses dump.
  askForStateDump();
  worker();

  // Only reach for DBus when one of the NM-only states is actually configured.
  if (want_nm_connecting_ || want_nm_limited_) {
    nmInit();
  }
}

waybar::modules::Network::~Network() {
  nm_connecting_hold_conn_.disconnect();
  thread_.stop();
  thread_timer_.stop();
  thread_.join();
  thread_timer_.join();

  if (ev_fd_ > -1) {
    close(ev_fd_);
  }
  if (efd_ > -1) {
    close(efd_);
  }
  if (ev_sock_ != nullptr) {
    nl_socket_drop_memberships(ev_sock_, RTNLGRP_LINK, RTNLGRP_IPV4_IFADDR, RTNLGRP_IPV6_IFADDR, 0);
    nl_close(ev_sock_);
    nl_socket_free(ev_sock_);
  }
  if (sock_ != nullptr) {
    nl_close(sock_);
    nl_socket_free(sock_);
  }
  if (station_sock_ != nullptr) {
    nl_close(station_sock_);
    nl_socket_free(station_sock_);
  }
}

// A state coming out of getNetworkState() picks "format-<state>", and falls
// back to plain "format" when that key is absent. Returning a brand new state
// name for a config written before these states existed would therefore
// silently replace that user's icon with their "format" string. So the NM
// states are only ever returned when the matching format is configured, which
// doubles as the opt-in for talking to DBus at all.
bool waybar::modules::Network::wantsNMState(const char* state) const {
  if (config_["networkmanager"].isBool() && !config_["networkmanager"].asBool()) {
    return false;
  }
  return config_[std::string("format-") + state].isString();
}

void waybar::modules::Network::nmInit() {
  Gio::DBus::Proxy::create_for_bus(Gio::DBus::BusType::BUS_TYPE_SYSTEM, NM_DBUS_NAME, NM_DBUS_PATH,
                                   NM_DBUS_NAME, sigc::mem_fun(*this, &Network::nmBusConnectedCb));
}

void waybar::modules::Network::nmBusConnectedCb(Glib::RefPtr<Gio::AsyncResult>& r) {
  try {
    nm_proxy_ = Gio::DBus::Proxy::create_for_bus_finish(r);
  } catch (const Glib::Error& e) {
    spdlog::debug("network: NetworkManager unavailable, staying netlink-only: {}",
                  std::string(e.what()));
    return;
  } catch (const std::exception& e) {
    spdlog::debug("network: NetworkManager unavailable, staying netlink-only: {}", e.what());
    return;
  }
  nm_proxy_->signal_properties_changed().connect(
      sigc::mem_fun(*this, &Network::nmManagerPropsChangedCb));
  nmReadManagerProps();
  std::scoped_lock lock(mutex_);
  nmBindDevice(ifname_);
}

void waybar::modules::Network::nmManagerPropsChangedCb(
    const Gio::DBus::Proxy::MapChangedProperties& /*changed*/,
    const std::vector<Glib::ustring>& /*invalidated*/) {
  nmReadManagerProps();
}

// Whether NM is actually probing for reachability. With the check disabled --
// the default on many distributions, and whenever ConnectivityCheckUri is unset
// -- NM derives its connectivity value from nothing more than the presence of a
// default route, and reports FULL unconditionally. It then carries no
// information that "linked" and "wifi" do not already express, so the
// no-internet state must not be driven from it.
void waybar::modules::Network::nmReadManagerProps() {
  if (!nm_proxy_) {
    return;
  }
  bool enabled = false;
  Glib::VariantBase v;
  nm_proxy_->get_cached_property(v, "ConnectivityCheckEnabled");
  if (v && v.is_of_type(Glib::VARIANT_TYPE_BOOL)) {
    enabled = Glib::VariantBase::cast_dynamic<Glib::Variant<bool>>(v).get();
  }
  bool changed;
  {
    std::scoped_lock lock(mutex_);
    changed = enabled != nm_connectivity_check_;
    nm_connectivity_check_ = enabled;
  }
  if (changed) {
    dp.emit();
  }
}

// Resolve the NM device object for whichever interface netlink has settled on.
// With no "interface" configured that choice follows the default route, so it
// can change at runtime and we rebind when it does. nm_bound_ifname_ and the
// two proxies are only ever touched from the main loop (this runs either from a
// DBus callback or from update()), so they need no locking of their own.
void waybar::modules::Network::nmBindDevice(const std::string& ifname) {
  // An empty ifname means netlink has no interface selected just now -- the
  // link went down, or its default route was withdrawn. That is not a reason to
  // forget the device. NM keeps the same object for an interface across a radio
  // toggle, and that gap is exactly when NM is the only one who knows a
  // connection is being brought up. Unbinding here dropped the state for as
  // long as it took to resolve the device again, and the module filled the gap
  // from netlink alone -- which, with the address and essid already restored by
  // then, rendered a connected wifi icon for ~80ms mid-reconnect.
  if (!nm_proxy_ || ifname.empty()) {
    return;
  }
  nm_bound_ifname_ = ifname;
  // Drop the previous proxy before resolving the new one, so a late signal from
  // the interface we just left cannot write its state over the new one's.
  nm_device_proxy_.reset();
  nm_device_state_ = 0;
  nm_connectivity_ = 0;
  using IfaceVar = Glib::Variant<std::tuple<Glib::ustring>>;
  nm_proxy_->call("GetDeviceByIpIface", sigc::mem_fun(*this, &Network::nmDeviceResolvedCb),
                  IfaceVar::create(std::make_tuple(Glib::ustring(ifname))));
}

void waybar::modules::Network::nmDeviceResolvedCb(Glib::RefPtr<Gio::AsyncResult>& r) {
  Glib::Variant<Glib::DBusObjectPathString> path;
  try {
    auto reply = nm_proxy_->call_finish(r);
    reply.get_child(path, 0);
  } catch (const Glib::Error& e) {
    // Perfectly normal: the interface may be unmanaged by NM, or managed by
    // iwd/systemd-networkd instead. Netlink keeps driving the other states.
    spdlog::debug("network: no NetworkManager device for {}: {}", nm_bound_ifname_,
                  std::string(e.what()));
    return;
  } catch (const std::exception& e) {
    spdlog::debug("network: no NetworkManager device for {}: {}", nm_bound_ifname_, e.what());
    return;
  }
  Gio::DBus::Proxy::create_for_bus(Gio::DBus::BusType::BUS_TYPE_SYSTEM, NM_DBUS_NAME,
                                   Glib::ustring(path.get()), NM_DBUS_IFACE_DEVICE,
                                   sigc::mem_fun(*this, &Network::nmDeviceProxyCb));
}

void waybar::modules::Network::nmDeviceProxyCb(Glib::RefPtr<Gio::AsyncResult>& r) {
  try {
    nm_device_proxy_ = Gio::DBus::Proxy::create_for_bus_finish(r);
  } catch (const Glib::Error& e) {
    spdlog::debug("network: can't proxy the NetworkManager device: {}", std::string(e.what()));
    return;
  } catch (const std::exception& e) {
    spdlog::debug("network: can't proxy the NetworkManager device: {}", e.what());
    return;
  }
  nm_device_proxy_->signal_properties_changed().connect(
      sigc::mem_fun(*this, &Network::nmDevicePropsChangedCb));
  nmReadDeviceProps();
}

void waybar::modules::Network::nmDevicePropsChangedCb(
    const Gio::DBus::Proxy::MapChangedProperties& /*changed*/,
    const std::vector<Glib::ustring>& /*invalidated*/) {
  // Both properties we read are emits-change, so any notification just means
  // "re-read the cache"; which key moved does not matter.
  nmReadDeviceProps();
}

// Both properties are declared emits-change, so the proxy's cache is current
// and this needs no round trip.
void waybar::modules::Network::nmReadDeviceProps() {
  if (!nm_device_proxy_) {
    return;
  }
  auto read = [this](const char* name, uint32_t fallback) -> uint32_t {
    Glib::VariantBase v;
    nm_device_proxy_->get_cached_property(v, name);
    if (!v || !v.is_of_type(Glib::VARIANT_TYPE_UINT32)) {
      return fallback;
    }
    return Glib::VariantBase::cast_dynamic<Glib::Variant<uint32_t>>(v).get();
  };

  auto state = read("State", 0);
  // Ip4Connectivity and Ip6Connectivity are per-device, unlike the manager's
  // global Connectivity property. Take the better of the two: a host with
  // working IPv6 and a broken IPv4 path still has internet.
  auto connectivity = std::max(read("Ip4Connectivity", 0), read("Ip6Connectivity", 0));

  bool changed;
  {
    std::scoped_lock lock(mutex_);
    changed = state != nm_device_state_ || connectivity != nm_connectivity_;
    // Stamp the start of an activation, so the minimum dwell is measured from
    // when the state became visible rather than from when NM finished.
    if (nmStateIsActivating(state) && !nmStateIsActivating(nm_device_state_)) {
      nm_connecting_since_ = std::chrono::steady_clock::now();
    }
    nm_device_state_ = state;
    nm_connectivity_ = connectivity;
  }
  // A device emits PropertiesChanged for far more than the two properties read
  // here -- StateReason, Ip4Config, Ports, statistics -- so redrawing on every
  // notification would relabel the module for changes that cannot affect it.
  if (changed) {
    dp.emit();
  }
}

void waybar::modules::Network::createEventSocket() {
  ev_sock_ = nl_socket_alloc();
  nl_socket_disable_seq_check(ev_sock_);
  nl_socket_modify_cb(ev_sock_, NL_CB_VALID, NL_CB_CUSTOM, handleEvents, this);
  nl_socket_modify_cb(ev_sock_, NL_CB_FINISH, NL_CB_CUSTOM, handleEventsDone, this);
  nl_socket_modify_cb(ev_sock_, NL_CB_DUMP_INTR, NL_CB_CUSTOM, handleDumpInterrupted, this);
  auto groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR;
  nl_join_groups(ev_sock_, groups);  // Deprecated
  if (nl_connect(ev_sock_, NETLINK_ROUTE) != 0) {
    throw std::runtime_error("Can't connect network socket");
  }
  if (nl_socket_set_nonblocking(ev_sock_) != 0) {
    throw std::runtime_error("Can't set non-blocking on network socket");
  }
  // Enlarge the socket receive buffer so that a burst of link/address/route
  // change notifications (e.g. a router reboot or a PPPoE redial) is less likely
  // to overflow it and make the kernel drop messages (ENOBUFS). Overruns are
  // still handled in worker() by resynchronising the state, but a larger buffer
  // avoids most of them. The kernel caps the request at net.core.rmem_max.
  nl_socket_set_buffer_size(ev_sock_, 1024 * 1024, 0);
  nl_socket_add_memberships(ev_sock_, RTNLGRP_LINK, RTNLGRP_IPV4_IFADDR, RTNLGRP_IPV6_IFADDR, 0);
  if (!config_["interface"].isString()) {
    nl_socket_add_memberships(ev_sock_, RTNLGRP_IPV4_ROUTE, RTNLGRP_IPV6_ROUTE, 0);
  }

  efd_ = epoll_create1(EPOLL_CLOEXEC);
  if (efd_ < 0) {
    throw std::runtime_error("Can't create epoll");
  }
  {
    ev_fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    struct epoll_event event{};
    event.events = EPOLLIN | EPOLLET;
    event.data.fd = ev_fd_;
    if (epoll_ctl(efd_, EPOLL_CTL_ADD, ev_fd_, &event) == -1) {
      throw std::runtime_error("Can't add epoll event");
    }
  }
  {
    auto fd = nl_socket_get_fd(ev_sock_);
    struct epoll_event event{};
    event.events = EPOLLIN | EPOLLET | EPOLLRDHUP;
    event.data.fd = fd;
    if (epoll_ctl(efd_, EPOLL_CTL_ADD, fd, &event) == -1) {
      throw std::runtime_error("Can't add epoll event");
    }
  }
}

void waybar::modules::Network::createInfoSocket() {
  sock_ = nl_socket_alloc();
  if (genl_connect(sock_) != 0) {
    throw std::runtime_error("Can't connect to netlink socket");
  }
  if (nl_socket_modify_cb(sock_, NL_CB_VALID, NL_CB_CUSTOM, handleScan, this) < 0) {
    throw std::runtime_error("Can't set callback");
  }
  nl80211_id_ = genl_ctrl_resolve(sock_, "nl80211");
  if (nl80211_id_ < 0) {
    spdlog::warn("Can't resolve nl80211 interface");
  }

  // Create and configure the station_sock_ for NL80211_CMD_GET_STATION
  station_sock_ = nl_socket_alloc();
  if (genl_connect(station_sock_) != 0) {
    throw std::runtime_error("Can't connect to station netlink socket");
  }
  if (nl_socket_modify_cb(station_sock_, NL_CB_VALID, NL_CB_CUSTOM, handleStationGet, this) < 0) {
    throw std::runtime_error("Can't set station callback");
  }
  // nl80211_id_ is already resolved from the sock_ setup
}

void waybar::modules::Network::worker() {
  // update via here not working
  thread_timer_ = [this] {
    {
      std::scoped_lock lock(mutex_);
      if (ifid_ > 0) {
        getInfo();
      }
    }
    // Emit outside mutex_: Glib::Dispatcher::emit() blocks once the main-context
    // notifier pipe fills up, while the main thread blocks on mutex_ in update().
    if (thread_timer_.isRunning()) {
      dp.emit();
    }
    thread_timer_.sleep_for(interval_);
  };
#ifdef WANT_RFKILL
  rfkill_.on_update.connect([this](auto&) {
    /* If we are here, it's likely that the network thread already holds the mutex and will be
     * holding it for a next few seconds.
     * Let's delegate the update to the timer thread instead of blocking the main thread.
     */
    thread_timer_.wake_up();
  });
#else
  spdlog::warn("Waybar has been built without rfkill support.");
#endif
  thread_ = [this] {
    std::array<struct epoll_event, EPOLL_MAX> events{};

    int ec = epoll_wait(efd_, events.data(), EPOLL_MAX, -1);
    if (ec > 0) {
      for (auto i = 0; i < ec; i++) {
        if (events[i].data.fd == nl_socket_get_fd(ev_sock_)) {
          int rc = 0;
          // Read as many message as possible, until the socket blocks
          while (true) {
            errno = 0;
            rc = nl_recvmsgs_default(ev_sock_);
            if (rc == -NLE_AGAIN || errno == EAGAIN) {
              rc = 0;
              break;
            }
            if (rc == -NLE_MSG_OVERFLOW || errno == ENOBUFS) {
              // The kernel dropped multicast notifications because our receive
              // buffer overflowed. This happens during a burst of
              // link/address/route changes such as a router reboot or a PPPoE
              // redial. We have lost track of the current state -- in
              // particular the RTM_NEWADDR carrying the interface's new IP
              // address may have been dropped -- so request a fresh dump to
              // resynchronise. Without this the address (cleared by the
              // preceding RTM_DELADDR) would stay blank until Waybar is
              // restarted, because nothing else re-queries it (#5122).
              spdlog::warn("network: netlink receive buffer overrun, resyncing state");
              want_link_dump_ = true;
              want_addr_dump_ = true;
              if (!config_["interface"].isString()) {
                want_route_dump_ = true;
              }
              askForStateDump();
              // Keep draining; the next recv proceeds normally now that the
              // overrun has been reported.
              continue;
            }
            if (rc < 0) {
              break;
            }
          }
          if (rc < 0) {
            spdlog::error("nl_recvmsgs_default error: {}", nl_geterror(-rc));
            thread_.stop();
            break;
          }
        } else {
          thread_.stop();
          break;
        }
      }
      if (emit_pending_) {
        emit_pending_ = false;
        if (thread_.isRunning()) {
          dp.emit();
        }
      }
    }
  };
}

bool waybar::modules::Network::isWireless() const {
  // The rfkill switch we monitor (and thus the "disabled" state) only applies
  // to wireless radios. An interface is wireless if the kernel exposes an
  // 802.11 phy (cfg80211/mac80211) or a legacy "wireless" node for it in sysfs.
  if (ifname_.empty()) {
    return false;
  }
  const auto base = "/sys/class/net/" + ifname_;
  std::error_code ec;
  return std::filesystem::exists(base + "/phy80211", ec) ||
         std::filesystem::exists(base + "/wireless", ec);
}

std::string waybar::modules::Network::getNetworkState() const {
  bool connecting = false;
  if (want_nm_connecting_) {
    if (nmStateIsActivating(nm_device_state_)) {
      connecting = true;
    } else if (nm_connecting_min_ > std::chrono::milliseconds::zero() &&
               nm_connecting_since_ != std::chrono::steady_clock::time_point{} &&
               std::chrono::steady_clock::now() - nm_connecting_since_ < nm_connecting_min_) {
      // Still inside the minimum dwell, so keep reporting connecting even
      // though NM has finished. update() arms the timer that ends this.
      connecting = true;
    }
  }

  if (ifid_ == -1 || !carrier_) {
#ifdef WANT_RFKILL
    bool display_rfkill = true;
    if (config_["rfkill"].isBool()) {
      display_rfkill = config_["rfkill"].asBool();
    }
    // The rfkill switch is for wireless (WLAN) radios only, so it must not mask
    // a wired interface that merely lost its carrier (e.g. an unplugged ethernet
    // cable): such an interface has to report "disconnected", not "disabled",
    // otherwise cable-unplug detection breaks on ethernet modules (#4364).
    // Only honor rfkill when there is no interface or the interface is wireless.
    if (rfkill_.getState() && display_rfkill && (ifname_.empty() || isWireless())) {
      return "disabled";
    }
#endif
    // NetworkManager drives the entire association phase, which rtnetlink
    // cannot distinguish from an idle disconnected interface: while
    // wpa_supplicant authenticates, the link flags and the operstate are
    // byte-identical to those of a radio that is simply sitting unconnected.
    // This is why "connecting" needs NM and cannot be synthesised from the
    // netlink state below.
    if (connecting) return "connecting";
    return "disconnected";
  }
  // The carrier is up. NM stays in an activating state until it has finished IP
  // configuration, so prefer "connecting" over "linked" while it does: the
  // kernel's own DORMANT window here is only a few hundred milliseconds and
  // already covered by "linked".
  if (connecting) return "connecting";
  if (ipaddr_.empty() && ipaddr6_.empty()) return "linked";
  if (want_nm_limited_ && nm_connectivity_check_ && nmConnectivityIsLimited(nm_connectivity_)) {
    return "no-internet";
  }
  // An 802.11 interface is never "ethernet". essid_ is cleared by clearIface()
  // and only refilled by getInfo() on the timer thread, so between a carrier
  // coming up and that fetch landing there is a window where the essid is not
  // known yet -- and keying the wired state off an empty essid alone rendered
  // format-ethernet into it, flashing a wired glyph part way through every
  // wireless reconnect. Ask the kernel what the interface is instead.
  if (essid_.empty() && !isWireless()) return "ethernet";
  return "wifi";
}

auto waybar::modules::Network::update() -> void {
  std::scoped_lock lock(mutex_);

  // Netlink may have moved us to a different interface since the last update
  // (the default route changed, or a configured interface reappeared), so keep
  // the NM device proxy pointed at whichever one we are reporting on. nm_proxy_
  // is only ever set when one of the NM states was opted into. An empty ifname
  // is deliberately not a rebind -- see nmBindDevice.
  if (nm_proxy_ && !ifname_.empty() && nm_bound_ifname_ != ifname_) {
    nmBindDevice(ifname_);
  }

  std::string tooltip_format;
  auto now = std::chrono::steady_clock::now();
  auto elapsed_seconds = std::chrono::duration<double>(now - bandwidth_last_sample_time_).count();

  auto bandwidth_down = 0ull;
  auto bandwidth_up = 0ull;

  // Only recalculate bandwidth when enough time has elapsed since the last
  // sample.  Event-driven dp.emit() calls (link/addr/route changes) can
  // trigger update() between timer intervals, which would consume the byte
  // delta prematurely and show near-zero bandwidth.
  auto min_elapsed = std::chrono::duration<double>(interval_).count() * 0.5;
  if (elapsed_seconds >= min_elapsed) {
    if (elapsed_seconds <= 0.0) {
      elapsed_seconds = std::chrono::duration<double>(interval_).count();
    }
    bandwidth_last_sample_time_ = now;

    auto bandwidth = readBandwidthUsage();
    if (bandwidth.has_value()) {
      auto down_octets = bandwidth->first;
      auto up_octets = bandwidth->second;

      bandwidth_down = down_octets - bandwidth_down_total_;
      bandwidth_down_total_ = down_octets;

      bandwidth_up = up_octets - bandwidth_up_total_;
      bandwidth_up_total_ = up_octets;

      bandwidth_down_prev_ = bandwidth_down;
      bandwidth_up_prev_ = bandwidth_up;
      bandwidth_sample_seconds_ = elapsed_seconds;
    }
  } else {
    bandwidth_down = bandwidth_down_prev_;
    bandwidth_up = bandwidth_up_prev_;
    elapsed_seconds = bandwidth_sample_seconds_;
  }

  link_speed_ = readLinkSpeed();
  auto threshold_state = getState(signal_strength_);

  if (!alt_) {
    auto state = getNetworkState();
    // Every state change is one repaint of the module, so a transient one is a
    // visible flicker. Log the transition with the inputs that produced it:
    // chasing a flash otherwise means guessing which of netlink and NM moved
    // first, and they are driven by different threads.
    // NM goes quiet once the device is activated, so while the dwell is holding
    // "connecting" on screen nothing else would come along to clear it. Arm a
    // one-shot for the remainder. connected() doubles as the armed flag --
    // glibmm drops the connection when the slot returns false.
    if (state == "connecting" && !nmStateIsActivating(nm_device_state_) &&
        !nm_connecting_hold_conn_.connected()) {
      auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - nm_connecting_since_);
      if (elapsed < nm_connecting_min_) {
        nm_connecting_hold_conn_ = Glib::signal_timeout().connect(
            [this]() {
              dp.emit();
              return false;
            },
            (nm_connecting_min_ - elapsed).count() + 1);
      }
    }
    if (state != state_) {
      spdlog::debug(
          "network: state {} -> {} (if={} carrier={} v4={} v6={} essid={} nm_state={} nm_conn={})",
          state_.empty() ? "-" : state_, state, ifname_.empty() ? "-" : ifname_, carrier_,
          !ipaddr_.empty(), !ipaddr6_.empty(), essid_.empty() ? "-" : essid_, nm_device_state_,
          nm_connectivity_);
    }
    if (!state_.empty() && label_.get_style_context()->has_class(state_)) {
      label_.get_style_context()->remove_class(state_);
    }
    if (!threshold_state.empty() && config_["format-" + state + "-" + threshold_state].isString()) {
      default_format_ = config_["format-" + state + "-" + threshold_state].asString();
    } else if (config_["format-" + state].isString()) {
      default_format_ = config_["format-" + state].asString();
    } else if (config_["format"].isString()) {
      default_format_ = config_["format"].asString();
    } else {
      default_format_ = DEFAULT_FORMAT;
    }
    if (!threshold_state.empty() &&
        config_["tooltip-format-" + state + "-" + threshold_state].isString()) {
      tooltip_format = config_["tooltip-format-" + state + "-" + threshold_state].asString();
    } else if (config_["tooltip-format-" + state].isString()) {
      tooltip_format = config_["tooltip-format-" + state].asString();
    }
    if (!label_.get_style_context()->has_class(state)) {
      label_.get_style_context()->add_class(state);
    }
    format_ = default_format_;
    state_ = state;
  }

  std::string final_ipaddr_;
  if (addr_pref_ == ip_addr_pref::IPV4) {
    final_ipaddr_ = ipaddr_;
  } else if (addr_pref_ == ip_addr_pref::IPV6) {
    final_ipaddr_ = ipaddr6_;
  } else if (addr_pref_ == ip_addr_pref::IPV4_6) {
    final_ipaddr_.reserve(ipaddr_.length() + ipaddr6_.length() + 1);
    final_ipaddr_ = ipaddr_;
    final_ipaddr_ += '\n';
    final_ipaddr_ += ipaddr6_;
  }

  fmt::dynamic_format_arg_store<fmt::format_context> store;
  store.push_back(fmt::arg("essid", essid_));
  store.push_back(fmt::arg("bssid", bssid_));
  store.push_back(fmt::arg("signaldBm", signal_strength_dbm_));
  store.push_back(fmt::arg("signalStrength", signal_strength_));
  store.push_back(fmt::arg("signalStrengthApp", signal_strength_app_));
  store.push_back(fmt::arg("ifname", ifname_));
  store.push_back(fmt::arg("netmask", netmask_));
  store.push_back(fmt::arg("netmask6", netmask6_));
  store.push_back(fmt::arg("ipaddr", final_ipaddr_));
  store.push_back(fmt::arg("gwaddr", gwaddr_));
  store.push_back(fmt::arg("cidr", cidr_));
  store.push_back(fmt::arg("cidr6", cidr6_));
  store.push_back(fmt::arg("frequency", fmt::format("{:.1f}", frequency_)));
  store.push_back(fmt::arg("icon", getIcon(signal_strength_, state_)));
  store.push_back(
      fmt::arg("bandwidthDownBits", pow_format(bandwidth_down * 8ull / elapsed_seconds, "b/s")));
  store.push_back(
      fmt::arg("bandwidthUpBits", pow_format(bandwidth_up * 8ull / elapsed_seconds, "b/s")));
  store.push_back(
      fmt::arg("bandwidthTotalBits",
               pow_format((bandwidth_up + bandwidth_down) * 8ull / elapsed_seconds, "b/s")));
  store.push_back(
      fmt::arg("bandwidthDownOctets", pow_format(bandwidth_down / elapsed_seconds, "o/s")));
  store.push_back(fmt::arg("bandwidthUpOctets", pow_format(bandwidth_up / elapsed_seconds, "o/s")));
  store.push_back(fmt::arg("bandwidthTotalOctets",
                           pow_format((bandwidth_up + bandwidth_down) / elapsed_seconds, "o/s")));
  store.push_back(
      fmt::arg("bandwidthDownBytes", pow_format(bandwidth_down / elapsed_seconds, "B/s")));
  store.push_back(fmt::arg("bandwidthUpBytes", pow_format(bandwidth_up / elapsed_seconds, "B/s")));
  store.push_back(fmt::arg("bandwidthDownBytesCompact",
                           pow_format(bandwidth_down / elapsed_seconds, "B", false, false, 2)));
  store.push_back(fmt::arg("bandwidthUpBytesCompact",
                           pow_format(bandwidth_up / elapsed_seconds, "B", false, false, 2)));
  store.push_back(fmt::arg("bandwidthTotalBytes",
                           pow_format((bandwidth_up + bandwidth_down) / elapsed_seconds, "B/s")));
  store.push_back(fmt::arg("rxBitrate", pow_format(rx_bitrate_, "b/s")));
  store.push_back(fmt::arg("txBitrate", pow_format(tx_bitrate_, "b/s")));
  store.push_back(fmt::arg("linkSpeed", pow_format(link_speed_ * 1000000ull, "b/s", false, true)));

  auto text = fmt::vformat(format_, store);
  if (setLabelMarkup(text)) {
    if (text.empty()) {
      event_box_.hide();
    } else {
      event_box_.show();
    }
  }
  if (tooltipEnabled()) {
    if (tooltip_format.empty() && config_["tooltip-format"].isString()) {
      tooltip_format = config_["tooltip-format"].asString();
    }
    if (!tooltip_format.empty()) {
      setTooltipMarkup(fmt::vformat(tooltip_format, store));
    } else {
      setTooltipMarkup(text);
    }
  }

  // Call parent update
  ALabel::update();
}

// https://gist.github.com/rressi/92af77630faf055934c723ce93ae2495
static bool wildcardMatch(const std::string& pattern, const std::string& text) {
  auto P = static_cast<int>(pattern.size());
  auto T = static_cast<int>(text.size());

  auto p = 0, fallback_p = -1;
  auto t = 0, fallback_t = -1;

  while (t < T) {
    // Wildcard match:
    if (p < P && pattern[p] == '*') {
      fallback_p = p++;  // starting point after failures
      fallback_t = t;    // starting point after failures
    }

    // Simple match:
    else if (p < P && (pattern[p] == '?' || pattern[p] == text[t])) {
      p++;
      t++;
    }

    // Failure, fall back just after last matched '*':
    else if (fallback_p >= 0) {
      p = fallback_p + 1;  // position just after last matched '*"
      t = ++fallback_t;    // re-try to match text from here
    }

    // There were no '*' before, so we fail here:
    else {
      return false;
    }
  }

  // Consume all '*' at the end of pattern:
  while (p < P && pattern[p] == '*') p++;

  return p == P;
}

bool waybar::modules::Network::matchInterface(const std::string& ifname,
                                              const std::vector<std::string>& altnames,
                                              std::string& matched) const {
  if (!config_["interface"].isString()) {
    return false;
  }

  auto config_ifname = config_["interface"].asString();
  if (config_ifname == ifname || wildcardMatch(config_ifname, ifname)) {
    matched = ifname;
    return true;
  }

  for (const auto& altname : altnames) {
    if (config_ifname == altname || wildcardMatch(config_ifname, altname)) {
      matched = altname;
      return true;
    }
  }

  return false;
}

void waybar::modules::Network::clearIface() {
  ifid_ = -1;
  ifname_.clear();
  essid_.clear();
  bssid_.clear();
  ipaddr_.clear();
  ipaddr6_.clear();
  gwaddr_.clear();
  netmask_.clear();
  netmask6_.clear();
  carrier_ = false;
  is_p2p_ = false;
  cidr_ = 0;
  cidr6_ = 0;
  signal_strength_dbm_ = 0;
  signal_strength_ = 0;
  signal_strength_app_.clear();
  link_speed_ = 0;
  frequency_ = 0.0;
  rx_bitrate_ = 0;
  tx_bitrate_ = 0;
}

int waybar::modules::Network::handleEvents(struct nl_msg* msg, void* data) {
  auto* net = static_cast<waybar::modules::Network*>(data);
  std::scoped_lock lock(net->mutex_);
  auto* nh = nlmsg_hdr(msg);
  bool is_del_event = false;

  switch (nh->nlmsg_type) {
    case RTM_DELLINK:
      is_del_event = true;
    case RTM_NEWLINK: {
      auto* ifi = static_cast<struct ifinfomsg*>(NLMSG_DATA(nh));
      struct nlattr* attrs[IFLA_MAX + 1];
      std::string ifname;
      std::vector<std::string> altnames;
      std::optional<bool> carrier;

      if (nlmsg_parse(nh, sizeof(*ifi), attrs, IFLA_MAX, nullptr) < 0) {
        spdlog::error("network: failed to parse netlink attributes");
        return NL_SKIP;
      }

      if (net->ifid_ != -1 && ifi->ifi_index != net->ifid_) {
        return NL_OK;
      }

      // Check if the interface goes "down" and if we want to detect the
      // external interface.
      if (net->ifid_ != -1 && !(ifi->ifi_flags & IFF_UP) && !net->config_["interface"].isString()) {
        // The current interface is now down, all the routes associated with
        // it have been deleted, so start looking for a new default route.
        spdlog::debug("network: if{} down", net->ifid_);
        net->clearIface();
        net->emit_pending_ = true;
        net->want_route_dump_ = true;
        net->askForStateDump();
        return NL_OK;
      }

      if (attrs[IFLA_IFNAME] != nullptr) {
        const char* ifname_ptr = nla_get_string(attrs[IFLA_IFNAME]);
        size_t ifname_len = nla_len(attrs[IFLA_IFNAME]) - 1;  // minus \0
        ifname = std::string(ifname_ptr, ifname_len);
      }

      if (attrs[IFLA_CARRIER] != nullptr) {
        carrier = nla_get_u8(attrs[IFLA_CARRIER]) == 1;
      }

      if (attrs[IFLA_PROP_LIST] != nullptr) {
        struct nlattr* prop;
        int rem;

        nla_for_each_nested(prop, attrs[IFLA_PROP_LIST], rem) {
          if (nla_type(prop) == IFLA_ALT_IFNAME) {
            const char* altname_ptr = nla_get_string(prop);
            size_t altname_len = nla_len(prop) - 1;  // minus \0
            altnames.emplace_back(altname_ptr, altname_len);
          }
        }
      }

      if (!is_del_event && ifi->ifi_index == net->ifid_) {
        // Update interface information
        if (net->ifname_.empty() && !ifname.empty()) {
          net->ifname_ = ifname;
        }
        if (carrier.has_value()) {
          if (net->carrier_ != *carrier) {
            if (*carrier) {
              // Ask for WiFi information
              net->thread_timer_.wake_up();
            } else {
              // clear state related to WiFi connection
              net->essid_.clear();
              net->bssid_.clear();
              net->signal_strength_dbm_ = 0;
              net->signal_strength_ = 0;
              net->signal_strength_app_.clear();
              net->frequency_ = 0.0;
              net->tx_bitrate_ = 0;
              net->rx_bitrate_ = 0;
            }
          }
          net->carrier_ = carrier.value();
        }
      } else if (!is_del_event && net->ifid_ == -1) {
        // Checking if it's an interface we care about.
        std::string matched;
        if (net->matchInterface(ifname, altnames, matched)) {
          if (ifname == matched) {
            spdlog::debug("network: selecting new interface {}/{}", ifname, ifi->ifi_index);
          } else {
            spdlog::debug("network: selecting new interface {}/{} (matched altname {})", ifname,
                          ifi->ifi_index, matched);
          }

          net->ifname_ = ifname;
          net->ifid_ = ifi->ifi_index;
          if ((ifi->ifi_flags & IFF_POINTOPOINT) != 0) {
            net->is_p2p_ = true;
          }
          if ((ifi->ifi_flags & IFF_UP) == 0) {
            // With some network drivers (e.g. mt7921e), the interface may
            // report having a carrier even though interface is down.
            carrier = false;
          }
          if (carrier.has_value()) {
            net->carrier_ = carrier.value();
          }
          net->thread_timer_.wake_up();
          /* An address for this new interface should be received via an
           * RTM_NEWADDR event either because we ask for a dump of both links
           * and addrs, or because this interface has just been created and
           * the addr will be sent after the RTM_NEWLINK event.
           * So we don't need to do anything. */
        }
      } else if (is_del_event && net->ifid_ >= 0) {
        // Our interface has been deleted, start looking/waiting for one we care.
        spdlog::debug("network: interface {}/{} deleted", net->ifname_, net->ifid_);

        net->clearIface();
        net->emit_pending_ = true;
      }
      break;
    }

    case RTM_DELADDR:
      is_del_event = true;
    case RTM_NEWADDR: {
      auto* ifa = static_cast<struct ifaddrmsg*>(NLMSG_DATA(nh));
      ssize_t attrlen = IFA_PAYLOAD(nh);
      struct rtattr* ifa_rta = IFA_RTA(ifa);

      // safely compare signed/unsigned
      if (std::cmp_not_equal(ifa->ifa_index, net->ifid_)) {
        return NL_OK;
      }

      // We ignore address mark as scope for the link or host,
      // which should leave scope global addresses.
      if (ifa->ifa_scope >= RT_SCOPE_LINK) {
        return NL_OK;
      }
      for (; RTA_OK(ifa_rta, attrlen); ifa_rta = RTA_NEXT(ifa_rta, attrlen)) {
        switch (ifa_rta->rta_type) {
          case IFA_ADDRESS:
            if (net->is_p2p_) continue;
          case IFA_LOCAL:
            char ipaddr[INET6_ADDRSTRLEN];
            if (!is_del_event) {
              bool addr_changed = false;
              std::string changed_ipaddr;
              int changed_cidr = 0;
              if ((net->addr_pref_ == ip_addr_pref::IPV4 ||
                   net->addr_pref_ == ip_addr_pref::IPV4_6) &&
                  net->cidr_ == 0 && ifa->ifa_family == AF_INET) {
                if (inet_ntop(ifa->ifa_family, RTA_DATA(ifa_rta), ipaddr, sizeof(ipaddr)) !=
                    nullptr) {
                  net->ipaddr_ = ipaddr;
                  net->cidr_ = ifa->ifa_prefixlen;
                  addr_changed = true;
                  changed_ipaddr = net->ipaddr_;
                  changed_cidr = net->cidr_;
                }
              } else if ((net->addr_pref_ == ip_addr_pref::IPV6 ||
                          net->addr_pref_ == ip_addr_pref::IPV4_6) &&
                         net->cidr6_ == 0 && ifa->ifa_family == AF_INET6) {
                if (inet_ntop(ifa->ifa_family, RTA_DATA(ifa_rta), ipaddr, sizeof(ipaddr)) !=
                    nullptr) {
                  net->ipaddr6_ = ipaddr;
                  net->cidr6_ = ifa->ifa_prefixlen;
                  addr_changed = true;
                  changed_ipaddr = net->ipaddr6_;
                  changed_cidr = net->cidr6_;
                }
              }

              switch (ifa->ifa_family) {
                case AF_INET: {
                  struct in_addr netmask;
                  // Left-shifting a 32-bit int by 32 is undefined behavior
                  netmask.s_addr = ifa->ifa_prefixlen == 0
                                       ? 0
                                       : htonl(~uint32_t{0} << (32 - ifa->ifa_prefixlen));
                  net->netmask_ = inet_ntop(ifa->ifa_family, &netmask, ipaddr, sizeof(ipaddr));
                  break;
                }
                case AF_INET6: {
                  struct in6_addr netmask6;
                  for (int i = 0; i < 16; i++) {
                    int v = ((i + 1) * 8) - ifa->ifa_prefixlen;
                    v = std::clamp(v, 0, 8);
                    netmask6.s6_addr[i] = 0xffu << v;
                  }
                  net->netmask6_ = inet_ntop(ifa->ifa_family, &netmask6, ipaddr, sizeof(ipaddr));
                  break;
                }
              }
              if (addr_changed) {
                spdlog::debug("network: {}, new addr {}/{}", net->ifname_, changed_ipaddr,
                              changed_cidr);
              }
            } else {
              if (ifa->ifa_family == AF_INET) {
                net->ipaddr_.clear();
                net->cidr_ = 0;
                net->netmask_.clear();
              } else if (ifa->ifa_family == AF_INET6) {
                net->ipaddr6_.clear();
                net->cidr6_ = 0;
                net->netmask6_.clear();
              }
              spdlog::debug("network: {} addr deleted {}/{}", net->ifname_,
                            inet_ntop(ifa->ifa_family, RTA_DATA(ifa_rta), ipaddr, sizeof(ipaddr)),
                            ifa->ifa_prefixlen);
            }
            net->emit_pending_ = true;
            break;
        }
      }
      break;
    }

    case RTM_DELROUTE:
      is_del_event = true;
    case RTM_NEWROUTE: {
      // Based on https://gist.github.com/Yawning/c70d804d4b8ae78cc698
      // to find the interface used to reach the outside world

      auto* rtm = static_cast<struct rtmsg*>(NLMSG_DATA(nh));
      int family = rtm->rtm_family;
      ssize_t attrlen = RTM_PAYLOAD(nh);
      struct rtattr* attr = RTM_RTA(rtm);
      char gateway_addr[INET6_ADDRSTRLEN];
      bool has_gateway = false;
      bool has_destination = false;
      int temp_idx = -1;
      uint32_t priority = 0;

      /* Find the message(s) concerting the main routing table, each message
       * corresponds to a single routing table entry.
       */
      if (rtm->rtm_table != RT_TABLE_MAIN) {
        return NL_OK;
      }

      /* Parse all the attributes for a single routing table entry. */
      for (; RTA_OK(attr, attrlen); attr = RTA_NEXT(attr, attrlen)) {
        /* Determine if this routing table entry corresponds to the default
         * route by seeing if it has a gateway, and if a destination addr is
         * set, that it is all 0s.
         */
        switch (attr->rta_type) {
          case RTA_GATEWAY:
            /* The gateway of the route.
             *
             * If someone ever needs to figure out the gateway address as well,
             * it's here as the attribute payload.
             */
            inet_ntop(family, RTA_DATA(attr), gateway_addr, sizeof(gateway_addr));
            has_gateway = true;
            break;
          case RTA_DST: {
            /* The destination address.
             * Should be either missing, or maybe all 0s.  Accept both.
             */
            const auto* dest = static_cast<const unsigned char*>(RTA_DATA(attr));
            size_t dest_size = RTA_PAYLOAD(attr);
            for (size_t i = 0; i < dest_size; ++i) {
              if (dest[i] != 0) {
                has_destination = true;
                break;
              }
            }

            if (rtm->rtm_dst_len != 0) {
              // We have found a destination like 0.0.0.0/24, this is not a
              // default gateway route.
              has_destination = true;
            }
            break;
          }
          case RTA_OIF:
            /* The output interface index. */
            temp_idx = *static_cast<int*>(RTA_DATA(attr));
            break;
          case RTA_PRIORITY:
            priority = *static_cast<uint32_t*>(RTA_DATA(attr));
            break;
          default:
            break;
        }
      }

      // Check if we have a default route.
      if (has_gateway && !has_destination && temp_idx != -1) {
        // Check if this is the first default route we see, or if this new
        // route have a higher priority.
        /** Module doesn`t update state, because RTA_GATEWAY call before enable new router and set
        higher priority. Disable router -> RTA_GATEWAY -> up new router -> set higher priority added
        checking route id
        **/
        if (!is_del_event && ((net->ifid_ == -1) || (priority < net->route_priority_))) {
          // Clear if's state for the case were there is a higher priority
          // route on a different interface.
          net->clearIface();
          net->ifid_ = temp_idx;
          net->route_priority_ = priority;
          net->gwaddr_ = gateway_addr;
          spdlog::debug("network: new default route via {} on if{} metric {}", gateway_addr,
                        temp_idx, priority);

          /* Ask ifname associated with temp_idx as well as carrier status */
          struct ifinfomsg ifinfo_hdr = {
              .ifi_family = AF_UNSPEC,
              .ifi_index = temp_idx,
          };
          int err;
          err = nl_send_simple(net->ev_sock_, RTM_GETLINK, NLM_F_REQUEST, &ifinfo_hdr,
                               sizeof(ifinfo_hdr));
          if (err < 0) {
            spdlog::error("network: failed to ask link info: {}", err);
            /* Ask for a dump of all links instead */
            net->want_link_dump_ = true;
          }

          /* Also ask for the address. Asking for a addresses of a specific
           * interface doesn't seems to work so ask for a dump of all
           * addresses. */
          net->want_addr_dump_ = true;
          net->askForStateDump();
          net->thread_timer_.wake_up();
        } else if (is_del_event && temp_idx == net->ifid_ && net->route_priority_ == priority) {
          spdlog::debug("network: default route deleted {}/if{} metric {}", net->ifname_, temp_idx,
                        priority);

          net->clearIface();
          net->emit_pending_ = true;
          /* Ask for a dump of all routes in case another one is already
           * setup. If there's none, there'll be an event with new one
           * later. */
          net->want_route_dump_ = true;
          net->askForStateDump();
        }
      }
      break;
    }
  }

  return NL_OK;
}

void waybar::modules::Network::askForStateDump() {
  /* We need to wait until the current dump is done before sending new
   * messages. handleEventsDone() is called when a dump is done. */
  if (dump_in_progress_) return;

  struct rtgenmsg rt_hdr = {
      .rtgen_family = AF_UNSPEC,
  };

  if (want_route_dump_) {
    nl_send_simple(ev_sock_, RTM_GETROUTE, NLM_F_DUMP, &rt_hdr, sizeof(rt_hdr));
    want_route_dump_ = false;
    dump_in_progress_ = true;

  } else if (want_link_dump_) {
    nl_send_simple(ev_sock_, RTM_GETLINK, NLM_F_DUMP, &rt_hdr, sizeof(rt_hdr));
    want_link_dump_ = false;
    dump_in_progress_ = true;

  } else if (want_addr_dump_) {
    nl_send_simple(ev_sock_, RTM_GETADDR, NLM_F_DUMP, &rt_hdr, sizeof(rt_hdr));
    want_addr_dump_ = false;
    dump_in_progress_ = true;
  }
}

int waybar::modules::Network::handleEventsDone(struct nl_msg* msg, void* data) {
  auto* net = static_cast<waybar::modules::Network*>(data);
  net->dump_in_progress_ = false;
  net->askForStateDump();
  return NL_OK;
}

int waybar::modules::Network::handleDumpInterrupted(struct nl_msg*, void* data) {
  auto* net = static_cast<waybar::modules::Network*>(data);
  // State changed mid-dump: request another one right after this one.
  net->want_link_dump_ = true;
  net->want_addr_dump_ = true;
  if (!net->config_["interface"].isString()) {
    net->want_route_dump_ = true;
  }
  return NL_OK;
}

int waybar::modules::Network::handleScan(struct nl_msg* msg, void* data) {
  auto* net = static_cast<waybar::modules::Network*>(data);
  auto* gnlh = static_cast<genlmsghdr*>(nlmsg_data(nlmsg_hdr(msg)));
  struct nlattr* tb[NL80211_ATTR_MAX + 1];
  struct nlattr* bss[NL80211_BSS_MAX + 1];
  struct nla_policy bss_policy[NL80211_BSS_MAX + 1]{};
  bss_policy[NL80211_BSS_TSF].type = NLA_U64;
  bss_policy[NL80211_BSS_FREQUENCY].type = NLA_U32;
  bss_policy[NL80211_BSS_BSSID].type = NLA_UNSPEC;
  bss_policy[NL80211_BSS_BEACON_INTERVAL].type = NLA_U16;
  bss_policy[NL80211_BSS_CAPABILITY].type = NLA_U16;
  bss_policy[NL80211_BSS_INFORMATION_ELEMENTS].type = NLA_UNSPEC;
  bss_policy[NL80211_BSS_SIGNAL_MBM].type = NLA_U32;
  bss_policy[NL80211_BSS_SIGNAL_UNSPEC].type = NLA_U8;
  bss_policy[NL80211_BSS_STATUS].type = NLA_U32;

  if (nla_parse(tb, NL80211_ATTR_MAX, genlmsg_attrdata(gnlh, 0), genlmsg_attrlen(gnlh, 0),
                nullptr) < 0) {
    return NL_SKIP;
  }
  if (tb[NL80211_ATTR_BSS] == nullptr) {
    return NL_SKIP;
  }
  if (nla_parse_nested(bss, NL80211_BSS_MAX, tb[NL80211_ATTR_BSS], bss_policy) != 0) {
    return NL_SKIP;
  }
  if (!net->associatedOrJoined(bss)) {
    return NL_SKIP;
  }
  net->parseEssid(bss);
  net->parseSignal(bss);
  net->parseFreq(bss);
  net->parseBssid(bss);
  return NL_OK;
}

int waybar::modules::Network::handleStationGet(struct nl_msg* msg, void* data) {
  auto* net = static_cast<waybar::modules::Network*>(data);
  auto* gnlh = static_cast<genlmsghdr*>(nlmsg_data(nlmsg_hdr(msg)));
  struct nlattr* tb[NL80211_ATTR_MAX + 1];

  if (nla_parse(tb, NL80211_ATTR_MAX, genlmsg_attrdata(gnlh, 0), genlmsg_attrlen(gnlh, 0),
                nullptr) < 0) {
    return NL_SKIP;
  }

  if (tb[NL80211_ATTR_STA_INFO] == nullptr) {
    return NL_SKIP;
  }

  struct nlattr* sinfo[NL80211_STA_INFO_MAX + 1];
  if (nla_parse_nested(sinfo, NL80211_STA_INFO_MAX, tb[NL80211_ATTR_STA_INFO], nullptr) != 0) {
    return NL_SKIP;
  }

  if (sinfo[NL80211_STA_INFO_TX_BITRATE] != nullptr) {
    struct nlattr* tx_br_info[NL80211_RATE_INFO_MAX + 1];
    if (nla_parse_nested(tx_br_info, NL80211_RATE_INFO_MAX, sinfo[NL80211_STA_INFO_TX_BITRATE],
                         nullptr) == 0) {
      if (tx_br_info[NL80211_RATE_INFO_BITRATE32] != nullptr) {
        net->tx_bitrate_ = nla_get_u32(tx_br_info[NL80211_RATE_INFO_BITRATE32]) * 100000ULL;
      } else if (tx_br_info[NL80211_RATE_INFO_BITRATE] != nullptr) {
        net->tx_bitrate_ = nla_get_u16(tx_br_info[NL80211_RATE_INFO_BITRATE]) * 100000ULL;
      }
    }
  }

  if (sinfo[NL80211_STA_INFO_RX_BITRATE] != nullptr) {
    struct nlattr* rx_br_info[NL80211_RATE_INFO_MAX + 1];
    if (nla_parse_nested(rx_br_info, NL80211_RATE_INFO_MAX, sinfo[NL80211_STA_INFO_RX_BITRATE],
                         nullptr) == 0) {
      if (rx_br_info[NL80211_RATE_INFO_BITRATE32] != nullptr) {
        net->rx_bitrate_ = nla_get_u32(rx_br_info[NL80211_RATE_INFO_BITRATE32]) * 100000ULL;
      } else if (rx_br_info[NL80211_RATE_INFO_BITRATE] != nullptr) {
        net->rx_bitrate_ = nla_get_u16(rx_br_info[NL80211_RATE_INFO_BITRATE]) * 100000ULL;
      }
    }
  }
  return NL_OK;
}

void waybar::modules::Network::parseEssid(struct nlattr** bss) {
  if (bss[NL80211_BSS_INFORMATION_ELEMENTS] != nullptr) {
    const auto* ies = static_cast<const uint8_t*>(nla_data(bss[NL80211_BSS_INFORMATION_ELEMENTS]));
    auto ies_len = nla_len(bss[NL80211_BSS_INFORMATION_ELEMENTS]);
    const auto hdr_len = 2;
    while (ies_len >= hdr_len) {
      const auto len = ies[1];
      if (len > ies_len - hdr_len) {
        return;
      }
      if (ies[0] == 0) {  // type 0 = SSID
        essid_ = Glib::Markup::escape_text(
            toSingleLine(std::string(reinterpret_cast<const char*>(ies + hdr_len), len)));
        return;
      }
      ies_len -= hdr_len + len;
      ies += hdr_len + len;
    }
  }
}

void waybar::modules::Network::parseSignal(struct nlattr** bss) {
  if (bss[NL80211_BSS_SIGNAL_MBM] != nullptr) {
    // signalstrength in dBm from mBm
    signal_strength_dbm_ = nla_get_s32(bss[NL80211_BSS_SIGNAL_MBM]) / 100;

    // uses nmcli implementation for calculating strength
    // https://github.com/NetworkManager/NetworkManager/blob/23ffa5fc6e7acbd7a96138c6c18f478f5127177d/src/libnm-platform/wifi/nm-wifi-utils-nl80211.c#L411

    const int noise_floor_dbm = -90;
    const int signal_max_dbm = -20;
    signal_strength_dbm_ = std::clamp(signal_strength_dbm_, noise_floor_dbm, signal_max_dbm);
    signal_strength_ =
        100 -
        (70 * ((static_cast<float>(signal_max_dbm) - static_cast<float>(signal_strength_dbm_)) /
               (static_cast<float>(signal_max_dbm) - static_cast<float>(noise_floor_dbm))));

    if (signal_strength_dbm_ >= -50) {
      signal_strength_app_ = "Great Connectivity";
    } else if (signal_strength_dbm_ >= -60) {
      signal_strength_app_ = "Good Connectivity";
    } else if (signal_strength_dbm_ >= -67) {
      signal_strength_app_ = "Streaming";
    } else if (signal_strength_dbm_ >= -70) {
      signal_strength_app_ = "Web Surfing";
    } else if (signal_strength_dbm_ >= -80) {
      signal_strength_app_ = "Basic Connectivity";
    } else {
      signal_strength_app_ = "Poor Connectivity";
    }
  }
  if (bss[NL80211_BSS_SIGNAL_UNSPEC] != nullptr) {
    signal_strength_ = nla_get_u8(bss[NL80211_BSS_SIGNAL_UNSPEC]);
  }
}

void waybar::modules::Network::parseFreq(struct nlattr** bss) {
  if (bss[NL80211_BSS_FREQUENCY] != nullptr) {
    // in GHz
    frequency_ = static_cast<double>(nla_get_u32(bss[NL80211_BSS_FREQUENCY])) / 1000;
  }
}

void waybar::modules::Network::parseBssid(struct nlattr** bss) {
  if (bss[NL80211_BSS_BSSID] != nullptr) {
    auto* bssid = static_cast<uint8_t*>(nla_data(bss[NL80211_BSS_BSSID]));
    auto bssid_len = nla_len(bss[NL80211_BSS_BSSID]);
    if (bssid_len == 6) {
      bssid_ = fmt::format("{:x}:{:x}:{:x}:{:x}:{:x}:{:x}", bssid[0], bssid[1], bssid[2], bssid[3],
                           bssid[4], bssid[5]);
    }
  }
}

bool waybar::modules::Network::associatedOrJoined(struct nlattr** bss) {
  if (bss[NL80211_BSS_STATUS] == nullptr) {
    return false;
  }
  auto status = nla_get_u32(bss[NL80211_BSS_STATUS]);
  switch (status) {
    case NL80211_BSS_STATUS_ASSOCIATED:
    case NL80211_BSS_STATUS_IBSS_JOINED:
    case NL80211_BSS_STATUS_AUTHENTICATED:
      return true;
    default:
      return false;
  }
}

auto waybar::modules::Network::getInfo() -> void {
  struct nl_msg* nl_msg = nlmsg_alloc();
  if (nl_msg == nullptr) {
    return;
  }
  if (genlmsg_put(nl_msg, NL_AUTO_PORT, NL_AUTO_SEQ, nl80211_id_, 0, NLM_F_DUMP,
                  NL80211_CMD_GET_SCAN, 0) == nullptr ||
      nla_put_u32(nl_msg, NL80211_ATTR_IFINDEX, ifid_) < 0) {
    nlmsg_free(nl_msg);
    return;
  }
  int err = nl_send_sync(sock_, nl_msg);
  if (err < 0) {
    spdlog::warn("nl80211: nl_send_sync get_scan error {}", err);
    // Proceeding here as get_scan might not be essential if we already have ifid_
  }

  // If connected to an AP, try to get station data for bitrate
  if (ifid_ > 0 && !bssid_.empty() && nl80211_id_ >= 0) {
    nl_msg = nlmsg_alloc();
    if (nl_msg == nullptr) {
      return;
    }

    // Convert BSSID string to uint8_t array
    uint8_t bssid_mac[ETH_ALEN];
    if (sscanf(bssid_.c_str(), "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", &bssid_mac[0], &bssid_mac[1],
               &bssid_mac[2], &bssid_mac[3], &bssid_mac[4], &bssid_mac[5]) == ETH_ALEN) {
      if (genlmsg_put(nl_msg, NL_AUTO_PORT, NL_AUTO_SEQ, nl80211_id_, 0, 0, /* No DUMP flag */
                      NL80211_CMD_GET_STATION, 0) == nullptr ||
          nla_put_u32(nl_msg, NL80211_ATTR_IFINDEX, ifid_) < 0 ||
          nla_put(nl_msg, NL80211_ATTR_MAC, ETH_ALEN, bssid_mac) < 0) {
        nlmsg_free(nl_msg);
        return;
      }
      err = util::nl_send_and_wait_for_ack(station_sock_, nl_msg);
      if (err < 0) {
        spdlog::warn("nl80211: get_station error: {}", nl_geterror(err));
      }
    } else {
      spdlog::warn("nl80211: Failed to parse BSSID string: {}", bssid_);
      nlmsg_free(nl_msg);
    }
  }
}
