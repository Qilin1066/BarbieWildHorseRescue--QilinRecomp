// Sound output, through SDL3: the mixer's 48 kHz float frames to the
// default playback device (docs/audio.md, "Output").
//
// The mixer runs on the audio clock (the host's steady clock), catching up
// whenever the game reaches DirectSound; what it mixes is queued here. The
// queue starts with a cushion of silence, so the device never runs dry
// between catch-ups, and its length is held there by trimming the
// playback rate a little (at most 0.5%, inaudible), which absorbs the
// drift between the device's clock and the host's.
#pragma once

#include "../audio_band_limit.hpp"
#include "../playing_device.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct SDL_AudioStream;

namespace qilin::platform {

// The calling thread (DirectSound's mixer) raised above the game's threads,
// as SDL raises the device's own thread: the mixer holds the sound's lock
// while it mixes, so at the usual priority a busy machine both starved the
// device's queue (crackles) and kept every DirectSound call of the game
// waiting behind a preempted mixer. False where the system refuses.
bool raise_mixer_priority();

// How much longer than usual the cushion is kept, by how often the device
// runs dry: kDryTimes within kDryWindowMs, and it grows by kGrowMs. After ten
// minutes of sound without a gap a step is taken back, so a few bad moments
// (a virus scan, an update) don't leave the sound late until the game is
// closed; where it has to grow again after that, twice as long the next time.
class GrownCushion {
public:
    static constexpr uint32_t kDryTimes = 3, kDryWindowMs = 10000, kGrowMs = 20, kMostGrownMs = 160;
    static constexpr uint64_t kCalmMs = 600'000, kMostCalmMs = 16 * kCalmMs;
    uint32_t ms() const { return steps_ * kGrowMs; }
    // The device ran dry at `now` (ms): whether the cushion grows.
    bool dry(uint64_t now);
    // So much was played since without a gap: whether it gets shorter.
    bool played(uint32_t frames, uint32_t rate);

private:
    uint32_t steps_ = 0, lately_ = 0;
    uint64_t since_ = 0, frames_ = 0, calm_ms_ = kCalmMs;
    bool taken_back_ = false;
};

class AudioOut {
public:
    AudioOut() = default;
    AudioOut(const AudioOut&) = delete;
    AudioOut& operator=(const AudioOut&) = delete;
    // Opens a playback device for `channels` channels at `rate`:
    // 2 (stereo) or 6 (5.1: front left, right, centre, LFE, back left,
    // right), or 0 for the device's own (6 where it has that many). False
    // (with a message printed) where there's no sound device; the game then
    // runs silent and retries during mixing.
    // `device` names a playback device (as playback_devices lists them).
    // An empty or unavailable selection uses the system's default. SDL
    // follows changes to that default. Retries keep the mixer's layout.
    // An active stream accepts repeated requests only for the same configuration.
    bool start(uint32_t rate, uint32_t channels, const std::string& device = {});
    // Another device or layout (as start's) from now on, for the settings
    // menu: asked for here, opened by the next maintain (on the mixer's
    // thread, outside DirectSound's lock), the old one playing until it has;
    // retried during mixing if it can't be. Any thread.
    void select_device(const std::string& device);
    void select_channels(uint32_t channels);
    // The playback devices' names, for the settings menu.
    static std::vector<std::string> playback_devices();
    // The cushion (ms) for a device that takes `frames` at a time at `rate`:
    // two of its turns and some room, where that is more than the usual one
    // (a Bluetooth headset's can be 40 ms and longer). 0: not known.
    // `least`: no less than so much (the settings' latency).
    static uint32_t cushion_for(uint32_t frames, uint32_t rate, uint32_t least = 60);
    // That least one (ms), from now on; before start or while playing.
    void select_latency(uint32_t ms);
    ~AudioOut();

    // Interleaved float frames of `channels` channels (channels(), read
    // when they were mixed), in the channel order given to start(). No
    // device work: frames without a device are dropped (maintain), and so
    // are frames mixed for a layout the device no longer has (the menu's
    // change took effect between the mix and the push).
    void push(const float* frames, uint32_t count, uint32_t channels);
    // The device's upkeep, while mixing: the menu's device or layout, a
    // retry after a failure (each second) and the selected device's check
    // (unplugged, or back). It can
    // take as long as opening a device, so DirectSound calls it outside its
    // lock: push, on another thread meanwhile, goes on to the old stream
    // until the new one has opened. One call at a time; another returns.
    void maintain();

    // Before a mixer catch-up: after a long stall, discard stale output and
    // play only the last cushion of newly mixed frames. Captures are separate.
    void prepare_catch_up(uint64_t frames);
    // Silence up to the cushion, where the queue has run short of it: when
    // the mix starts (DirectSoundCreate, seconds after the device opened)
    // and resumes after a pause, so the first blocks after don't arrive at
    // an empty queue and crackle while the slow trim rebuilds it.
    void prime();

    uint32_t channels() const { return channels_.load(std::memory_order_relaxed); }
    // For the sound log: frames queued for the device (-1 if unknown), and
    // the playback-rate trim.
    int queued_frames() const;
    float trim() const;
    // Frames given to the device's queue so far, and frames dropped because
    // output was unavailable, its queue was full, or a catch-up was stale.
    uint64_t pushed() const;
    uint64_t dropped() const;
    // How often the device ran out of sound while it played.
    uint64_t ran_dry() const;

private:
    bool open(bool auto_layout, uint32_t channels);
    void reopen();
    bool open_device(uint32_t id, bool auto_layout, uint32_t channels);
    void close_device();
    void failed();
    int queued_frames_locked() const;
    void install(::SDL_AudioStream* stream, uint32_t id, uint32_t channels);
    // device_mu_: the device's work (start, maintain), held for all of it;
    // mu_: what push and select_* use too (the stream, the trim, the counts,
    // the failure's state, the menu's requests), held only briefly by the
    // device's work, never across opening a device. Fields the device's work alone writes, with
    // both held where push reads them, are read under either.
    std::mutex device_mu_;
    mutable std::mutex mu_;
    uint64_t retry_at_ = 0;
    // When sound was last pushed, since when the device has taken none, and the frames then queued.
    uint64_t pushed_at_ = 0, still_since_ = 0;
    uint32_t left_ = 0;
    uint64_t next_device_check_ = 0, next_format_check_ = 0;
    uint32_t selected_device_id_ = 0;
    uint32_t rejected_device_id_ = 0;
    bool audio_initialized_ = false;
    bool fallback_on_retry_ = false;
    bool retrying_quietly_ = false;  // a retry has failed: the next ones aren't logged until one succeeds
    std::string device_;
    PlayingDevice card_;  // the device's format, as its own thread last had it
    ::SDL_AudioStream* stream_ = nullptr;
    uint32_t rate_ = 0;
    // The layout of the stream that plays (install, with it), or the one
    // the next opens with; push takes only frames mixed for it.
    std::atomic<uint32_t> channels_{0};
    uint32_t asked_channels_ = 0;  // 0: the device's own
    // The menu's selections not yet taken up by maintain (mu_).
    bool device_requested_ = false, channels_requested_ = false;
    std::string requested_device_;
    uint32_t requested_channels_ = 0;
    uint32_t target_frames_ = 0;  // the cushion held queued
    float ratio_ = 1.0f;
    uint64_t pushed_ = 0, dropped_ = 0;
    uint64_t discard_ = 0;
    // (These too under mu_, but for set_target's first call.)
    uint32_t fade_in_ = 0;    // frames still to fade in, after a device opened or ran dry
    std::vector<float> faded_;
    AudioBandLimit band_limit_;      // for a device of a low rate, on the samples as they are queued
    bool flowing_ = false;    // frames have gone to this stream: an empty queue now is a dry device
    GrownCushion grown_;
    uint32_t least_ms_ = 60;  // select_latency's
    uint32_t base_ms_ = 60;   // the cushion before what it has grown by (cushion_for)
    uint64_t dry_ = 0;
    uint64_t coming_ = 0;     // frames the catch-up under way has still to push
    bool note_dry(uint64_t now, uint32_t count);
    void follow_device();
    void set_target();
};

}  // namespace qilin::platform
