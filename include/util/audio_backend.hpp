#pragma once

#include <json/value.h>
#include <pulse/context.h>
#include <pulse/introspect.h>
#include <pulse/thread-mainloop.h>
#include <pulse/volume.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "util/backend_common.hpp"

namespace waybar::util {

enum class PulseaudioTarget {
  Sink,
  Source,
};

class AudioBackend {
 private:
  static void subscribeCb(pa_context*, pa_subscription_event_type_t, uint32_t, void*);
  static void contextStateCb(pa_context*, void*);
  static void reconnectTimerCb(pa_mainloop_api*, pa_time_event*, const struct timeval*, void*);
  static void sinkInfoCb(pa_context*, const pa_sink_info*, int, void*);
  static void sourceInfoCb(pa_context*, const pa_source_info* i, int, void* data);
  static void serverInfoCb(pa_context*, const pa_server_info*, void*);
  static void volumeModifyCb(pa_context*, int, void*);
  static void sourceVolumeModifyCb(pa_context*, int, void*);
  void connectContext();
  // Non-throwing reconnect used from the PulseAudio callback thread. Throwing
  // across the libpulse C callback boundary calls std::terminate, so this
  // swallows any failure and reports it via the return value instead.
  bool reconnectContext() noexcept;
  void scheduleReconnect();

  pa_threaded_mainloop* mainloop_;
  pa_mainloop_api* mainloop_api_;
  pa_context* context_;
  // Guards against the FAILED -> connect -> FAILED recursion / busy loop when a
  // reconnect attempt fails synchronously inside pa_context_connect().
  bool reconnecting_{false};
  // Pending reconnect, or nullptr. Only touched with the mainloop lock held.
  pa_time_event* reconnect_timer_{nullptr};
  pa_cvolume pa_volume_;
  pa_cvolume pa_source_volume_;

  // SINK
  uint32_t sink_idx_{0};
  uint16_t volume_;
  bool muted_;
  std::string port_name_;
  std::string form_factor_;
  std::string desc_;
  std::string monitor_;
  std::string current_sink_name_;
  bool is_airplay_{false};  // AirPlay Audio (RAOP) sink
  std::string default_sink_name;
  bool default_sink_running_;
  bool current_sink_running_;
  // SOURCE
  uint32_t source_idx_{0};
  uint16_t source_volume_;
  bool source_muted_;
  std::string source_port_name_;
  std::string source_desc_;
  std::string default_source_name_;

  std::vector<std::string> ignored_sinks_;
  std::map<std::string, std::string> sink_mapping_;

  std::function<void()> on_updated_cb_ = NOOP;

  // Guards the sink/source state above between the PulseAudio callbacks and the GTK-thread
  // getters. Not the mainloop lock: the callbacks hold that while on_updated_cb_() may block.
  mutable std::mutex state_mutex_;

  /* Hack to keep constructor inaccessible but still public.
   * This is required to be able to use std::make_shared.
   * It is important to keep this class only accessible via a reference-counted
   * pointer because the destructor will manually free memory, and this could be
   * a problem with C++20's copy and move semantics.
   */
  struct private_constructor_tag {};

 public:
  static std::shared_ptr<AudioBackend> getInstance(std::function<void()> on_updated_cb = NOOP);

  AudioBackend(std::function<void()> on_updated_cb, private_constructor_tag tag);
  ~AudioBackend();

  void changeVolume(uint16_t volume, uint16_t min_volume = 0, uint16_t max_volume = 100,
                    PulseaudioTarget target = PulseaudioTarget::Sink);
  void changeVolume(ChangeType change_type, double step = 1, uint16_t max_volume = 100,
                    PulseaudioTarget target = PulseaudioTarget::Sink);

  void setIgnoredSinks(const Json::Value& config);
  void setSinkMapping(const Json::Value& config);

  std::string getSinkPortName() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return port_name_;
  }
  std::string getFormFactor() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return form_factor_;
  }
  std::string getSinkDesc() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return desc_;
  }
  std::string getMonitor() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return monitor_;
  }
  std::string getCurrentSinkName() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return current_sink_name_;
  }
  bool getCurrentSinkRunning() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return current_sink_running_;
  }
  uint16_t getSinkVolume() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return volume_;
  }
  bool getSinkMuted() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return muted_;
  }
  uint16_t getSourceVolume() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return source_volume_;
  }
  bool getSourceMuted() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return source_muted_;
  }
  std::string getSourcePortName() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return source_port_name_;
  }
  std::string getSourceDesc() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return source_desc_;
  }
  std::string getDefaultSourceName() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return default_source_name_;
  }

  void toggleSinkMute();
  void toggleSinkMute(bool);

  void toggleSourceMute();
  void toggleSourceMute(bool);

  uint16_t getVolume(PulseaudioTarget) const;
  bool getMuted(PulseaudioTarget) const;
  void unmute(PulseaudioTarget);

  bool isBluetooth();
  bool isAirplay();  // true for AirPlay Audio (RAOP) sinks
};

}  // namespace waybar::util
