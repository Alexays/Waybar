#include "util/audio_backend.hpp"

#include <fmt/core.h>
#include <pulse/def.h>
#include <pulse/error.h>
#include <pulse/introspect.h>
#include <pulse/operation.h>
#include <pulse/subscribe.h>
#include <pulse/timeval.h>
#include <pulse/volume.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "util/string.hpp"

namespace waybar::util {

// Retrying at once turns a persistent failure (a server dropping every connection, a reply
// libpulse rejects) into a connect/fail busy loop on the PulseAudio thread.
static constexpr pa_usec_t kReconnectDelay = 1 * PA_USEC_PER_SEC;

AudioBackend::AudioBackend(std::function<void()> on_updated_cb, private_constructor_tag tag)
    : mainloop_(nullptr),
      mainloop_api_(nullptr),
      context_(nullptr),
      volume_(0),
      muted_(false),
      source_volume_(0),
      source_muted_(false),
      on_updated_cb_(std::move(on_updated_cb)) {
  // Initialize pa_volume_ and pa_source_volume_ with safe defaults
  pa_cvolume_init(&pa_volume_);
  pa_cvolume_init(&pa_source_volume_);
  mainloop_ = pa_threaded_mainloop_new();
  if (mainloop_ == nullptr) {
    throw std::runtime_error("pa_mainloop_new() failed.");
  }
  pa_threaded_mainloop_lock(mainloop_);
  mainloop_api_ = pa_threaded_mainloop_get_api(mainloop_);
  try {
    connectContext();
    if (pa_threaded_mainloop_start(mainloop_) < 0) {
      throw std::runtime_error("pa_mainloop_run() failed.");
    }
  } catch (...) {
    // The destructor does not run for a throwing constructor; contextStateCb() may have
    // already dropped context_ on a synchronous failure.
    if (context_ != nullptr) {
      pa_context_disconnect(context_);
      pa_context_unref(context_);
      context_ = nullptr;
    }
    pa_threaded_mainloop_unlock(mainloop_);
    pa_threaded_mainloop_free(mainloop_);
    mainloop_ = nullptr;
    throw;
  }
  pa_threaded_mainloop_unlock(mainloop_);
}

AudioBackend::~AudioBackend() {
  if (mainloop_ != nullptr) {
    // Lock the mainloop so we can safely disconnect the context.
    // This must be done before stopping the thread.
    pa_threaded_mainloop_lock(mainloop_);
    if (reconnect_timer_ != nullptr) {
      mainloop_api_->time_free(reconnect_timer_);
      reconnect_timer_ = nullptr;
    }
    if (context_ != nullptr) {
      pa_context_disconnect(context_);
      pa_context_unref(context_);
      context_ = nullptr;
    }
    pa_threaded_mainloop_unlock(mainloop_);
    pa_threaded_mainloop_stop(mainloop_);
    pa_threaded_mainloop_free(mainloop_);
  }
}

std::shared_ptr<AudioBackend> AudioBackend::getInstance(std::function<void()> on_updated_cb) {
  private_constructor_tag tag;
  return std::make_shared<AudioBackend>(on_updated_cb, tag);
}

void AudioBackend::connectContext() {
  context_ = pa_context_new(mainloop_api_, "waybar");
  if (context_ == nullptr) {
    throw std::runtime_error("pa_context_new() failed.");
  }
  pa_context_set_state_callback(context_, contextStateCb, this);
  if (pa_context_connect(context_, nullptr, PA_CONTEXT_NOFAIL, nullptr) < 0) {
    auto err =
        fmt::format("pa_context_connect() failed: {}", pa_strerror(pa_context_errno(context_)));
    throw std::runtime_error(err);
  }
}

// Reconnect the context without ever throwing. This is safe to call from within
// a PulseAudio state callback (which runs in pure C libpulse frames), where an
// escaping C++ exception cannot be unwound and would abort the process.
bool AudioBackend::reconnectContext() noexcept {
  try {
    connectContext();
    return true;
  } catch (const std::exception& e) {
    spdlog::error("PulseAudio reconnect failed: {}", e.what());
    return false;
  } catch (...) {
    spdlog::error("PulseAudio reconnect failed: unknown error");
    return false;
  }
}

// Called with the mainloop lock held.
void AudioBackend::scheduleReconnect() {
  if (reconnect_timer_ != nullptr) return;
  struct timeval when;
  pa_timeval_add(pa_gettimeofday(&when), kReconnectDelay);
  reconnect_timer_ = mainloop_api_->time_new(mainloop_api_, &when, reconnectTimerCb, this);
  if (reconnect_timer_ == nullptr) {
    spdlog::error("PulseAudio reconnect could not be scheduled");
  }
}

void AudioBackend::reconnectTimerCb(pa_mainloop_api* api, pa_time_event* e,
                                    const struct timeval* /*tv*/, void* data) {
  auto* backend = static_cast<AudioBackend*>(data);
  api->time_free(e);
  backend->reconnect_timer_ = nullptr;
  backend->reconnecting_ = true;
  // Never throw across the libpulse C callback boundary.
  if (!backend->reconnectContext()) {
    spdlog::warn("PulseAudio context reconnect failed; retrying");
    if (backend->context_ != nullptr) {
      pa_context_unref(backend->context_);
      backend->context_ = nullptr;
    }
    backend->scheduleReconnect();
  }
  backend->reconnecting_ = false;
}

void AudioBackend::contextStateCb(pa_context* c, void* data) {
  auto* backend = static_cast<AudioBackend*>(data);
  switch (pa_context_get_state(c)) {
    case PA_CONTEXT_TERMINATED:
      // Only quit the mainloop if this is still the active context.
      // During reconnection, the old context fires TERMINATED after the new one
      // has already been created; quitting in that case would kill the new context.
      // Note: context_ is only written from PA callbacks (while the mainloop lock is
      // held), so this comparison is safe within any PA callback.
      if (backend->context_ == nullptr || backend->context_ == c) {
        backend->mainloop_api_->quit(backend->mainloop_api_, 0);
      }
      break;
    case PA_CONTEXT_READY:
      if (auto* o = pa_context_get_server_info(c, serverInfoCb, data)) pa_operation_unref(o);
      pa_context_set_subscribe_callback(c, subscribeCb, data);
      if (auto* o = pa_context_subscribe(c,
                                         static_cast<enum pa_subscription_mask>(
                                             static_cast<int>(PA_SUBSCRIPTION_MASK_SERVER) |
                                             static_cast<int>(PA_SUBSCRIPTION_MASK_SINK) |
                                             static_cast<int>(PA_SUBSCRIPTION_MASK_SINK_INPUT) |
                                             static_cast<int>(PA_SUBSCRIPTION_MASK_SOURCE) |
                                             static_cast<int>(PA_SUBSCRIPTION_MASK_SOURCE_OUTPUT)),
                                         nullptr, nullptr))
        pa_operation_unref(o);
      break;
    case PA_CONTEXT_FAILED:
      if (pa_context_errno(c) != PA_ERR_CONNECTIONREFUSED) {
        // When pulseaudio server restarts, the connection is "failed". Try to reconnect.
        // pa_threaded_mainloop_lock is already acquired in callback threads.
        // So there is no need to lock it again.
        //
        // Guard against re-entrancy: pa_context_connect() can fire this callback
        // synchronously with PA_CONTEXT_FAILED again, which would otherwise
        // recurse (FAILED -> connect -> FAILED -> ...) and busy-loop.
        if (backend->reconnecting_) {
          break;
        }
        spdlog::debug("PulseAudio context failed: {}; reconnecting in {} s",
                      pa_strerror(pa_context_errno(c)), kReconnectDelay / PA_USEC_PER_SEC);
        if (backend->context_ != nullptr) {
          pa_context_disconnect(backend->context_);
          pa_context_unref(backend->context_);
          backend->context_ = nullptr;
        }
        backend->scheduleReconnect();
      }
      break;
    case PA_CONTEXT_CONNECTING:
    case PA_CONTEXT_AUTHORIZING:
    case PA_CONTEXT_SETTING_NAME:
    default:
      break;
  }
}

/*
 * Called when an event we subscribed to occurs.
 */
void AudioBackend::subscribeCb(pa_context* context, pa_subscription_event_type_t type, uint32_t idx,
                               void* data) {
  unsigned facility = type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
  unsigned operation = type & PA_SUBSCRIPTION_EVENT_TYPE_MASK;
  if (operation != PA_SUBSCRIPTION_EVENT_CHANGE) {
    return;
  }
  if (facility == PA_SUBSCRIPTION_EVENT_SERVER) {
    if (auto* o = pa_context_get_server_info(context, serverInfoCb, data)) pa_operation_unref(o);
  } else if (facility == PA_SUBSCRIPTION_EVENT_SINK) {
    if (auto* o = pa_context_get_sink_info_by_index(context, idx, sinkInfoCb, data))
      pa_operation_unref(o);
  } else if (facility == PA_SUBSCRIPTION_EVENT_SINK_INPUT) {
    if (auto* o = pa_context_get_sink_info_list(context, sinkInfoCb, data)) pa_operation_unref(o);
  } else if (facility == PA_SUBSCRIPTION_EVENT_SOURCE) {
    if (auto* o = pa_context_get_source_info_by_index(context, idx, sourceInfoCb, data))
      pa_operation_unref(o);
  } else if (facility == PA_SUBSCRIPTION_EVENT_SOURCE_OUTPUT) {
    if (auto* o = pa_context_get_source_info_list(context, sourceInfoCb, data))
      pa_operation_unref(o);
  }
}

/*
 * Called in response to a volume change request
 */
void AudioBackend::volumeModifyCb(pa_context* c, int success, void* data) {
  auto* backend = static_cast<AudioBackend*>(data);
  if (success != 0) {
    if ((backend->context_ != nullptr) &&
        pa_context_get_state(backend->context_) == PA_CONTEXT_READY) {
      if (auto* o = pa_context_get_sink_info_by_index(backend->context_, backend->sink_idx_,
                                                      sinkInfoCb, data))
        pa_operation_unref(o);
    }
  } else {
    spdlog::debug("Volume modification failed");
  }
}

void AudioBackend::sourceVolumeModifyCb(pa_context* c, int success, void* data) {
  auto* backend = static_cast<AudioBackend*>(data);
  if (success != 0) {
    if ((backend->context_ != nullptr) &&
        pa_context_get_state(backend->context_) == PA_CONTEXT_READY) {
      if (auto* o = pa_context_get_source_info_by_index(backend->context_, backend->source_idx_,
                                                        sourceInfoCb, data))
        pa_operation_unref(o);
    }
  } else {
    spdlog::debug("Source volume modification failed");
  }
}

/*
 * Called when the requested sink information is ready.
 */
void AudioBackend::sinkInfoCb(pa_context* /*context*/, const pa_sink_info* i, int /*eol*/,
                              void* data) {
  if (i == nullptr) return;

  auto running = i->state == PA_SINK_RUNNING;
  auto idle = i->state == PA_SINK_IDLE;
  spdlog::trace("Sink name {} Running:[{}] Idle:[{}]", i->name, running, idle);

  auto* backend = static_cast<AudioBackend*>(data);
  std::unique_lock<std::mutex> lock(backend->state_mutex_);

  if (!backend->ignored_sinks_.empty()) {
    for (const auto& ignored_sink : backend->ignored_sinks_) {
      if (ignored_sink == i->description) {
        if (i->name == backend->current_sink_name_) {
          // If the current sink happens to be ignored it is never considered running
          // so it will be replaced with another sink.
          backend->current_sink_running_ = false;
        }

        return;
      }
    }
  }

  // Resolve which sink to report deterministically, independent of the order in
  // which PulseAudio enumerates sinks during a sink_info_list sweep.
  //
  // When the default sink has an explicit mapping, the mapped target sink is the
  // definitive selection ("the sink named by the value is considered to be the
  // current sink instead of the one named by the key"): only that target sink may
  // write the reported volume/mute state. The mapping is keyed on the stable
  // default_sink_name (set once per server-info update) rather than on the mutable
  // current_sink_name_. Previously the mapping override and the "pick a running
  // sink" fallback both mutated current_sink_name_ mid-sweep, so the mapping could
  // be overridden by whichever running sink happened to be enumerated, and the
  // reported volume depended on enumeration order.
  if (const auto mapping = backend->sink_mapping_.find(backend->default_sink_name);
      mapping != backend->sink_mapping_.end()) {
    if (i->name != mapping->second) {
      // A mapping is in effect but this is not the mapped target sink; ignore it so
      // it can never override the target's reported volume.
      return;
    }
    backend->current_sink_name_ = i->name;
    backend->current_sink_running_ = (i->state == PA_SINK_RUNNING || i->state == PA_SINK_IDLE);
  } else {
    backend->default_sink_running_ = backend->default_sink_name == i->name &&
                                     (i->state == PA_SINK_RUNNING || i->state == PA_SINK_IDLE);

    if (i->name != backend->default_sink_name && i->name != backend->current_sink_name_ &&
        !backend->default_sink_running_) {
      return;
    }

    if (backend->current_sink_name_ == i->name) {
      backend->current_sink_running_ = (i->state == PA_SINK_RUNNING || i->state == PA_SINK_IDLE);
    }

    if (!backend->current_sink_running_ &&
        (i->state == PA_SINK_RUNNING || i->state == PA_SINK_IDLE)) {
      backend->current_sink_name_ = i->name;
      backend->current_sink_running_ = true;
    }
  }

  if (backend->current_sink_name_ == i->name) {
    // Safely copy the volume structure
    if (pa_cvolume_valid(&i->volume) != 0) {
      backend->pa_volume_ = i->volume;
      float volume =
          static_cast<float>(pa_cvolume_avg(&(backend->pa_volume_))) / float{PA_VOLUME_NORM};
      backend->sink_idx_ = i->index;
      backend->volume_ = std::round(volume * 100.0F);
    } else {
      spdlog::error("Invalid volume structure received from PulseAudio");
      // Initialize with safe defaults
      pa_cvolume_init(&backend->pa_volume_);
      backend->volume_ = 0;
    }

    backend->muted_ = i->mute != 0;
    backend->desc_ = i->description;
    backend->monitor_ = i->monitor_source_name;
    const auto* sess_media = pa_proplist_gets(i->proplist, "sess.media");
    const std::string sink_name = i->name != nullptr ? i->name : "";
    const std::string monitor_name =
        i->monitor_source_name != nullptr ? i->monitor_source_name : "";
    backend->is_airplay_ = (sess_media != nullptr && std::string_view(sess_media) == "raop") ||
                           containsWord(sink_name, "raop") || containsWord(monitor_name, "raop");
    backend->port_name_ = i->active_port != nullptr ? i->active_port->name : "Unknown";
    if (const auto* ff = pa_proplist_gets(i->proplist, PA_PROP_DEVICE_FORM_FACTOR)) {
      backend->form_factor_ = ff;
    } else {
      backend->form_factor_ = "";
    }
    lock.unlock();
    backend->on_updated_cb_();
  }
}

/*
 * Called when the requested source information is ready.
 */
void AudioBackend::sourceInfoCb(pa_context* /*context*/, const pa_source_info* i, int /*eol*/,
                                void* data) {
  auto* backend = static_cast<AudioBackend*>(data);
  std::unique_lock<std::mutex> lock(backend->state_mutex_);
  if (i != nullptr && backend->default_source_name_ == i->name) {
    if (pa_cvolume_valid(&i->volume) != 0) {
      backend->pa_source_volume_ = i->volume;
    } else {
      pa_cvolume_init(&backend->pa_source_volume_);
    }
    auto source_volume = static_cast<float>(pa_cvolume_avg(&(i->volume))) / float{PA_VOLUME_NORM};
    backend->source_volume_ = std::round(source_volume * 100.0F);
    backend->source_idx_ = i->index;
    backend->source_muted_ = i->mute != 0;
    backend->source_desc_ = i->description;
    backend->source_port_name_ = i->active_port != nullptr ? i->active_port->name : "Unknown";
    lock.unlock();
    backend->on_updated_cb_();
  }
}

/*
 * Called when the requested information on the server is ready. This is
 * used to find the default PulseAudio sink.
 */
void AudioBackend::serverInfoCb(pa_context* context, const pa_server_info* i, void* data) {
  auto* backend = static_cast<AudioBackend*>(data);
  if (i == nullptr) return;
  {
    std::lock_guard<std::mutex> lock(backend->state_mutex_);
    backend->current_sink_name_ = i->default_sink_name ? i->default_sink_name : "";
    backend->default_sink_name = i->default_sink_name ? i->default_sink_name : "";
    backend->default_source_name_ = i->default_source_name ? i->default_source_name : "";
  }

  if (auto* o = pa_context_get_sink_info_list(context, sinkInfoCb, data)) pa_operation_unref(o);
  if (auto* o = pa_context_get_source_info_list(context, sourceInfoCb, data)) pa_operation_unref(o);
}

uint16_t AudioBackend::getVolume(PulseaudioTarget target) const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (target == PulseaudioTarget::Source) {
    return source_volume_;
  } else {
    return volume_;
  }
}

void AudioBackend::changeVolume(uint16_t volume, uint16_t min_volume, uint16_t max_volume,
                                PulseaudioTarget target) {
  // Early return if context is not ready
  if ((context_ == nullptr) || pa_context_get_state(context_) != PA_CONTEXT_READY) {
    spdlog::error("PulseAudio context not ready");
    return;
  }

  bool is_source = target == PulseaudioTarget::Source;

  pa_cvolume ref_volume;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    ref_volume = is_source ? pa_source_volume_ : pa_volume_;
  }

  // Prepare volume structure
  pa_cvolume pa_volume;

  pa_cvolume_init(&pa_volume);

  // Use existing volume structure if valid, otherwise create a safe default
  if ((pa_cvolume_valid(&ref_volume) != 0) && (pa_channels_valid(ref_volume.channels) != 0)) {
    pa_volume = ref_volume;
  } else {
    // Mono for sources (microphones), stereo for sinks
    pa_volume.channels = is_source ? 1 : 2;
    spdlog::debug("Using default volume structure ({} channels)", pa_volume.channels);
  }

  // Set the volume safely
  volume = std::clamp(volume, min_volume, max_volume);
  pa_volume_t vol = volume * (static_cast<double>(PA_VOLUME_NORM) / 100);

  // Set all channels to the same volume manually to avoid pa_cvolume_set
  for (uint8_t i = 0; i < pa_volume.channels; i++) {
    pa_volume.values[i] = vol;
  }

  // Apply the volume change
  pa_threaded_mainloop_lock(mainloop_);
  if (is_source) {
    if (auto* o = pa_context_set_source_volume_by_index(context_, source_idx_, &pa_volume,
                                                        sourceVolumeModifyCb, this))
      pa_operation_unref(o);
  } else {
    if (auto* o = pa_context_set_sink_volume_by_index(context_, sink_idx_, &pa_volume,
                                                      volumeModifyCb, this))
      pa_operation_unref(o);
  }
  pa_threaded_mainloop_unlock(mainloop_);
}

void AudioBackend::changeVolume(ChangeType change_type, double step, uint16_t max_volume,
                                PulseaudioTarget target) {
  // Early return if context is not ready
  if ((context_ == nullptr) || pa_context_get_state(context_) != PA_CONTEXT_READY) {
    spdlog::error("PulseAudio context not ready");
    return;
  }

  bool is_source = target == PulseaudioTarget::Source;

  pa_cvolume ref_volume;
  uint16_t current_volume;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    ref_volume = is_source ? pa_source_volume_ : pa_volume_;
    current_volume = is_source ? source_volume_ : volume_;
  }

  // Prepare volume structure
  pa_cvolume pa_volume;
  pa_cvolume_init(&pa_volume);

  // Use existing volume structure if valid, otherwise create a safe default
  if ((pa_cvolume_valid(&ref_volume) != 0) && (pa_channels_valid(ref_volume.channels) != 0)) {
    pa_volume = ref_volume;
  } else {
    // Mono for sources (microphones), stereo for sinks
    pa_volume.channels = is_source ? 1 : 2;
    spdlog::debug("Using default volume structure ({} channels)", pa_volume.channels);

    // Initialize all channels to current volume level
    double volume_tick = static_cast<double>(PA_VOLUME_NORM) / 100;
    pa_volume_t vol = current_volume * volume_tick;
    for (uint8_t i = 0; i < pa_volume.channels; i++) {
      pa_volume.values[i] = vol;
    }

    // No need to continue with volume change if we had to create a new structure
    pa_threaded_mainloop_lock(mainloop_);
    if (is_source) {
      if (auto* o = pa_context_set_source_volume_by_index(context_, source_idx_, &pa_volume,
                                                          sourceVolumeModifyCb, this))
        pa_operation_unref(o);
    } else {
      if (auto* o = pa_context_set_sink_volume_by_index(context_, sink_idx_, &pa_volume,
                                                        volumeModifyCb, this))
        pa_operation_unref(o);
    }
    pa_threaded_mainloop_unlock(mainloop_);
    return;
  }

  // Calculate volume change
  double volume_tick = static_cast<double>(PA_VOLUME_NORM) / 100;
  pa_volume_t change;
  max_volume = std::min(max_volume, static_cast<uint16_t>(PA_VOLUME_UI_MAX));

  if (change_type == ChangeType::Increase && current_volume < max_volume) {
    // Calculate how much to increase
    if (current_volume + step > max_volume) {
      change = round((max_volume - current_volume) * volume_tick);
    } else {
      change = round(step * volume_tick);
    }

    // Manually increase each channel's volume
    for (uint8_t i = 0; i < pa_volume.channels; i++) {
      pa_volume.values[i] = std::min(pa_volume.values[i] + change, PA_VOLUME_MAX);
    }
  } else if (change_type == ChangeType::Decrease && current_volume > 0) {
    // Calculate how much to decrease
    if (current_volume - step < 0) {
      change = round(current_volume * volume_tick);
    } else {
      change = round(step * volume_tick);
    }

    // Manually decrease each channel's volume
    for (uint8_t i = 0; i < pa_volume.channels; i++) {
      pa_volume.values[i] = (pa_volume.values[i] > change) ? (pa_volume.values[i] - change) : 0;
    }
  } else {
    // No change needed
    return;
  }

  // Apply the volume change
  pa_threaded_mainloop_lock(mainloop_);
  if (is_source) {
    if (auto* o = pa_context_set_source_volume_by_index(context_, source_idx_, &pa_volume,
                                                        sourceVolumeModifyCb, this))
      pa_operation_unref(o);
  } else {
    if (auto* o = pa_context_set_sink_volume_by_index(context_, sink_idx_, &pa_volume,
                                                      volumeModifyCb, this))
      pa_operation_unref(o);
  }
  pa_threaded_mainloop_unlock(mainloop_);
}

bool AudioBackend::getMuted(PulseaudioTarget target) const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (target == PulseaudioTarget::Source) {
    return source_muted_;
  } else {
    return muted_;
  }
}

void AudioBackend::toggleSinkMute() {
  if (context_ == nullptr || pa_context_get_state(context_) != PA_CONTEXT_READY) return;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    muted_ = !muted_;
  }
  pa_threaded_mainloop_lock(mainloop_);
  if (auto* o = pa_context_set_sink_mute_by_index(context_, sink_idx_, static_cast<int>(muted_),
                                                  nullptr, nullptr))
    pa_operation_unref(o);
  pa_threaded_mainloop_unlock(mainloop_);
}

void AudioBackend::toggleSinkMute(bool mute) {
  if (context_ == nullptr || pa_context_get_state(context_) != PA_CONTEXT_READY) return;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    muted_ = mute;
  }
  pa_threaded_mainloop_lock(mainloop_);
  if (auto* o = pa_context_set_sink_mute_by_index(context_, sink_idx_, static_cast<int>(muted_),
                                                  nullptr, nullptr))
    pa_operation_unref(o);
  pa_threaded_mainloop_unlock(mainloop_);
}

void AudioBackend::toggleSourceMute() {
  if (context_ == nullptr || pa_context_get_state(context_) != PA_CONTEXT_READY) return;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    source_muted_ = !source_muted_;
  }
  pa_threaded_mainloop_lock(mainloop_);
  if (auto* o = pa_context_set_source_mute_by_index(
          context_, source_idx_, static_cast<int>(source_muted_), nullptr, nullptr))
    pa_operation_unref(o);
  pa_threaded_mainloop_unlock(mainloop_);
}

void AudioBackend::toggleSourceMute(bool mute) {
  if (context_ == nullptr || pa_context_get_state(context_) != PA_CONTEXT_READY) return;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    source_muted_ = mute;
  }
  pa_threaded_mainloop_lock(mainloop_);
  if (auto* o = pa_context_set_source_mute_by_index(
          context_, source_idx_, static_cast<int>(source_muted_), nullptr, nullptr))
    pa_operation_unref(o);
  pa_threaded_mainloop_unlock(mainloop_);
}

void AudioBackend::unmute(PulseaudioTarget target) {
  if (target == PulseaudioTarget::Source) {
    toggleSourceMute(false);
  } else {
    toggleSinkMute(false);
  }
}

bool AudioBackend::isBluetooth() {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return monitor_.find("a2dp_sink") != std::string::npos ||  // PulseAudio
         monitor_.find("a2dp-sink") != std::string::npos ||  // PipeWire
         monitor_.find("bluez") != std::string::npos;
}

bool AudioBackend::isAirplay() {  // AirPlay Audio via RAOP
  std::lock_guard<std::mutex> lock(state_mutex_);
  return is_airplay_;
}

void AudioBackend::setIgnoredSinks(const Json::Value& config) {
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (config.isArray()) {
    for (const auto& ignored_sink : config) {
      if (ignored_sink.isString()) {
        ignored_sinks_.push_back(ignored_sink.asString());
      }
    }
  }
}

void AudioBackend::setSinkMapping(const Json::Value& config) {
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (config.isObject()) {
    for (auto it = config.begin(); it != config.end(); ++it) {
      if (it.key().isString() && it->isString()) {
        sink_mapping_.emplace(it.key().asString(), it->asString());
      }
    }
  }
}

}  // namespace waybar::util
