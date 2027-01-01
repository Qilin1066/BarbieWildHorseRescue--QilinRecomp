// DirectSound (the XDK's DSOUND library), replaced natively over the audio
// engine (recomp/runtime/audio). docs/audio.md describes the design.
//
// From GBTGhoulies--QilinRecomp's, with what this game needs that its
// didn't: this game has no XACT and drives DirectSound itself, so it uses
// DirectSound's own 3D positioning (SetPosition, SetVelocity, the distances,
// the rolloff curve, the listener), play-cursor notifications, GetCaps and
// GetSpeakerConfig. Functions are found by name in this build's symbols;
// one the build doesn't have is simply not registered. 3D (v0.11.0) runs the
// library's own calculator, lifted, over its own blocks kept in guest memory
// (see 3D); the stream object's vtables are this build's.
//
// In the sister game XACT, lifted, calls these. DirectSound on the Xbox
// programs the APU's voice processor and runs effects on its DSP; here the
// voices are the audio engine's, mixed in software, with the DSP's effects
// (the I3DL2 reverb) native. The audio clock is the host's: the mixer runs
// on its own thread, a few milliseconds behind it, and on every DirectSound
// call it catches up to the time since the device was created, so a sound
// plays for as long as it does on the console and GetStatus reports its end
// when it comes. One lock covers the mixer's state; guest code (a stream's
// callback) never runs under it.
//
// Settings that change a voice's sound but aren't applied (LFOs, the
// multi envelope, mix bin headroom) are named once at run time if the game
// uses them. Anything not modelled at all stops the runtime with its name.
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <thread>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "audio.hpp"
#include "night_mode.hpp"
#include "audio_out.hpp"
#include "clock.hpp"
#include "host.hpp"
#include "sched.hpp"
#include "short_memory.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {

rt::Mem mem(const rt::Context& c) { return rt::Mem{c.mem, c.mem_size}; }
uint32_t ld(const rt::Context& c, uint32_t a) { return rt::ld32(mem(c), a, 0); }
uint16_t ld16(const rt::Context& c, uint32_t a) { return rt::ld16(mem(c), a, 0); }
void st(const rt::Context& c, uint32_t a, uint32_t v) { rt::st32(mem(c), a, v, 0); }

[[noreturn]] void unmodelled(const char* fn, const std::string& what) {
    static std::string why;
    why = strf("%s: %s isn't modelled yet", fn, what.c_str());
    rt::trap(0, why.c_str());
}

void notice_once(const std::string& what) {
    static std::set<std::string> said;
    if (said.insert(what).second) std::printf("qilin_run: audio: %s isn't applied yet\n", what.c_str());
}

constexpr uint32_t kDsOk = 0;
// E_OUTOFMEMORY, DSERR_FXUNAVAILABLE, E_INVALIDARG: what the library returns
// when its memory runs out, a hardware limit is reached, or a parameter is bad.
constexpr uint32_t kDsOutOfMemory = 0x8007000E, kDsFxUnavailable = 0x88780032, kDsInvalidParam = 0x80070057;
constexpr uint32_t kDsInvalidCall = 0x88780032;  // DSERR_INVALIDCALL, MAKE_DSHRESULT(50)
constexpr uint32_t kNotifyStop = 0xFFFFFFFFu;  // DSBPN_OFFSETSTOP
// XMEDIAPACKET status values (the XDK's: S_OK, E_PENDING, E_ABORT).
constexpr uint32_t kPacketSuccess = 0, kPacketPending = 0x8000000Au, kPacketFlushed = 0x80004004u;

// ---------------------------------------------------------------- objects
struct Buffer {
    uint32_t refs = 1;
    uint32_t flags = 0;
    uint32_t output = 0;  // the submix buffer it feeds (SetOutputBuffer), or 0 for the mix bins
    audio::Voice voice;
    // A stream (CreateSoundStream): its callback and context, how many packets
    // it takes at once, and the packets submitted and not yet completed, by id.
    bool stream = false;
    bool resume_on_start = false;  // Pause(3) on a voice not yet running: resume when it starts
    bool synch_paused = false;     // Pause(2): until IDirectSound_SynchPlayback
    // Play with DSBPLAY_SYNCHPLAYBACK: armed, holding its looping flag, until
    // SynchPlayback starts it with the streams paused with Pause(2).
    std::optional<bool> synchronized_loop;
    uint32_t callback = 0, context = 0, max_packets = 0;
    struct Packet {
        uint32_t completed_size = 0, status = 0, event = 0, context = 0;  // XMEDIAPACKET's pointers and context
    };
    std::map<uint32_t, Packet> packets;
    bool flush_after_release = false;  // FlushEx with the envelope (flag 2): flush once the release has played
    // FlushEx with flag 4, as the original's voice flags 0x1000 and 0x2000:
    // the envelope released, then the stream held (reporting
    // DSSTREAMSTATUS_ENVELOPE, new packets queued but not started) until a
    // flush. XACT stops a cue's stream this way and waits for that status
    // before it flushes; without it the stream went on playing.
    bool hold_after_release = false, held = false;
    // DirectSound's 3D voice data (Set3DVoiceData): the DS3DVOICEDATA
    // dwords after its flags, as the original keeps them, and whether the
    // voice uses them (Use3DVoiceData).
    uint32_t d3[14] = {};
    bool has_3d = false, use_3d = false;
    // Play-cursor notifications (SetNotificationPositions): byte offsets in
    // the buffer, or kNotifyStop for when it stops, each with the event
    // object to signal; and where the cursor was when last looked at.
    struct Notify {
        uint32_t offset, event;
    };
    std::vector<Notify> notifies;
    uint32_t notify_pos = 0;
    bool notify_playing = false;
    // DirectSound's own 3D (a DSBCAPS_CTRL3D buffer or stream): the
    // library's 3D block for the voice, in guest memory and its layout
    // (0xA4 bytes: dirty flags, the DS3DBUFFER fields, the calculator's
    // results, the HRTF source's state at +0x7C), and the voice data the
    // calculator writes for it (0x38 bytes, a DS3DVOICEDATA) after it.
    uint32_t block3d = 0;
    uint32_t own = 0, own_bytes = 0;  // the memory DirectSound gave a buffer created with dwBufferBytes (0: the game's own)
    // A submix (DSBCAPS_MIXIN) buffer's status: it mixes whatever feeds it
    // from the moment it's made, but GetStatus reports it playing only
    // between a Play and a Stop of its own, as the original's does (the
    // buffer's voice state, 0x1CDAFC, which nothing sets for a buffer never
    // played). XACT's sound sources are such buffers, never played, and a
    // source counts as free again once its status is 0 and no cue holds it.
    bool submix_played = false;
};

// A packet the mixer finished (or a flush dropped), waiting to be reported
// where the console would report it: in a DPC, so not while the processor's
// level is raised to DISPATCH_LEVEL or above.
struct Completion {
    uint32_t stream, id, bytes, status;
};

struct DirectSound {
    std::mutex m;  // everything below; never held while guest code runs
    uint32_t object = 0, refs = 0;
    std::map<uint32_t, std::unique_ptr<Buffer>> buffers;  // by guest address
    std::vector<uint32_t> spare_objects;                  // guest slots for object headers, free
    std::vector<uint32_t> spare_3d;                       // guest slots for 3D blocks, free
    std::multimap<uint32_t, uint32_t> spare_memory;       // buffers' own memory, free: bytes -> address
    // The listener's 3D block and the I3DL2 listener after it, as the
    // original keeps them at its object's +0x30 and +0x80 (see 3D below).
    uint32_t listener = 0;
    std::chrono::steady_clock::time_point epoch;
    platform::AudioOut* out = nullptr;  // the speakers, if there's a sound device
    uint64_t mixed = 0;  // output frames mixed so far
    uint32_t next_packet = 1;
    std::vector<Completion> completions;
    std::vector<uint32_t> notify_events;  // events of notification positions passed, to signal from a guest thread
    std::unique_ptr<audio::WavWriter> wav;
    std::string dump_path;
    uint8_t* mem = nullptr;  // guest RAM, for the mixer thread
    size_t mem_size = 0;
    bool over = false;       // stopped for good (stop): `mem` may be gone, and nothing is mixed any more
    audio::Bins bins;
    audio::I3dl2Reverb reverb;
    // SetI3DL2Listener with DS3D_DEFERRED: applied at the next commit.
    std::optional<audio::I3dl2Params> pending_i3dl2;
    audio::Limiter limiter;  // the stereo fold's
    std::vector<float> speakers, stereo;
    std::thread mixer;
    std::atomic<bool> quit{false};
    float volume = 1.0f;                                 // the settings' volume, on what goes to the device
    audio::NightMode night;                              // before it, as far as night_mode asks (set_night_mode)
    bool night_mode = false;
    bool mono = false;                                   // the settings' mono and balance (-1 to 1), likewise
    float balance = 0;
    audio::Sides sides;
    audio::OutputGain gain;                              // what applies it, without a step
    float peak = 0;                                      // the mix's loudest sample since the sound log last looked
    bool paused = false;                                 // the settings menu is up: nothing mixed, the clock stopped
    std::chrono::steady_clock::time_point paused_at;
    uint64_t clock_floor = 0;                            // the audio clock's last reading (it never goes back)
    std::condition_variable wake;
    void stop() {
        if (mixer.joinable()) {
            quit = true;
            wake.notify_all();
            mixer.join();
        }
        const std::lock_guard lock(m);  // (a guest thread may be in a call)
        over = true;
        if (wav && !wav->close()) std::fprintf(stderr, "qilin: %s: %s\n", dump_path.c_str(), wav->error().c_str());
        wav.reset();
        out = nullptr;
    }
    // After a stop, for another run in this process (register_dsound): the
    // device, its buffers and the guest memory they play from were the last
    // one's. Kept, they were mixed on from memory that had been freed. So was
    // what the limiter and the filters held of its sound, which began the new
    // one's. The player's settings stay.
    void forget() {
        if (!over) return;
        object = refs = listener = 0;
        buffers.clear();
        spare_objects.clear();
        spare_3d.clear();
        spare_memory.clear();
        completions.clear();
        notify_events.clear();
        mem = nullptr, mem_size = 0;
        reverb = {};
        pending_i3dl2.reset();
        limiter = {};
        night = {};
        sides = {};
        gain = {};
        peak = 0;
        mixed = clock_floor = 0;
        paused = false;
        quit = over = false;
    }
    ~DirectSound() { stop(); }
};
DirectSound& ds() {
    static DirectSound d;
    return d;
}
using Lock = std::unique_lock<std::mutex>;

// Buffers' own memory kept for reuse (spare_memory) given back to the
// guest's contiguous memory: when an allocation fails, the cache goes first.
void free_spare_samples(DirectSound& d) {
    for (const auto& entry : d.spare_memory) vm().release(entry.second);
    d.spare_memory.clear();
}

// A buffer's own sample memory (CreateSoundBuffer's dwBufferBytes,
// SetBufferData's null data): a spare block of the same page footprint
// reused, else new contiguous memory, the cache freed and the allocation
// tried again if there's no room (a tiny sound mustn't keep a large freed
// block alive, and cached blocks mustn't stop a larger one). Cleared to
// silence when asked. Capacity 0 and address 0 when there's no room.
struct SampleStorage {
    uint32_t address = 0, capacity = 0;
};
SampleStorage allocate_samples(rt::Context& c, uint32_t bytes, bool clear) {
    if (!bytes || bytes > c.mem_size) return {};
    auto& spare = ds().spare_memory;
    SampleStorage storage;
    const auto pages = [](uint32_t size) { return (uint64_t(size) + VirtualMemory::kPage - 1) / VirtualMemory::kPage; };
    if (const auto it = spare.lower_bound(bytes); it != spare.end() && pages(it->first) == pages(bytes)) {
        storage = {it->second, it->first};
        spare.erase(it);
    } else {
        // As MmAllocateContiguousMemory: PAGE_READWRITE.
        storage = {contiguous(bytes, 0, 0xFFFFFFFFu, 0, 4, spare.empty()), bytes};
        if (!storage.address && !spare.empty()) {
            free_spare_samples(ds());
            storage.address = contiguous(bytes, 0, 0xFFFFFFFFu, 0, 4);
        }
    }
    if (!storage.address) return {};
    rt::check(mem(c), storage.address, bytes, 0);
    if (clear) {
        rt::traced(storage.address, bytes);
        std::memset(c.mem + storage.address, 0, bytes);
    }
    return storage;
}

// A page of contiguous memory for the runtime's own guest slots, the
// buffers' memory cache given back first if there's no room.
uint32_t slot_page() {
    DirectSound& d = ds();
    uint32_t page = contiguous(0x1000, 0, kPhysicalLimit - 1, 0x1000, 4, d.spare_memory.empty());
    if (!page && !d.spare_memory.empty()) {
        free_spare_samples(d);
        page = contiguous(0x1000, 0, kPhysicalLimit - 1, 0x1000, 4);
    }
    return page;
}

// Guest memory for object headers, so the game and XACT hold real
// pointers: 64-byte slots carved from pages of contiguous memory, a
// released object's slot used again (the lock held). XACT makes and
// releases a buffer and a stream or two for every sound it plays.
constexpr uint32_t kObjectBytes = 64;
uint32_t guest_object(rt::Context& c) {
    std::vector<uint32_t>& spare = ds().spare_objects;
    if (spare.empty()) {
        const uint32_t page = slot_page();
        if (!page) rt::trap(0, "DirectSound: out of guest memory for objects");
        for (uint32_t at = 0x1000; at >= kObjectBytes; at -= kObjectBytes) spare.push_back(page + at - kObjectBytes);
    }
    const uint32_t a = spare.back();
    spare.pop_back();
    std::memset(c.mem + a, 0, kObjectBytes);
    return a;
}
void free_guest_object(uint32_t a) { ds().spare_objects.push_back(a); }
// 256-byte slots, the same way, for a 3D voice's two blocks (0xA4 + 0x38).
constexpr uint32_t k3dSlotBytes = 0x100, k3dVoiceData = 0xA4;
uint32_t guest_3d_slot(rt::Context& c) {
    std::vector<uint32_t>& spare = ds().spare_3d;
    if (spare.empty()) {
        const uint32_t page = slot_page();
        if (!page) rt::trap(0, "DirectSound: out of guest memory for 3D blocks");
        for (uint32_t at = 0x1000; at >= k3dSlotBytes; at -= k3dSlotBytes) spare.push_back(page + at - k3dSlotBytes);
    }
    const uint32_t a = spare.back();
    spare.pop_back();
    std::memset(c.mem + a, 0, k3dSlotBytes);
    return a;
}

// DirectSound's own 3D (see 3D, below): the library's functions, its
// speaker setting, and the templates its blocks start from.
constexpr uint32_t kCalculate3D = 0x1A61E9, kGetVoiceData = 0x1A5224, kSetFullHrtf5Channel = 0x1A7981, kGetSpeakerConfig = 0x15089F;
constexpr uint32_t kSpeakerConfigOverride = 0x1C1260, kSpeakerConfig = 0x1C125C;
constexpr uint32_t kListenerTemplate = 0x1C0F4C, kI3dl2Template = 0x1C0F18, kBuffer3dTemplate = 0x1C0FB4, kHrtfSourceTemplate = 0x1C0F88;
constexpr uint32_t kListenerI3dl2 = 0x50;  // the I3DL2 listener, from the listener block
void make_3d(rt::Context& c, Buffer& b);
void commit_all_3d(rt::Context& c);

Buffer& buffer(rt::Context& c, uint32_t a, const char* fn) {
    auto it = ds().buffers.find(a);
    if (it == ds().buffers.end()) unmodelled(fn, strf("a buffer the runtime didn't create (%08X)", a));
    (void)c;
    return *it->second;
}

// The most the mix is brought up to the clock in one go: a second.
constexpr uint64_t kMaxCatchUp = audio::kOutputRate;

// The audio clock: 48 kHz frames since DirectSoundCreate, on the host's
// clock (the lock held). Where the mix has fallen more than kMaxCatchUp
// behind it, the process stood still (a sleep, a debugger, the machine
// suspended): the clock lets that time go, as the settings menu's pause
// does, rather than mix all of it at once while holding the lock (a sleep
// of an hour was 170 million frames, with the game frozen until they were
// done, and all but the last 60 ms thrown away). Everything that reads it
// (the mixer, the notifications, the APU counter XACT times itself by)
// sees one clock, and it never goes back.
uint64_t audio_now() {
    DirectSound& d = ds();
    if (!d.object) return 0;
    const auto at = d.paused ? d.paused_at : host::clock::now();
    uint64_t now = uint64_t(std::chrono::duration<double>(at - d.epoch).count() * audio::kOutputRate);
    // (After the end the mix stays where it is, and is no measure.)
    if (!d.paused && !d.over && !host::clock::is_virtual() && now > d.mixed + kMaxCatchUp) {
        const uint64_t lost = now - d.mixed - kMaxCatchUp;
        d.epoch += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(double(lost) / audio::kOutputRate));
        std::printf("qilin_run: sound: the program stood still for %.1f s (a sleep or a debugger); the sound takes up where it was\n",
                    double(lost + kMaxCatchUp) / audio::kOutputRate);
        now = d.mixed + kMaxCatchUp;
    }
    d.clock_floor = std::max(d.clock_floor, now);
    return d.clock_floor;
}

// The APU's global sample counter (NV_PAPU_XGSCNT): 48 kHz frames since the
// APU started, which XACT reads directly as its clock. Here it's the mixer's
// clock, so XACT's timing and the sound it hears stay in step. (Read under
// the lock: the clock's start moves at a pause and after a stall.)
uint32_t apu_global_sample_count() {
    Lock lock_(ds().m);
    return uint32_t(audio_now());
}

// One block of the mix: every voice into the bins (submixes' sources
// first, into their inputs too), the reverb on its bin, the crosstalk canceller's
// inputs to their speakers (the binaural signal as it is: the canceller,
// for speakers, isn't applied), then the speakers to the device: 5.1 as
// they are (front left, right, centre, LFE, back left, right: SDL's
// order too), or folded to stereo (the centre at -3 dB into both, the
// back bins into their sides, the LFE left out) through a peak limiter.
// The bins saturate where the console's do: 24-bit, after the voices and
// after the DSP's effects. The game's mix passes full scale at times (its
// front bins alone reach 1.33 in the attract sequence) and saturates there
// on the console too; the fold, ours, would add to it, and the limiter
// takes that out without changing anything below full scale.
void mix_block(DirectSound& d, uint32_t n) {
    d.bins.clear(n);
    for (auto& [addr, b] : d.buffers)
        if (b->voice.submix()) b->voice.clear_input(n);
    for (auto& [addr, b] : d.buffers)
        if (b->output) b->voice.mix(d.mem, d.mem_size, d.bins, n, &d.buffers.at(b->output)->voice);
    for (auto& [addr, b] : d.buffers)
        if (!b->output) b->voice.mix(d.mem, d.mem_size, d.bins, n);
    audio::saturate(d.bins, 0, audio::kMixBinCount);  // the voice processor's 24-bit mix buffer
    d.reverb.process(d.bins);
    static constexpr uint32_t kXtlkTo[4] = {audio::kFrontLeft, audio::kFrontRight, audio::kBackLeft, audio::kBackRight};
    for (uint32_t k = 0; k < 4; ++k) {
        const float* from = d.bins.bin(audio::kXtlkFrontLeft + k);
        float* to = d.bins.bin(kXtlkTo[k]);
        for (uint32_t i = 0; i < n; ++i) to[i] += from[i];
    }
    audio::saturate(d.bins, 0, 6);  // the DSP's 24-bit outputs
    const float* fl = d.bins.bin(audio::kFrontLeft);
    const float* fr = d.bins.bin(audio::kFrontRight);
    const float* fc = d.bins.bin(audio::kFrontCenter);
    const float* lfe = d.bins.bin(audio::kLowFrequency);
    const float* bl = d.bins.bin(audio::kBackLeft);
    const float* br = d.bins.bin(audio::kBackRight);
    d.stereo.resize(size_t(n) * 2);
    for (uint32_t i = 0; i < n; ++i) {
        d.stereo[2 * i] = fl[i] + fc[i] * 0.70710678f + bl[i];
        d.stereo[2 * i + 1] = fr[i] + fc[i] * 0.70710678f + br[i];
    }
    d.limiter.process(d.stereo.data(), n);
    if (d.wav && !d.wav->write(d.stereo.data(), n)) {
        std::fprintf(stderr, "qilin: %s: %s; capture stopped, playback continues\n", d.dump_path.c_str(), d.wav->error().c_str());
        d.wav.reset();
    }
    for (float x : d.stereo) d.peak = std::max(d.peak, std::fabs(x));
    // The settings' volume ramps to a new level (OutputGain): a slider's
    // steps, muting in the background and the menu's pause each clicked.
    if (d.out && d.out->channels() == 6) {
        d.speakers.resize(size_t(n) * 6);
        for (uint32_t i = 0; i < n; ++i) {
            float* o = &d.speakers[size_t(i) * 6];
            o[0] = fl[i], o[1] = fr[i], o[2] = fc[i], o[3] = lfe[i], o[4] = bl[i], o[5] = br[i];
        }
        d.sides.process(d.speakers.data(), d.stereo.data(), n, 6, d.mono, d.balance);
        d.night.process(d.speakers.data(), n, 6, d.night_mode);
        d.gain.process(d.speakers.data(), n, 6, d.volume);
        d.out->push(d.speakers.data(), n, 6);
    } else if (d.out) {
        d.sides.process(d.stereo.data(), d.stereo.data(), n, 2, d.mono, d.balance);
        d.night.process(d.stereo.data(), n, 2, d.night_mode);
        d.gain.process(d.stereo.data(), n, 2, d.volume);
        d.out->push(d.stereo.data(), n, 2);
    }
}

// The cursor moved, or the voice started or stopped, between mix blocks
// (Play, Stop, SetCurrentPosition, SetBufferData; the lock held): the next
// block judges its notifications from here. Without it a Stop fired every
// offset past the stop point, a jump every offset between the old and the
// new cursor, and the block after a Play none at all. A stop signals
// DSBPN_OFFSETSTOP, as the original's does, and no offset on the way.
// A notification's event to signal from a guest thread (deliver), with its
// own reference: the buffer may drop its notifications (and the game close
// the handle) before then. The DirectSound lock held (it's taken before the
// scheduler's, as everywhere).
void queue_notify(uint32_t event) {
    sched::add_reference(event);
    ds().notify_events.push_back(event);
}

// A buffer's notifications given up (replaced, or the buffer gone): the
// events' references back.
void drop_notifies(Buffer& b) {
    for (const Buffer::Notify& note : b.notifies) sched::dereference_object(note.event);
    b.notifies.clear();
}

void notify_moved(Buffer& b) {
    if (b.notifies.empty()) return;
    const bool on = b.voice.playing();
    if (b.notify_playing && !on)
        for (const Buffer::Notify& note : b.notifies)
            if (note.offset == kNotifyStop) queue_notify(note.event);
    b.notify_pos = b.voice.position_bytes();
    b.notify_playing = on;
}

// Brings the mix up to now (the lock held).
void catch_up_locked() {
    DirectSound& d = ds();
    if (!d.object || d.over) return;
    const uint64_t target = audio_now();
    if (d.out && target > d.mixed) d.out->prepare_catch_up(target - d.mixed);
    while (d.mixed < target) {
        const uint32_t n = uint32_t(std::min<uint64_t>(target - d.mixed, 256));
        mix_block(d, n);
        for (auto& [addr, b] : d.buffers) {
            if (!b->notifies.empty()) {
                // The cursor's travel over this block: from notify_pos to
                // where it is now (where it stopped, if it did), around the
                // loop if it wrapped: from there to the loop's end and from
                // the loop's start on. Offsets outside what it went over
                // (past a play region's end, outside the loop) don't pass.
                const bool on = b->voice.playing();
                const uint32_t prev = b->notify_pos, pos = b->voice.position_bytes();
                if (b->notify_playing) {
                    const audio::Voice::Span loop = b->voice.loop_bytes();
                    for (const Buffer::Notify& note : b->notifies) {
                        const bool passed = note.offset == kNotifyStop ? !on : notification_passed(note.offset, prev, pos, loop.start, loop.end);
                        if (passed) queue_notify(note.event);
                    }
                }
                b->notify_pos = pos;
                b->notify_playing = on;
            }
            if (!b->stream) continue;
            for (const audio::Voice::Done& done : b->voice.take_completed()) d.completions.push_back({addr, done.id, done.bytes, kPacketSuccess});
            if (b->hold_after_release && !b->voice.playing()) b->hold_after_release = false, b->held = true;
            if (b->flush_after_release && !b->voice.playing()) {
                b->flush_after_release = false;
                for (const audio::Voice::Done& done : b->voice.flush()) d.completions.push_back({addr, done.id, done.bytes, kPacketFlushed});
            }
        }
        d.mixed += n;
    }
}
void catch_up(rt::Context&) { catch_up_locked(); }

// The mixer's own thread: it keeps the mix (and the device's queue) up to
// the clock between the game's DirectSound calls, above the game's threads'
// priority (platform::raise_mixer_priority says why).
void mixer_thread() {
    if (!platform::raise_mixer_priority()) std::printf("qilin_run: sound: the mixer's thread stays at the usual priority\n");
    DirectSound& d = ds();
    Lock l(d.m);
    while (!d.quit) {
        catch_up_locked();
        // The device's upkeep (a retry, a device unplugged or back) without
        // the lock: opening a device takes as long as the system's sound
        // service does, and every DirectSound call of the game waited for it.
        if (d.out) {
            l.unlock();
            d.out->maintain();
            l.lock();
            if (d.quit) break;
        }
        d.wake.wait_for(l, std::chrono::milliseconds(4));
    }
}

// Reports finished packets, as the console's DPC does: the completed size
// and status into the packet's words, its event signalled, the stream's
// callback called (pStreamContext, pPacketContext, dwStatus). Only below
// DISPATCH_LEVEL, as a DPC would wait for the level to drop.
void deliver(rt::Context& c) {
    struct Call {
        uint32_t event, callback, context, packet_context, status;
    };
    std::vector<Call> calls;
    std::vector<uint32_t> events;
    {
        Lock l(ds().m);
        DirectSound& d = ds();
        if (d.completions.empty() && d.notify_events.empty()) return;
        if (rt::ld8(mem(c), c.fs_base + 0x24, 0) >= 2) return;  // the KPCR's Irql
        events.swap(d.notify_events);
        std::vector<Completion> now;
        now.swap(d.completions);
        for (const Completion& k : now) {
            auto it = d.buffers.find(k.stream);
            if (it == d.buffers.end()) continue;
            Buffer& b = *it->second;
            auto p = b.packets.find(k.id);
            if (p == b.packets.end()) continue;
            const Buffer::Packet pk = p->second;
            b.packets.erase(p);
            if (pk.completed_size) st(c, pk.completed_size, k.bytes);
            if (pk.status) st(c, pk.status, k.status);
            calls.push_back({pk.event, b.callback, b.context, pk.context, k.status});
            if (!b.refs && b.packets.empty()) {
                if (b.block3d) d.spare_3d.push_back(b.block3d);
                drop_notifies(b);
                d.buffers.erase(it);
                free_guest_object(k.stream);
            }
        }
    }
    // Outside the lock: the event can switch threads, the callback is guest code.
    // Each event's reference (queue_notify's, the packet's) back once it's set.
    for (uint32_t e : events) sched::set_event(e, 0), sched::dereference_object(e);  // (no boost: as before; this build's increment unread)
    for (const Call& k : calls) {
        if (k.event) sched::set_event(k.event, 0), sched::dereference_object(k.event);  // as KeSetEvent: what waits on it wakes
        if (k.callback) call_guest(c, k.callback, {k.context, k.packet_context, k.status});
    }
}

// ---------------------------------------------------------------- formats
// WAVEFORMATEX: wFormatTag, nChannels, nSamplesPerSec, nAvgBytesPerSec,
// nBlockAlign, wBitsPerSample, cbSize. The voice's block follows from the
// tag, channels and sample size (a frame of PCM; 36 bytes a channel of Xbox
// ADPCM, whose decoder is 4-bit whatever wBitsPerSample says), which is what
// the APU's voice format is set from. nBlockAlign and nAvgBytesPerSec aren't
// read, so a header with them wrong isn't refused (refusing it would
// silence the sound with nothing said). A format the runtime can't play
// stops it, named.
audio::Format read_format(rt::Context& c, uint32_t wfx, const char* fn) {
    if (!wfx) unmodelled(fn, "no format (a null WAVEFORMATEX)");
    audio::Format f;
    const uint32_t tag = ld16(c, wfx), channels = ld16(c, wfx + 2), bits = ld16(c, wfx + 14);
    f.rate = ld(c, wfx + 4);
    f.channels = channels;
    if (channels < 1 || channels > 2) unmodelled(fn, strf("%u channels", channels));
    if (!f.rate) unmodelled(fn, "a format of 0 samples a second");
    if (tag == 1 && (bits == 8 || bits == 16)) {
        f.codec = audio::Format::Codec::Pcm;
        f.bits = bits;
    } else if (tag == 0x69) {
        f.codec = audio::Format::Codec::XboxAdpcm;
        f.bits = 4;
    } else {
        unmodelled(fn, strf("wave format tag %#x with %u bits", tag, bits));
    }
    return f;
}

// A new voice's headroom, as the original's settings start it (0x1C8249):
// none for a submix or effects-input buffer (flags 0x182000) or a 3D
// voice (0x200010), else 6 dB.
int32_t default_headroom(uint32_t flags) { return (flags & 0x182000) || (flags & 0x200010) ? 0 : 600; }

// DSMIXBINS: dwMixBinCount, lpMixBinVolumePairs ({dwMixBin, lVolume} each).
std::vector<audio::MixBinVolume> read_mix_bins(rt::Context& c, uint32_t p) {
    std::vector<audio::MixBinVolume> v;
    if (!p) return v;
    const uint32_t n = ld(c, p), pairs = ld(c, p + 4);
    for (uint32_t i = 0; i < n && i < 32; ++i) {
        const uint32_t bin = ld(c, pairs + 8 * i);
        v.push_back({bin, int32_t(ld(c, pairs + 8 * i + 4))});
        if (bin >= audio::kFxSend0) notice_once(strf("effect send %u (the effects image has only the I3DL2 reverb and the crosstalk canceller)", bin));
        if (bin >= audio::kMixBinCount) unmodelled("DirectSound", strf("mix bin %u", bin));
    }
    return v;
}

// ---------------------------------------------------------------- DirectSound
// HRESULT DirectSoundCreate(LPGUID, LPDIRECTSOUND*, LPUNKNOWN): the one
// device; a second create returns it with another reference, as on the Xbox.
void direct_sound_create(rt::Context& c) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (!d.object) {
        // The listener's 3D block and the I3DL2 listener's, as DirectSound's
        // set-up makes them (0x1A6452), and the speaker setting the 3D
        // calculator reads (0x1A6491: the override at 0x1C1260 if it holds
        // one, else XAudioGetSpeakerConfig's, kept at 0x1C125C).
        const uint32_t lis = guest_3d_slot(c);
        st(c, lis, 0x3F);
        for (uint32_t k = 0; k < 15; ++k) st(c, lis + 8 + 4 * k, ld(c, kListenerTemplate + 4 * k));
        st(c, lis + kListenerI3dl2, 0xFFF);
        for (uint32_t k = 0; k < 12; ++k) st(c, lis + kListenerI3dl2 + 4 + 4 * k, ld(c, kI3dl2Template + 4 * k));
        d.listener = lis;
        uint32_t speakers = ld(c, kSpeakerConfigOverride);
        if ((speakers & 0xFFFF) > 2 || (speakers & 0xFFFC0000u)) {
            lock_.unlock();  // guest code
            const uint32_t saved[4] = {c.eax, c.ecx, c.edx, c.ebx};
            call_guest(c, kGetSpeakerConfig, {});
            speakers = c.eax;
            c.eax = saved[0], c.ecx = saved[1], c.edx = saved[2], c.ebx = saved[3];
            lock_.lock();
        }
        st(c, kSpeakerConfig, speakers);
        d.object = guest_object(c);
        d.epoch = host::clock::now();
        if (d.out) d.out->prime();
        d.mem = c.mem, d.mem_size = c.mem_size;
        // With virtual time the mix is brought up to the clock only from the
        // game's own threads (pump_audio, the calls), so completions come at
        // the same points every run.
        if (!host::clock::is_virtual()) d.mixer = host::needed_thread(mixer_thread);
        if (!d.dump_path.empty()) {
            d.wav = std::make_unique<audio::WavWriter>(d.dump_path);
            if (!d.wav->ok()) {
                std::fprintf(stderr, "qilin: %s: %s\n", d.dump_path.c_str(), d.wav->error().c_str());
                d.wav.reset();
            }
        }
        std::printf("qilin_run: DirectSound: %u Hz software mix %s, to %s%s%s\n", audio::kOutputRate,
                    host::clock::is_virtual() ? "on guest threads" : "on its own thread",
                    // (No device, muted or headless: "to stereo" read as if it played.)
                    !d.out ? "no sound device (muted)" : d.out->channels() == 6 ? "5.1" : "stereo",
                    d.wav ? ", written to " : "", d.wav ? (d.dump_path + " (stereo)").c_str() : "");
    }
    ++d.refs;
    st(c, arg(c, 1), d.object);
    ret(c, kDsOk, 12);
}

// ULONG IDirectSound_AddRef(LPDIRECTSOUND): another reference to the one device.
void ds_add_ref(rt::Context& c) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (!d.object || arg(c, 0) != d.object) unmodelled("IDirectSound_AddRef", strf("an object that isn't the device (%08X)", arg(c, 0)));
    ret(c, ++d.refs, 4);
}

void ds_release(rt::Context& c) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (arg(c, 0) != d.object || d.refs == 0) unmodelled("IDirectSound_Release", "releasing an object that isn't the device");
    --d.refs;  // the device stays: freeing it isn't modelled, and a title creates it once
    ret(c, d.refs, 4);
}

// HRESULT IDirectSound_SetMixBinHeadroom(LPDIRECTSOUND, DWORD dwMixBin, DWORD dwHeadroom):
// the bin's headroom (its attenuation before the speakers), recorded.
void set_mix_bin_headroom(rt::Context& c) {
    Lock lock_(ds().m);
    if (arg(c, 2)) notice_once(strf("mix bin headroom (%u on bin %u)", arg(c, 2), arg(c, 1)));
    ret(c, kDsOk, 12);
}

// HRESULT IDirectSound_CreateSoundBuffer(LPDIRECTSOUND, LPCDSBUFFERDESC, LPDIRECTSOUNDBUFFER*, LPUNKNOWN)
// DSBUFFERDESC: dwSize, dwFlags, dwBufferBytes, lpwfxFormat, lpMixBins, dwInputMixBin.
void create_sound_buffer(rt::Context& c) {
    Lock lock_(ds().m);
    const uint32_t desc = arg(c, 1), out = arg(c, 2);
    const uint32_t flags = ld(c, desc + 4), bytes = ld(c, desc + 8), wfx = ld(c, desc + 12), bins = ld(c, desc + 16);
    if (flags & 0x80000) unmodelled("IDirectSound_CreateSoundBuffer", "an effects input buffer (DSBCAPS_FXIN)");
    auto b = std::make_unique<Buffer>();
    b->flags = flags;
    const auto format = wfx ? std::optional(read_format(c, wfx, "IDirectSound_CreateSoundBuffer")) : std::nullopt;
    if (flags & 0x2000) {  // DSBCAPS_MIXIN: a submix destination, with the format's channels
        b->voice.make_submix(format ? format->channels : 1);
    } else if (format) {
        b->voice.set_format(*format);
    }
    b->voice.mix_bins = read_mix_bins(c, bins);
    b->voice.mix_bins_explicit = bins != 0;
    b->voice.headroom = default_headroom(flags);
    if (bytes) {
        // A buffer with its own memory: DirectSound allocates it (silence,
        // as the library's zeroed pool), and Lock hands out pointers into it.
        if (flags & 0x2000) unmodelled("IDirectSound_CreateSoundBuffer", "a submix buffer with its own memory");
        if (!wfx) unmodelled("IDirectSound_CreateSoundBuffer", "a buffer with its own memory and no format");
        // With no room, E_OUTOFMEMORY and no buffer, as the library's.
        const SampleStorage storage = allocate_samples(c, bytes, true);
        if (!storage.address) {
            st(c, out, 0);
            return ret(c, kDsOutOfMemory, 16);
        }
        b->own = storage.address, b->own_bytes = storage.capacity;
        b->voice.set_data(storage.address, bytes);
    }
    make_3d(c, *b);
    const uint32_t obj = guest_object(c);
    ds().buffers[obj] = std::move(b);
    st(c, out, obj);
    ret(c, kDsOk, 16);
}

void buffer_release(rt::Context& c) {
    Lock lock_(ds().m);
    const uint32_t a = arg(c, 0);
    Buffer& b = buffer(c, a, "IDirectSoundBuffer_Release");
    const uint32_t refs = --b.refs;
    if (refs == 0) {
        catch_up(c);
        for (auto& [addr, other] : ds().buffers) {
            if (other->output != a) continue;
            // A stream the game has released already, kept only until its flushed packets are reported
            // (stream_release, at a raised IRQL), plays nothing more: it lets go of the submix.
            if (other->refs == 0 && other->stream && !other->voice.playing()) other->output = 0;
            else unmodelled("IDirectSoundBuffer_Release", "releasing a submix buffer other buffers still feed");
        }
        if (b.block3d) ds().spare_3d.push_back(b.block3d);
        if (b.own) ds().spare_memory.emplace(b.own_bytes, b.own);
        drop_notifies(b);
        ds().buffers.erase(a);
        free_guest_object(a);
    }
    ret(c, refs, 4);
}

// ULONG IDirectSoundBuffer_AddRef(LPDIRECTSOUNDBUFFER)
void buffer_add_ref(rt::Context& c) {
    Lock lock_(ds().m);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_AddRef");
    ret(c, ++b.refs, 4);
}

// HRESULT IDirectSoundBuffer_SetBufferData(LPDIRECTSOUNDBUFFER, LPVOID pvBufferData, DWORD dwBufferBytes):
// the voice stopped and given the data. Null data with a size is memory
// DirectSound allocates (cleared here: newer libraries leave it
// uninitialised, so silence is as good as anything); E_OUTOFMEMORY and no
// data if there's no room. The buffer's own memory, from CreateSoundBuffer
// or an earlier null SetBufferData, goes back to the cache once other data
// replaces it.
void set_buffer_data(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_SetBufferData");
    if (b.voice.submix()) unmodelled("IDirectSoundBuffer_SetBufferData", "sample data for a submix buffer");
    b.voice.stop();
    notify_moved(b);
    b.synchronized_loop.reset();
    uint32_t data = arg(c, 1);
    const uint32_t bytes = arg(c, 2);
    // The buffer's own block goes back to the cache only when the new data
    // is elsewhere: data inside it (a Lock pointer, or its start with more
    // bytes) still reads it, and the cache would hand it out, zeroed, to the
    // next buffer.
    if (b.own && (data < b.own || data - b.own >= b.own_bytes)) {
        ds().spare_memory.emplace(b.own_bytes, b.own);
        b.own = b.own_bytes = 0;
    }
    if (!data && bytes) {
        const SampleStorage storage = allocate_samples(c, bytes, true);
        if (!storage.address) {
            b.voice.set_data(0, 0);
            return ret(c, kDsOutOfMemory, 12);
        }
        data = b.own = storage.address;
        b.own_bytes = storage.capacity;
    }
    b.voice.set_data(data, bytes);
    ret(c, kDsOk, 12);
}

// HRESULT IDirectSoundBuffer_SetFormat(LPDIRECTSOUNDBUFFER, LPCWAVEFORMATEX)
void set_format(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_SetFormat");
    if (b.voice.submix()) unmodelled("IDirectSoundBuffer_SetFormat", "a submix buffer's format");
    b.voice.set_format(read_format(c, arg(c, 1), "IDirectSoundBuffer_SetFormat"));
    ret(c, kDsOk, 8);
}

// A 3D voice's volumes and pitch, as the original computes them from its
// 3D voice data (CMcpxVoiceClient's volume calculation, 0x1CBDC1): with
// d[k] the dword at 4·k, a base of d1 + d2; the crosstalk front bins
// d7 + d5 + d3 more, the crosstalk back bins d7 + d4, the centre d7 + d6 +
// d3, the I3DL2 send d8; each sum held to -10000..0 and added to the bin's
// volume. The pitch takes d9 (Doppler).
void apply_3d(Buffer& b) {
    audio::Voice3d& v = b.voice.three_d;
    v.active = b.use_3d && b.has_3d;
    const auto& d = b.d3;
    auto clamp = [](int64_t x) { return int32_t(std::clamp<int64_t>(x, audio::kVolumeMin, 0)); };
    auto s = [&](uint32_t k) { return int64_t(int32_t(d[k])); };
    const int32_t base = clamp(s(1) + s(2));
    for (uint32_t bin = 0; bin < audio::kMixBinCount; ++bin) v.bin_offset[bin] = base;
    v.bin_offset[audio::kXtlkFrontLeft] = v.bin_offset[audio::kXtlkFrontRight] = clamp(s(7) + s(5) + s(3) + base);
    v.bin_offset[audio::kXtlkBackLeft] = v.bin_offset[audio::kXtlkBackRight] = clamp(s(7) + s(4) + base);
    v.bin_offset[audio::kFrontCenter] = clamp(s(7) + s(6) + s(3) + base);
    v.bin_offset[audio::kI3dl2] = clamp(s(8) + base);
    v.pitch_offset = int32_t(d[9]);
}

#define BUFFER_SETTER(name, bytes, ...)                 \
    void name(rt::Context& c) {                         \
        Lock lock_(ds().m);                             \
        catch_up(c);                                    \
        Buffer& b = buffer(c, arg(c, 0), #name);        \
        (void)b;                                        \
        __VA_ARGS__;                                    \
        ret(c, kDsOk, bytes);                           \
    }

BUFFER_SETTER(set_volume, 8, b.voice.volume = std::clamp(int32_t(arg(c, 1)), audio::kVolumeMin, 0))
BUFFER_SETTER(set_pitch, 8, b.voice.pitch = int32_t(arg(c, 1)))
BUFFER_SETTER(set_headroom, 8, b.voice.headroom = std::clamp(int32_t(arg(c, 1)), 0, 10000))
// An explicit empty list (a DSMIXBINS of count 0) plays to no outputs; null
// is the default, the front left and right.
BUFFER_SETTER(set_mix_bins, 8, {
    const uint32_t bins = arg(c, 1);
    b.voice.mix_bins = read_mix_bins(c, bins);
    b.voice.mix_bins_explicit = bins != 0;
})
// SetMixBinVolumes changes the volumes of bins the voice already feeds. A
// voice on the default bins (none given) feeds the front left and right:
// those are made its list first, or their volumes were dropped and the
// sound played on at full level.
BUFFER_SETTER(set_mix_bin_volumes, 8, {
    if (b.voice.mix_bins.empty() && !b.voice.mix_bins_explicit) {
        b.voice.mix_bins = {{audio::kFrontLeft, 0}, {audio::kFrontRight, 0}};
        b.voice.mix_bins_explicit = true;
    }
    for (const audio::MixBinVolume& v : read_mix_bins(c, arg(c, 1)))
        for (audio::MixBinVolume& m : b.voice.mix_bins)
            if (m.bin == v.bin) m.volume = v.volume;
})
BUFFER_SETTER(set_lfo, 8, notice_once("LFOs (pitch and amplitude modulation)"))
// DSENVELOPEDESC: dwEG (1 amplitude, 2 the multi envelope: pitch and
// filter), dwMode, dwDelay, dwAttack, dwHold, dwDecay, dwRelease,
// dwSustain, lPitchScale, lFilterCutOff.
BUFFER_SETTER(set_eg, 8, {
    const uint32_t p = arg(c, 1);
    if (ld(c, p) != 1) {
        notice_once("the multi envelope (pitch and filter modulation)");
    } else {
        audio::Envelope e;
        e.mode = ld(c, p + 4), e.delay = ld(c, p + 8) & 0xFFF, e.attack = ld(c, p + 12) & 0xFFF, e.hold = ld(c, p + 16) & 0xFFF;
        e.decay = ld(c, p + 20) & 0xFFF, e.release = ld(c, p + 24) & 0xFFF, e.sustain = ld(c, p + 28) & 0xFF;
        if (e.mode > 3) unmodelled("SetEG", strf("envelope mode %u", e.mode));
        b.voice.set_envelope(e);
    }
})
// DSFILTERDESC: dwMode, dwQCoefficient, adwCoefficients[4].
BUFFER_SETTER(set_filter, 8, {
    const uint32_t p = arg(c, 1);
    audio::Filter f;
    f.mode = ld(c, p), f.q = ld(c, p + 4);
    for (uint32_t k = 0; k < 4; ++k) f.coefficients[k] = ld(c, p + 8 + 4 * k);
    if (f.mode > 3) unmodelled("SetFilter", strf("filter mode %u", f.mode));
    b.voice.set_filter(f);
})
BUFFER_SETTER(use_3d_voice_data, 8, {
    b.use_3d = arg(c, 1) != 0;
    apply_3d(b);
})
BUFFER_SETTER(set_loop_region, 12, b.voice.set_loop_region(arg(c, 1), arg(c, 2)))
BUFFER_SETTER(set_play_region, 12, b.voice.set_play_region(arg(c, 1), arg(c, 2)))
BUFFER_SETTER(set_current_position, 8, {
    b.voice.set_position(arg(c, 1));
    notify_moved(b);
})
BUFFER_SETTER(stop, 4, {
    b.synchronized_loop.reset();
    if (b.voice.submix()) b.submix_played = false;
    else b.voice.stop();
    notify_moved(b);
})

// ---------------------------------------------------------------- 3D
// DirectSound's own 3D, as this build's library does it. The game sets a
// 3D voice's position, velocity, distances and rolloff curve, and the
// listener's parameters; at a commit the library runs its 3D calculator
// (CDirectSound3DCalculator_Calculate3D 0x1A61E9, then _GetVoiceData
// 0x1A5224) over its own blocks and programs the voice from the voice data
// it gives (CMcpxVoiceClient_Commit3dSettings, 0x1AB2AA, then 0x1AB0A2).
// Here the blocks are kept in guest memory in the library's layout, the
// calculator runs lifted, and the voice data is applied natively:
// - the listener (the DirectSound object's +0x30): dirty flags, a second
//   flags word, DS3DLISTENER's fields from +8 (position, velocity, front,
//   top, the distance, rolloff and Doppler factors), the calculator's own
//   after; the I3DL2 listener at +0x50 from it (the object's +0x80): dirty
//   flags (0xFFF), DSI3DL2LISTENER from +4. Both start as the library's
//   templates make them (0x1C0F4C, 0x1C0F18; DirectSound's set-up 0x1A6452).
// - a 3D voice's block (0xA4 bytes, its settings' +0xB4): dirty flags,
//   DS3DBUFFER's fields from +8 (position +8, velocity +0x14, cone, minimum
//   and maximum distance +0x38/+0x3C, mode +0x40), the voice's distance,
//   rolloff and Doppler factors (+0x44-0x4C), the rolloff curve (+0x50,
//   +0x54), the calculator's results, the HRTF source's state (+0x7C);
//   templates 0x1C0FB4 and 0x1C0F88, every field dirty (0x1A65D0).
// - its voice data (0x38 bytes, its settings' +0xB8): a DS3DVOICEDATA,
//   applied as Set3DVoiceData applies one (below), then its flags cleared.
// The setters write these as the library's do (CDirectSoundVoice_SetPosition
// 0x1A5A85 and its neighbours) and commit the voice unless deferred; the
// device's CommitDeferredSettings (0x1A64F4) runs the listener's part, every
// 3D voice's, and clears the listener's flags.
// (The library's addresses and templates: under 3D, below.)
// The head-related filter (0x1AAA54): the lookup (0x1AA036: azimuth,
// elevation, full table or not, two coefficient pointers out), the full
// table with speaker setting 2 or bit 16 (0x1C125C), a disabled voice
// (DS3DMODE_DISABLE) the coefficients at 0x1C110C on both ears, and the
// delay the first table's byte 31 at azimuths from 0.0 (0x20B87C) on, else
// the second's negated.
constexpr uint32_t kHrtfLookup = 0x1AA036, kHrtfNone = 0x1C110C, kHrtfAzimuthSplit = 0x20B87C;

struct Hrtf {
    uint8_t taps[2][31] = {};
    int32_t itd = 0;
};
Hrtf hrtf_of(rt::Context& c, uint32_t azimuth, uint32_t elevation, bool disabled) {
    uint32_t left = kHrtfNone, right = kHrtfNone;
    if (!disabled) {
        const uint32_t mode = ld(c, kSpeakerConfig);
        const uint32_t full = ((mode & 0xFFFF) == 2 || (mode & 0x10000)) ? 1 : 0;
        const uint32_t esp = c.esp;
        c.esp -= 16;  // the two coefficient pointers it returns, on the guest's stack
        const uint32_t out = c.esp;
        const uint32_t saved[4] = {c.eax, c.ecx, c.edx, c.ebx};
        call_guest(c, kHrtfLookup, {azimuth, elevation, full, out});
        c.eax = saved[0], c.ecx = saved[1], c.edx = saved[2], c.ebx = saved[3];
        left = ld(c, out), right = ld(c, out + 4);
        c.esp = esp;
    }
    Hrtf h;
    for (uint32_t k = 0; k < 31; ++k) {
        h.taps[0][k] = rt::ld8(mem(c), left + k, 0);
        h.taps[1][k] = rt::ld8(mem(c), right + k, 0);
    }
    const float split = std::bit_cast<float>(ld(c, kHrtfAzimuthSplit));
    h.itd = std::bit_cast<float>(azimuth) >= split ? int32_t(rt::ld8(mem(c), left + 31, 0)) : -int32_t(rt::ld8(mem(c), right + 31, 0));
    return h;
}

// A DS3DVOICEDATA at p for the buffer at a, as the original takes one
// (CDirectSoundVoice_Set3DVoiceData; this build's programs a 3D voice the
// same way, 0x1AB0A2): the flags, then each field the flags name (bit 0 d1;
// 1 d2; 2 d3, d4; 3 d5, d6; 4 d7, d8; 5 d9; 6 the head-related filter's two
// angles; 7 the 3D filter's coefficients). The head-related filter comes
// from the original's lookup, called before the mixer's lock is taken.
// From a commit (block: the voice's 3D block it ran for) the buffer may have
// been released by another of the game's threads while the calculator ran,
// as guest code, without the lock, and its block handed to another buffer
// since: then the data is for nothing and is dropped. (It stopped the runtime
// as "a buffer the runtime didn't create".)
void apply_voice_data(rt::Context& c, uint32_t a, uint32_t p, bool disabled, const char* fn, uint32_t block = 0) {
    const uint32_t flags = ld(c, p);
    std::optional<Hrtf> hrtf;
    if (flags & 0x40) hrtf = hrtf_of(c, ld(c, p + 0x28), ld(c, p + 0x2C), disabled);
    Lock lock_(ds().m);
    catch_up(c);
    if (block) {
        const auto it = ds().buffers.find(a);
        if (it == ds().buffers.end() || it->second->block3d != block) return;
    }
    Buffer& b = buffer(c, a, fn);
    if (flags & 0xFF) {
        static constexpr uint8_t kFirst[8] = {1, 2, 3, 5, 7, 9, 10, 12}, kCount[8] = {1, 1, 2, 2, 2, 1, 2, 2};
        for (uint32_t bit = 0; bit < 8; ++bit)
            if (flags & (1u << bit))
                for (uint32_t k = 0; k < kCount[bit]; ++k) b.d3[kFirst[bit] + k] = ld(c, p + 4 * (kFirst[bit] + k));
        b.d3[0] = flags;
        b.has_3d = true;
    }
    // The I3DL2 filters' coefficients: the voice's FCB from here on, as the
    // original's SetFilter takes them from the 3D data (+0x30 bits 15:0,
    // +0x34 bits 31:16).
    if (flags & 0x80) {
        b.voice.three_d.fcb = b.d3[13] << 16 | (b.d3[12] & 0xFFFF);
        b.voice.three_d.fcb_set = true;
    }
    if (hrtf) {
        audio::Voice3d& v = b.voice.three_d;
        std::memcpy(v.taps, hrtf->taps, sizeof hrtf->taps);
        v.itd = hrtf->itd;
        v.hrtf = true;
    }
    apply_3d(b);
}

// HRESULT Set3DVoiceData(LPDIRECTSOUNDBUFFER, LPCDS3DVOICEDATA): 3D voice
// data the game computed itself (a title running the calculator its own
// way); this game uses DirectSound's (above) and doesn't call it.
void set_3d_voice_data(rt::Context& c) {
    apply_voice_data(c, arg(c, 0), arg(c, 1), false, "Set3DVoiceData");
    ret(c, kDsOk, 8);
}

// A 3D voice's blocks, made as the library makes them (above), for a
// DSBCAPS_CTRL3D buffer or stream; the voice applies its voice data.
void make_3d(rt::Context& c, Buffer& b) {
    if (!(b.flags & 0x10)) return;
    const uint32_t blk = guest_3d_slot(c);
    for (uint32_t k = 0; k < 18; ++k) st(c, blk + 8 + 4 * k, ld(c, kBuffer3dTemplate + 4 * k));
    for (uint32_t k = 0; k < 9; ++k) st(c, blk + 0x80 + 4 * k, ld(c, kHrtfSourceTemplate + 4 * k));
    st(c, blk, 0x7FF0000);
    st(c, blk + 0x7C, 0x7F0000);
    b.block3d = blk;
    b.use_3d = true;
}

// Commits a 3D voice: the calculator over the listener and its block, its
// voice data applied. Guest code runs: not under the mixer's lock.
void commit_3d(rt::Context& c, uint32_t a, uint32_t blk) {
    const uint32_t lis = ds().listener, data = blk + k3dVoiceData;
    if (!ld(c, 0x1C1914)) unmodelled("CommitDeferredSettings", "3D before the game chose an HRTF table (DirectSoundUseFullHRTF)");
    const uint32_t saved[4] = {c.eax, c.ecx, c.edx, c.ebx};
    call_guest(c, kCalculate3D, {lis, blk});
    call_guest(c, kGetVoiceData, {lis, blk, lis + kListenerI3dl2, blk + 0x7C, data});
    c.eax = saved[0], c.ecx = saved[1], c.edx = saved[2], c.ebx = saved[3];
    st(c, blk, 0);
    st(c, blk + 0x7C, 0);
    apply_voice_data(c, a, data, ld(c, blk + 0x40) == 2, "CommitDeferredSettings", blk);
    st(c, data, 0);
}

// The device's commit: the listener's part, every 3D voice, the listener's
// and the I3DL2 listener's flags cleared.
void commit_all_3d(rt::Context& c) {
    const uint32_t lis = ds().listener;
    if (!lis) return;
    std::vector<std::pair<uint32_t, uint32_t>> voices;
    {
        Lock lock_(ds().m);
        for (const auto& [addr, b] : ds().buffers)
            if (b->block3d) voices.emplace_back(addr, b->block3d);
    }
    if (ld(c, 0x1C1914)) {
        const uint32_t saved[4] = {c.eax, c.ecx, c.edx, c.ebx};
        call_guest(c, kCalculate3D, {lis, 0});
        c.eax = saved[0], c.ecx = saved[1], c.edx = saved[2], c.ebx = saved[3];
    }
    for (const auto& [a, blk] : voices) commit_3d(c, a, blk);
    st(c, lis, 0);
    st(c, lis + kListenerI3dl2, 0);
}

// HRESULT IDirectSoundBuffer_SetFrequency(LPDIRECTSOUNDBUFFER, DWORD dwFrequency):
// the pitch for that rate (XAudioCalculatePitch), 0 the format's own.
BUFFER_SETTER(set_frequency, 8, {
    const uint32_t f = arg(c, 1);
    b.voice.pitch = audio::pitch_for_rate(f ? f : b.voice.format().rate);
})

// HRESULT IDirectSoundBuffer_GetCurrentPosition(LPDIRECTSOUNDBUFFER, LPDWORD pdwPlayCursor, LPDWORD pdwWriteCursor):
// the play cursor where the voice is; the write cursor with it (the APU
// reads the data as it plays, so writing is safe anywhere after it).
void get_current_position(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_GetCurrentPosition");
    const uint32_t pos = b.voice.position_bytes();
    if (arg(c, 1)) st(c, arg(c, 1), pos);
    if (arg(c, 2)) st(c, arg(c, 2), pos);
    ret(c, kDsOk, 12);
}

// HRESULT IDirectSoundBuffer_Lock(LPDIRECTSOUNDBUFFER, DWORD dwOffset, DWORD dwBytes,
//     LPVOID* ppvAudioPtr1, LPDWORD pdwAudioBytes1, LPVOID* ppvAudioPtr2, LPDWORD pdwAudioBytes2, DWORD dwFlags):
// the buffer's data is guest memory (the game's, SetBufferData, or its own,
// from CreateSoundBuffer's dwBufferBytes), so a lock is
// pointers into it, wrapping at its end: DSBLOCK_FROMWRITECURSOR (1) from
// the play position, DSBLOCK_ENTIREBUFFER (2) all of it.
void lock_buffer(rt::Context& c) {
    const char* fn = "IDirectSoundBuffer_Lock";
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), fn);
    const uint32_t size = b.voice.data_bytes(), flags = arg(c, 7);
    if (!size) unmodelled(fn, "locking a buffer without data");
    uint32_t offset = arg(c, 1), bytes = arg(c, 2);
    if (flags & 1) offset = b.voice.position_bytes();
    if (flags & 2) offset = 0, bytes = size;
    offset %= size;
    bytes = std::min(bytes, size);
    const uint32_t first = std::min(bytes, size - offset);
    st(c, arg(c, 3), b.voice.data_address() + offset);
    st(c, arg(c, 4), first);
    if (arg(c, 5)) st(c, arg(c, 5), bytes > first ? b.voice.data_address() : 0);
    if (arg(c, 6)) st(c, arg(c, 6), bytes - first);
    ret(c, kDsOk, 32);
}

// HRESULT IDirectSoundBuffer_Unlock(LPDIRECTSOUNDBUFFER, LPVOID, DWORD, LPVOID, DWORD):
// nothing to do: the mixer reads the memory as it plays.
void unlock_buffer(rt::Context& c) { ret(c, kDsOk, 20); }

// HRESULT IDirectSoundBuffer_SetOutputBuffer(LPDIRECTSOUNDBUFFER, LPDIRECTSOUNDBUFFER pOutputBuffer):
// the voice feeds a submix buffer (DSBCAPS_MIXIN) instead of the mix bins;
// null sends it back to the mix bins (the default).
void set_output_buffer(rt::Context& c) {
    Lock lock_(ds().m);
    const char* fn = "IDirectSoundBuffer_SetOutputBuffer";
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), fn);
    const uint32_t to = arg(c, 1);
    if (to) {
        const Buffer& target = buffer(c, to, fn);
        if (!target.voice.submix()) unmodelled(fn, "an output buffer that isn't a submix (DSBCAPS_MIXIN) buffer");
        if (b.voice.submix()) unmodelled(fn, "a submix feeding another submix");
    }
    b.output = to;
    ret(c, kDsOk, 8);
}

// HRESULT IDirectSoundBuffer_Play(LPDIRECTSOUNDBUFFER, DWORD, DWORD, DWORD dwFlags):
// DSBPLAY_LOOPING (1), DSBPLAY_FROMSTART (2), DSBPLAY_SYNCHPLAYBACK (4).
void play(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_Play");
    const uint32_t flags = arg(c, 3);
    if (flags & ~7u) unmodelled("IDirectSoundBuffer_Play", strf("play flags %#x", flags));
    if (b.voice.submix()) {
        if (flags & 4) unmodelled("IDirectSoundBuffer_Play", "DSBPLAY_SYNCHPLAYBACK on a submix buffer");
        b.submix_played = true;  // its input plays whether it's started or not
    } else {
        // DSBPLAY_SYNCHPLAYBACK arms a voice that isn't playing: it waits,
        // as the original's does, for SynchPlayback to start it with the
        // others. Once armed, another Play changes only its looping. The
        // hardware queues at most 29 such voices' channel pairs (0x1A846D),
        // streams paused with Pause(2) counted too: past that,
        // DSERR_FXUNAVAILABLE.
        const bool arm = (flags & 4) && !b.voice.playing() && !b.synchronized_loop;
        if (arm) {
            const auto slots = [](const Buffer& v) { return (v.voice.format().channels + 1) / 2; };
            uint32_t pending = slots(b);
            for (const auto& [addr, other] : ds().buffers)
                if (other->synchronized_loop || other->synch_paused) pending += slots(*other);
            if (pending > 29) return ret(c, kDsFxUnavailable, 16);
        }
        // DSBPLAY_FROMSTART: the start of the play region (SetPlayRegion),
        // where the voice's own start is. Offset 0 put a playing voice
        // before its region, playing bytes the game had excluded.
        if (flags & 2) b.voice.set_position(b.voice.play_start_bytes());
        if (arm || b.synchronized_loop) b.synchronized_loop = (flags & 1) != 0;
        else b.voice.play((flags & 1) != 0);
        notify_moved(b);
    }
    ret(c, kDsOk, 16);
}

// HRESULT IDirectSoundBuffer_StopEx(LPDIRECTSOUNDBUFFER, REFERENCE_TIME rtTimeStamp, DWORD dwFlags):
// DSBSTOPEX_IMMEDIATE (0), DSBSTOPEX_ENVELOPE (1: the release phase; without
// an envelope, at once), DSBSTOPEX_RELEASEWAVEFORM (2: play on past the loop to the end).
void stop_ex(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_StopEx");
    if (arg(c, 1) || arg(c, 2)) unmodelled("IDirectSoundBuffer_StopEx", "stopping at a time stamp");
    const uint32_t flags = arg(c, 3);
    b.synchronized_loop.reset();
    if (b.voice.submix()) {
        b.submix_played = false;
    } else if (flags & 2) {
        if (b.voice.playing()) b.voice.play(false);  // leave the loop, finish the region
    } else if (flags & 1) {
        b.voice.release();  // the envelope's release, then it stops
    } else {
        b.voice.stop();
    }
    notify_moved(b);
    ret(c, kDsOk, 16);
}

// HRESULT IDirectSoundBuffer_GetStatus(LPDIRECTSOUNDBUFFER, LPDWORD pdwStatus):
// DSBSTATUS_PLAYING (1), DSBSTATUS_LOOPING (4); armed for SynchPlayback,
// DSBSTATUS_PAUSED (2) with its looping. A submix buffer's is its own Play
// and Stop (Buffer::submix_played), not whether it's mixing.
void get_status(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), "IDirectSoundBuffer_GetStatus");
    const bool on = b.voice.submix() ? b.submix_played : b.voice.playing();
    if (b.synchronized_loop) st(c, arg(c, 1), *b.synchronized_loop ? 6u : 2u);
    else st(c, arg(c, 1), on ? (b.voice.looping() ? 5u : 1u) : 0u);
    ret(c, kDsOk, 8);
}

// IDirectSound_SetI3DL2Listener's deferred parameters, now
// (the lock held, the mix brought up to now first).
void commit_i3dl2_locked(DirectSound& d) {
    if (!d.pending_i3dl2) return;
    d.reverb.set(*d.pending_i3dl2);
    d.pending_i3dl2.reset();
}

// HRESULT IDirectSound_CommitDeferredSettings(LPDIRECTSOUND): the 3D settings
// and the I3DL2 listener deferred so far (the device's commit, under 3D);
// the rest take effect at once here.
void commit_deferred_settings(rt::Context& c) {
    {
        Lock lock_(ds().m);
        catch_up(c);
        commit_i3dl2_locked(ds());
    }
    commit_all_3d(c);
    ret(c, kDsOk, 4);
}

// VOID DirectSoundDoWork(): DirectSound's periodic work; here, mixing up to now.
void do_work(rt::Context& c) {
    {
        Lock lock_(ds().m);
        catch_up(c);
    }
    deliver(c);
    ret(c, c.eax, 0);
}

// HRESULT IDirectSound_DownloadEffectsImage(LPDIRECTSOUND, LPCVOID pvImageBuffer,
//     DWORD dwImageSize, LPCDSEFFECTIMAGELOC pImageLoc, LPDSEFFECTIMAGEDESC* ppImageDesc):
// loads a program for the APU's DSP. The game's image holds the standard
// effects; DSEFFECTIMAGELOC says where the I3DL2 reverb and the crosstalk
// canceller are in it. The DSP isn't emulated: the reverb is native, driven
// by the same settings (SetI3DL2Listener, the I3DL2 mix bin); the crosstalk
// canceller's inputs go to their speakers as they are (mix_block).
void download_effects_image(rt::Context& c) {
    Lock lock_(ds().m);
    const uint32_t size = arg(c, 2), loc = arg(c, 3), desc_out = arg(c, 4);
    // ppImageDesc: the original points it at its description of the image's
    // effects. That description isn't built here: the pointer is given as
    // null. This game asks for it and never reads it (its caller at 0x119CD7
    // keeps it in a local it discards); a title that read it would stop on
    // the null pointer in the checked build.
    if (desc_out) st(c, desc_out, 0);
    std::printf("qilin_run: DirectSound: effects image of %u bytes (I3DL2 reverb at effect %d, crosstalk at %d), run natively\n", size,
                loc ? int32_t(ld(c, loc)) : -1, loc ? int32_t(ld(c, loc + 4)) : -1);
    ret(c, kDsOk, 20);
}

// HRESULT IDirectSound_SetI3DL2Listener(LPDIRECTSOUND, LPCDSI3DL2LISTENER, DWORD dwApply):
// the environmental reverb's parameters, for the native reverb, and into
// the I3DL2 listener's block, whose room figures the 3D calculator reads
// for each voice's reverb send (0x1A6B4A); committed unless deferred.
// With DS3D_DEFERRED (bit 0 of dwApply) the reverb changes at the next
// CommitDeferredSettings, as the 3D figures do; parameters that aren't
// finite, or a reference frequency that isn't positive, are E_INVALIDARG.
void set_i3dl2_listener(rt::Context& c) {
    const uint32_t p = arg(c, 1), apply = arg(c, 2);
    if (p) {
        // DSI3DL2LISTENER: lRoom, lRoomHF, flRoomRolloffFactor, flDecayTime,
        // flDecayHFRatio, lReflections, flReflectionsDelay, lReverb,
        // flReverbDelay, flDiffusion, flDensity, flHFReference.
        auto i = [&](uint32_t k) { return int32_t(ld(c, p + 4 * k)); };
        auto f = [&](uint32_t k) { return std::bit_cast<float>(ld(c, p + 4 * k)); };
        audio::I3dl2Params r;
        r.room = i(0), r.room_hf = i(1), r.room_rolloff = f(2), r.decay_time = f(3), r.decay_hf_ratio = f(4);
        r.reflections = i(5), r.reflections_delay = f(6), r.reverb = i(7), r.reverb_delay = f(8);
        r.diffusion = f(9), r.density = f(10), r.hf_reference = f(11);
        for (float v : {r.room_rolloff, r.decay_time, r.decay_hf_ratio, r.reflections_delay, r.reverb_delay, r.diffusion, r.density, r.hf_reference})
            if (!std::isfinite(v)) return ret(c, kDsInvalidParam, 12);
        if (!(r.hf_reference > 0)) return ret(c, kDsInvalidParam, 12);
        if (const uint32_t lis = ds().listener) {
            for (uint32_t k = 0; k < 12; ++k) st(c, lis + kListenerI3dl2 + 4 + 4 * k, ld(c, p + 4 * k));
            st(c, lis + kListenerI3dl2, ld(c, lis + kListenerI3dl2) | 0xFFF);
        }
        Lock lock_(ds().m);
        catch_up(c);
        if (apply & 1) {
            ds().pending_i3dl2 = r;
        } else {
            ds().pending_i3dl2.reset();
            ds().reverb.set(r);
        }
    }
    if (ds().listener && !(apply & 1)) commit_all_3d(c);
    ret(c, kDsOk, 12);
}

// ---------------------------------------------------------------- streams
// The stream object is the original's shape where callers look: its first
// word is CDirectSoundStream's vtable (0x20A038: AddRef, Release, GetInfo,
// GetStatus, Process, Discontinuity, Flush), the second its inner
// interface's (0x20A028), so XACT's calls through the vtable reach the
// replacements registered at those methods' addresses.
// Here 0x229F0C and 0x229EFC, as CDirectSoundStream's constructor
// (0x1A61C4) stores them.
constexpr uint32_t kStreamVtable = 0x229F0C, kStreamInnerVtable = 0x229EFC;

// HRESULT IDirectSound_CreateSoundStream(LPDIRECTSOUND, LPCDSSTREAMDESC, LPDIRECTSOUNDSTREAM*, LPUNKNOWN)
// DSSTREAMDESC: dwFlags, dwMaxAttachedPackets, lpwfxFormat, lpfnCallback, lpvContext, lpMixBins.
uint32_t create_stream(rt::Context& c, const char* fn, uint32_t desc, uint32_t out) {
    catch_up(c);
    const uint32_t flags = ld(c, desc), max_packets = ld(c, desc + 4), wfx = ld(c, desc + 8);
    // 0x10 is DSSTREAMCAPS_CTRL3D. XACT also sets 0x20000000 and 0x00400000,
    // which emulator sources name DSSTREAMCAPS_ACCURATENOTIFY and NOMERGE (not
    // confirmed against the XDK): how the APU reports and joins packets in
    // hardware. A software mixer reporting each packet as it finishes
    // playing hears the same either way. Any other flag stops the runtime.
    if (flags & ~0x20400010u) unmodelled(fn, strf("stream flags %#x", flags));
    const audio::Format format = read_format(c, wfx, fn);
    auto b = std::make_unique<Buffer>();
    b->stream = true;
    b->flags = flags;
    b->max_packets = max_packets;
    b->callback = ld(c, desc + 12);
    b->context = ld(c, desc + 16);
    b->voice.set_format(format);
    b->voice.make_stream();
    b->voice.mix_bins = read_mix_bins(c, ld(c, desc + 20));
    b->voice.mix_bins_explicit = ld(c, desc + 20) != 0;
    b->voice.headroom = default_headroom(flags);
    make_3d(c, *b);
    const uint32_t obj = guest_object(c);
    st(c, obj, kStreamVtable);
    st(c, obj + 4, kStreamInnerVtable);
    ds().buffers[obj] = std::move(b);
    st(c, out, obj);
    return kDsOk;
}
void create_sound_stream(rt::Context& c) {
    Lock lock_(ds().m);
    ret(c, create_stream(c, "IDirectSound_CreateSoundStream", arg(c, 1), arg(c, 2)), 16);
}
// HRESULT DirectSoundCreateStream(LPCDSSTREAMDESC, LPDIRECTSOUNDSTREAM*): a
// stream on the one DirectSound object, which the title has made already
// (the original makes it if need be: that stops here).
void direct_sound_create_stream(rt::Context& c) {
    Lock lock_(ds().m);
    if (!ds().object) unmodelled("DirectSoundCreateStream", "a stream before DirectSoundCreate");
    ret(c, create_stream(c, "DirectSoundCreateStream", arg(c, 0), arg(c, 1)), 8);
}

Buffer& stream(rt::Context& c, uint32_t a, const char* fn) {
    Buffer& b = buffer(c, a, fn);
    if (!b.stream) unmodelled(fn, strf("a stream call on a buffer (%08X)", a));
    return b;
}

void stream_add_ref(rt::Context& c) {
    Lock lock_(ds().m); ret(c, ++stream(c, arg(c, 0), "CDirectSoundStream_AddRef").refs, 4); }

void flush_stream(uint32_t address, Buffer& buffer);

void stream_release(rt::Context& c) {
    uint32_t refs;
    {
        Lock lock_(ds().m);
        const uint32_t address = arg(c, 0);
        Buffer& b = stream(c, address, "CDirectSoundStream_Release");
        refs = --b.refs;
        if (refs == 0) {
            catch_up(c);
            flush_stream(address, b);
            if (b.packets.empty()) {
                if (b.block3d) ds().spare_3d.push_back(b.block3d);
                drop_notifies(b);
                ds().buffers.erase(address);
                free_guest_object(address);
            }
            // Pending completions retain the stream until deliver() can run.
        }
    }
    if (!refs) deliver(c);
    ret(c, refs, 4);
}

// HRESULT GetStatus(LPDWORD pdwStatus), as the original's (0x1CA7AD): READY
// (1) while it takes another packet; a running voice is PAUSED (0x20000)
// when paused or starved, STARVED (0x40000) too when starved, else PLAYING
// (0x10000).
void stream_get_status(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = stream(c, arg(c, 0), "CDirectSoundStream_GetStatus");
    uint32_t status = 0;
    size_t held = b.packets.size();
    for (const Completion& k : ds().completions) held -= k.stream == arg(c, 0) && b.packets.count(k.id) ? 1 : 0;
    if (held < b.max_packets) status |= 1;
    if (b.held) status |= 0x80000;  // DSSTREAMSTATUS_ENVELOPE: released, waiting for a flush
    if (b.voice.playing()) {
        if (b.voice.paused() || b.voice.starved()) status |= 0x20000;
        if (b.voice.starved()) status |= 0x40000;
        if (!(status & 0x20000)) status |= 0x10000;
    }
    st(c, arg(c, 1), status);
    ret(c, kDsOk, 8);
}

// HRESULT Process(LPCXMEDIAPACKET pInputPacket, LPXMEDIAPACKET pOutputPacket):
// XMEDIAPACKET { pvBuffer, dwMaxSize, pdwCompletedSize, pdwStatus,
// union { hCompletionEvent, pContext }, prtTimestamp }: six words, as this
// build's stream copies it (0x1A9708). The union is the packet's context
// for a stream with a callback, else the event handle to set (NtSetEvent,
// 0x1A8B24). The packet is queued behind the others, its status pending
// until it has played.
void stream_process(rt::Context& c) {
    Lock lock_(ds().m);
    const char* fn = "CDirectSoundStream_Process";
    catch_up(c);
    DirectSound& d = ds();
    Buffer& b = stream(c, arg(c, 0), fn);
    const uint32_t pkt = arg(c, 1);
    // What the runtime doesn't model stops it (audio.md); the original
    // returns no error for any of these, so an error code would be invented.
    if (!pkt) unmodelled(fn, "no packet");
    if (arg(c, 2)) unmodelled(fn, "an output packet");
    if (ld(c, pkt + 20)) unmodelled(fn, "a packet with a time stamp");
    const uint32_t data = ld(c, pkt), bytes = ld(c, pkt + 4);
    if (bytes && !data) unmodelled(fn, strf("a packet of %u bytes at address 0", bytes));
    const uint32_t block = b.voice.format().block_bytes();
    if (bytes % block) unmodelled(fn, strf("a packet of %u bytes (not whole %u-byte blocks)", bytes, block));
    const uint32_t either = ld(c, pkt + 16);
    Buffer::Packet p{ld(c, pkt + 8), ld(c, pkt + 12), 0, 0};
    if (b.callback) {
        p.context = either;
    } else if (either) {
        p.event = sched::reference_object(either, true);  // given back when it's set (deliver)
        if (!p.event) unmodelled(fn, strf("a packet whose completion event handle %08X isn't an event", either));
    }

    // A valid new packet cuts off a pending release and starts the new sound.
    if (b.flush_after_release) {
        b.flush_after_release = false;
        for (const audio::Voice::Done& done : b.voice.flush()) d.completions.push_back({arg(c, 0), done.id, done.bytes, kPacketFlushed});
    }
    size_t held = b.packets.size();
    for (const Completion& k : d.completions) held -= k.stream == arg(c, 0) && b.packets.count(k.id) ? 1 : 0;
    if (held >= b.max_packets) unmodelled(fn, strf("more than the %u packets the stream takes", b.max_packets));

    if (p.completed_size) st(c, p.completed_size, 0);
    if (p.status) st(c, p.status, kPacketPending);
    if (p.event) st(c, p.event + 4, 0);
    const uint32_t id = d.next_packet++;
    b.packets[id] = p;
    b.voice.queue_packet(data, bytes, id, !b.held);
    if (b.resume_on_start) b.voice.pause(false), b.resume_on_start = false;
    ret(c, kDsOk, 12);
}

// HRESULT SetFormat(LPCWAVEFORMATEX): a new format for the packets to come.
void stream_set_format(rt::Context& c) {
    Lock lock_(ds().m);
    const char* fn = "IDirectSoundStream_SetFormat";
    catch_up(c);
    Buffer& b = stream(c, arg(c, 0), fn);
    if (!b.packets.empty()) unmodelled(fn, "changing the format with packets attached");
    b.voice.set_format(read_format(c, arg(c, 1), fn));
    ret(c, kDsOk, 8);
}

// HRESULT Discontinuity(): the data so far is all there is; the stream stops
// when it runs out, instead of starving.
void stream_discontinuity(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    stream(c, arg(c, 0), "CDirectSoundStream_Discontinuity").voice.discontinuity();
    ret(c, kDsOk, 4);
}

// Drops the packets not yet played: each reported flushed, with how much
// of it played (the lock held; the caller delivers after).
void flush_stream(uint32_t a, Buffer& b) {
    b.flush_after_release = b.hold_after_release = b.held = false;
    for (const audio::Voice::Done& done : b.voice.flush()) ds().completions.push_back({a, done.id, done.bytes, kPacketFlushed});
}

// HRESULT Flush()
void stream_flush(rt::Context& c) {
    {
        Lock lock_(ds().m);
        catch_up(c);
        const uint32_t a = arg(c, 0);
        flush_stream(a, stream(c, a, "CDirectSoundStream_Flush"));
    }
    deliver(c);
    ret(c, kDsOk, 4);
}

// HRESULT FlushEx(REFERENCE_TIME rtTimeStamp, DWORD dwFlags): as the
// original (0x1A51BA), flags 2 and 4 let the envelope's release play out
// first, and 1 returns without waiting. With 2 the packets are flushed once
// the release has played; with 4 the stream is held instead (its voice flag
// 0x2000: GetStatus reports DSSTREAMSTATUS_ENVELOPE, and packets the game
// gives it wait) until it's flushed, which is how XACT stops a cue. Without
// an envelope the release is instant. A time stamp stops the runtime.
void stream_flush_ex(rt::Context& c) {
    const char* fn = "CDirectSoundStream_FlushEx";
    {
        Lock lock_(ds().m);
        catch_up(c);
        const uint32_t a = arg(c, 0), flags = arg(c, 3);
        if (arg(c, 1) || arg(c, 2)) unmodelled(fn, "a flush at a time stamp");
        if (flags & ~7u) unmodelled(fn, strf("flags %#x", flags));
        Buffer& b = stream(c, a, fn);
        if ((flags & 6) && b.voice.playing()) {
            b.voice.release();
            if (flags & 4) b.hold_after_release = true;
            else b.flush_after_release = true;
            if (!b.voice.playing()) {  // no envelope: released at once
                if (flags & 4) b.hold_after_release = false, b.held = true;
                else flush_stream(a, b);
            }
        } else if (!flags || b.voice.playing()) {
            flush_stream(a, b);
        }
        // With flags, a stream whose voice isn't running (never started, or
        // stopped) is left as it is, as this build's original (0x1A8C9E:
        // nothing unless the voice's state is 3); without, the original
        // flushes it whatever its state (0x1A5206). Flag 4 used to hold such
        // a stream, which nothing then flushed (GBTGhoulies 0.42.0).
    }
    deliver(c);
    ret(c, kDsOk, 16);
}

// HRESULT Pause(DWORD dwPause): 0 resumes, 1 pauses. 3, as the original's
// voice code (0x1CB290) does it: resume now if the voice is running, else
// when it starts (its first packet). 2 pauses until SynchPlayback starts
// every voice so paused at once: in this build (CMcpxStream_Pause,
// 0x1A97D6) it sets the voice's other pause flag (0x40 in place of 0x04),
// counting its channels against a hardware limit of 29 (0x1A846D), which
// the software mixer doesn't have; 0, 1 and 3 clear it.
void stream_pause(rt::Context& c) {
    Lock lock_(ds().m);
    const char* fn = "CDirectSoundStream_Pause";
    catch_up(c);
    Buffer& b = stream(c, arg(c, 0), fn);
    const uint32_t how = arg(c, 1);
    if (how > 3) unmodelled(fn, strf("pause mode %u", how));
    b.resume_on_start = false;
    b.synch_paused = how == 2;
    if (how == 3 && !b.voice.playing()) b.resume_on_start = true;
    else b.voice.pause(how == 1 || how == 2);
    ret(c, kDsOk, 8);
}

// HRESULT IDirectSound_SynchPlayback(LPDIRECTSOUND): every stream paused
// with Pause(2) and every buffer armed with DSBPLAY_SYNCHPLAYBACK starts,
// all in the same mix (CMcpxAPU_SynchPlayback, 0x1A84A5, clears their flag
// 0x40 together).
void synch_playback(rt::Context& c) {
    Lock lock_(ds().m);
    catch_up(c);
    for (auto& [a, b] : ds().buffers) {
        if (b->synch_paused) b->synch_paused = false, b->voice.pause(false);
        if (b->synchronized_loop) {
            b->voice.play(*b->synchronized_loop);
            b->synchronized_loop.reset();
            notify_moved(*b);
        }
    }
    ret(c, kDsOk, 4);
}

// HRESULT GetVoiceProperties(LPDSVOICEPROPS): what the APU's voice holds, as
// the original reads it back (CMcpxVoiceClient_GetVoiceProperties,
// 0x1CCB0F): the mix bins in the voice's order, each with the attenuation
// DirectSound programmed for it, the bin's volume plus the voice's volume
// less its headroom, in the hardware's 12-bit 1/64 dB steps (so rounded as
// the hardware holds it), unused entries bin -1 at -10000; the pitch
// register; and five values from a 3D voice's data, zero without 3D.
void voice_properties(rt::Context& c) {
    Lock lock_(ds().m);
    const char* fn = "GetVoiceProperties";
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), fn);
    if (b.flags & 0x10) unmodelled(fn, "the properties of a 3D voice");
    const uint32_t out = arg(c, 1);
    const audio::Voice& v = b.voice;
    std::vector<audio::MixBinVolume> bins = v.mix_bins;
    if (bins.empty() && !v.mix_bins_explicit) bins = {{audio::kFrontLeft, 0}, {audio::kFrontRight, 0}};  // an explicit empty list: none
    if (bins.size() > 8) unmodelled(fn, strf("%zu mix bins", bins.size()));
    st(c, out, uint32_t(bins.size()));
    for (uint32_t i = 0; i < 8; ++i) {
        uint32_t bin = 0xFFFFFFFFu;
        int32_t volume = -10000;
        if (i < bins.size()) {
            const int64_t attenuation = -(int64_t(bins[i].volume) + v.volume - v.headroom);  // millibels, >= 0
            const uint32_t hw = std::min<uint32_t>(0xFFF, uint32_t(uint32_t(attenuation) * 64u / 100u));
            bin = bins[i].bin;
            volume = -int32_t((hw * 100u) >> 6);
        }
        st(c, out + 4 + 8 * i, bin);
        st(c, out + 8 + 8 * i, uint32_t(volume));
    }
    st(c, out + 0x44, uint32_t(std::clamp<int32_t>(v.pitch, -32768, 32767)));  // as the mixer has it (wrapped, SetPitch(40000) read back as a low pitch)
    for (uint32_t k = 0; k < 5; ++k) st(c, out + 0x48 + 4 * k, 0);
    ret(c, kDsOk, 8);
}

// ---------------------------------------------------------------- this game's
// HRESULT IDirectSound_GetCaps(LPDIRECTSOUND, LPDSCAPS): dwFree2DBuffers,
// dwFree3DBuffers, dwFreeBufferSGEs, dwMemoryAllocated. The APU has 256
// voices, 64 of them 3D, and 2,047 scatter-gather entries for buffer pages;
// the runtime's buffers use none of the latter and no APU memory.
void get_caps(rt::Context& c) {
    Lock lock_(ds().m);
    uint32_t used2 = 0, used3 = 0;
    for (const auto& [addr, b] : ds().buffers) ((b->flags & 0x10) ? used3 : used2) += 1;  // DSBCAPS_CTRL3D
    const uint32_t caps = arg(c, 1);
    st(c, caps, used2 < 192 ? 192 - used2 : 0);
    st(c, caps + 4, used3 < 64 ? 64 - used3 : 0);
    st(c, caps + 8, 2047);
    st(c, caps + 12, 0);
    ret(c, kDsOk, 8);
}

// HRESULT IDirectSound_GetSpeakerConfig(LPDIRECTSOUND, LPDWORD): the
// console's audio setting: DSSPEAKER_STEREO (0), or DSSPEAKER_SURROUND (2)
// with DSSPEAKER_ENABLE_AC3 (0x10000) when the sound device takes 5.1, the
// same value ExQueryNonVolatileSetting gives.
void get_speaker_config(rt::Context& c) {
    st(c, arg(c, 1), audio_surround() ? 0x00010002u : 0u);
    ret(c, kDsOk, 8);
}

// VOID DirectSoundUseFullHRTF(): chooses the full head-related filter table
// for 3D voices: the original's own installer (CHRTFSource_SetFullHRTF5Channel,
// 0x1A7981) puts the calculator's functions in place.
void use_full_hrtf(rt::Context& c) {
    const uint32_t saved[4] = {c.eax, c.ecx, c.edx, c.ebx};
    call_guest(c, kSetFullHrtf5Channel, {});
    c.eax = saved[0], c.ecx = saved[1], c.edx = saved[2], c.ebx = saved[3];
    ret(c, c.eax, 0);
}

// HRESULT IDirectSoundBuffer_SetNotificationPositions(LPDIRECTSOUNDBUFFER,
//     DWORD dwNotifyCount, LPCDSBPOSITIONNOTIFY paNotifies): each
// { dwOffset, hEventNotify }; the event is signalled when the play cursor
// passes the offset (DSBPN_OFFSETSTOP: when the buffer stops). The events'
// objects are taken now, as the original references them.
void set_notification_positions(rt::Context& c) {
    const char* fn = "IDirectSoundBuffer_SetNotificationPositions";
    const uint32_t count = arg(c, 1), list = arg(c, 2);
    std::vector<Buffer::Notify> notifies;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t offset = ld(c, list + 8 * k), handle = ld(c, list + 8 * k + 4);
        const uint32_t event = sched::reference_object(handle);  // kept until the notifications are replaced
        if (!event) unmodelled(fn, strf("a notification whose event handle (%08X) isn't an open kernel object", handle));
        notifies.push_back({offset, event});
    }
    Lock lock_(ds().m);
    catch_up(c);
    Buffer& b = buffer(c, arg(c, 0), fn);
    if (b.voice.playing()) {  // the original refuses a playing buffer's
        for (const Buffer::Notify& note : notifies) sched::dereference_object(note.event);
        return ret(c, kDsInvalidCall, 12);
    }
    drop_notifies(b);
    b.notifies = std::move(notifies);
    b.notify_pos = b.voice.position_bytes();
    b.notify_playing = false;
    ret(c, kDsOk, 12);
}

// A 3D setter: the fields into the voice's block, its dirty flags, and a
// commit unless DS3D_DEFERRED (bit 0 of the last argument).
void set_3d(rt::Context& c, const char* fn, std::initializer_list<std::pair<uint32_t, uint32_t>> fields, uint32_t dirty, uint32_t apply,
            uint32_t bytes) {
    const uint32_t a = arg(c, 0);
    uint32_t blk = 0;
    {
        Lock lock_(ds().m);
        blk = buffer(c, a, fn).block3d;
    }
    if (!blk) unmodelled(fn, "3D settings on a voice made without DSBCAPS_CTRL3D (the original reads a null block)");
    for (const auto& [offset, value] : fields) st(c, blk + offset, value);
    st(c, blk, ld(c, blk) | dirty);
    if (!(apply & 1)) commit_3d(c, a, blk);
    ret(c, kDsOk, bytes);
}
// HRESULT IDirectSoundBuffer_SetPosition / SetVelocity(LPDIRECTSOUNDBUFFER, FLOAT x, FLOAT y, FLOAT z, DWORD dwApply)
void set_position_3d(rt::Context& c) {
    set_3d(c, "IDirectSoundBuffer_SetPosition", {{8, arg(c, 1)}, {12, arg(c, 2)}, {16, arg(c, 3)}}, 0x10000, arg(c, 4), 20);
}
void set_velocity_3d(rt::Context& c) {
    set_3d(c, "IDirectSoundBuffer_SetVelocity", {{0x14, arg(c, 1)}, {0x18, arg(c, 2)}, {0x1C, arg(c, 3)}}, 0x20000, arg(c, 4), 20);
}
// HRESULT IDirectSoundBuffer_SetMinDistance / SetMaxDistance(LPDIRECTSOUNDBUFFER, FLOAT, DWORD dwApply)
void set_min_distance(rt::Context& c) { set_3d(c, "IDirectSoundBuffer_SetMinDistance", {{0x38, arg(c, 1)}}, 0x200000, arg(c, 2), 12); }
void set_max_distance(rt::Context& c) { set_3d(c, "IDirectSoundBuffer_SetMaxDistance", {{0x3C, arg(c, 1)}}, 0x200000, arg(c, 2), 12); }
// HRESULT IDirectSoundBuffer_SetRolloffCurve(LPDIRECTSOUNDBUFFER, const FLOAT* pflPoints, DWORD dwPointCount, DWORD dwApply):
// the library keeps the pointer (the game's memory, read at each commit).
void set_rolloff_curve(rt::Context& c) {
    set_3d(c, "IDirectSoundBuffer_SetRolloffCurve", {{0x50, arg(c, 1)}, {0x54, arg(c, 2)}}, 0x1000000, arg(c, 3), 16);
}
// HRESULT IDirectSound_SetAllParameters(LPDIRECTSOUND, LPCDS3DLISTENER, DWORD dwApply):
// DS3DLISTENER after its dwSize into the listener's block (0x1A6A65).
void set_all_listener_parameters(rt::Context& c) {
    const uint32_t lis = ds().listener, p = arg(c, 1);
    if (!lis) unmodelled("IDirectSound_SetAllParameters", "the listener before DirectSoundCreate");
    for (uint32_t k = 0; k < 15; ++k) st(c, lis + 8 + 4 * k, ld(c, p + 4 + 4 * k));
    st(c, lis, ld(c, lis) | 0x3F);
    if (!(arg(c, 2) & 1)) commit_all_3d(c);
    ret(c, kDsOk, 12);
}

struct DsFn {
    const char* name;
    uint32_t arg_bytes;  // what the replacement pops, checked against this build's function
    HleFn fn;
};
constexpr DsFn kDs[] = {
    {"DirectSoundCreate", 12, direct_sound_create},
    {"IDirectSound_GetCaps", 8, get_caps},
    {"IDirectSound_GetSpeakerConfig", 8, get_speaker_config},
    {"DirectSoundUseFullHRTF", 0, use_full_hrtf},
    {"IDirectSoundBuffer_SetNotificationPositions", 12, set_notification_positions},
    {"IDirectSoundBuffer_SetPosition", 20, set_position_3d},
    {"IDirectSoundBuffer_SetVelocity", 20, set_velocity_3d},
    {"IDirectSoundBuffer_SetMinDistance", 12, set_min_distance},
    {"IDirectSoundBuffer_SetMaxDistance", 12, set_max_distance},
    {"IDirectSoundBuffer_SetRolloffCurve", 16, set_rolloff_curve},
    {"IDirectSound_SetAllParameters", 12, set_all_listener_parameters},
    {"IDirectSound_AddRef", 4, ds_add_ref},
    {"IDirectSound_Release", 4, ds_release},
    {"IDirectSound_SetMixBinHeadroom", 12, set_mix_bin_headroom},
    {"IDirectSound_CreateSoundBuffer", 16, create_sound_buffer},
    {"IDirectSound_CommitDeferredSettings", 4, commit_deferred_settings},
    {"IDirectSound_DownloadEffectsImage", 20, download_effects_image},
    {"IDirectSound_SetI3DL2Listener", 12, set_i3dl2_listener},
    {"DirectSoundDoWork", 0, do_work},
    {"IDirectSoundBuffer_AddRef", 4, buffer_add_ref},
    {"IDirectSoundBuffer_Release", 4, buffer_release},
    {"IDirectSoundBuffer_SetBufferData", 12, set_buffer_data},
    {"IDirectSoundBuffer_SetFormat", 8, set_format},
    {"IDirectSoundBuffer_SetVolume", 8, set_volume},
    {"IDirectSoundBuffer_SetPitch", 8, set_pitch},
    {"IDirectSoundBuffer_SetHeadroom", 8, set_headroom},
    {"IDirectSoundBuffer_SetMixBins", 8, set_mix_bins},
    {"IDirectSoundBuffer_SetMixBinVolumes_8", 8, set_mix_bin_volumes},
    {"IDirectSoundBuffer_SetLFO", 8, set_lfo},
    {"IDirectSoundBuffer_SetEG", 8, set_eg},
    {"IDirectSoundBuffer_SetFilter", 8, set_filter},
    {"IDirectSoundBuffer_Set3DVoiceData", 8, set_3d_voice_data},
    {"IDirectSoundBuffer_Use3DVoiceData", 8, use_3d_voice_data},
    {"IDirectSoundBuffer_SetLoopRegion", 12, set_loop_region},
    {"IDirectSoundBuffer_SetPlayRegion", 12, set_play_region},
    {"IDirectSoundBuffer_SetCurrentPosition", 8, set_current_position},
    {"IDirectSoundBuffer_SetOutputBuffer", 8, set_output_buffer},
    {"IDirectSoundBuffer_Play", 16, play},
    {"IDirectSoundBuffer_Stop", 4, stop},
    {"IDirectSoundBuffer_StopEx", 16, stop_ex},
    {"IDirectSoundBuffer_GetStatus", 8, get_status},
    {"IDirectSoundBuffer_SetFrequency", 8, set_frequency},
    {"IDirectSoundBuffer_GetCurrentPosition", 12, get_current_position},
    {"IDirectSoundBuffer_Lock", 32, lock_buffer},
    {"IDirectSoundBuffer_Unlock", 20, unlock_buffer},
    {"IDirectSound_CreateSoundStream", 16, create_sound_stream},
    {"DirectSoundCreateStream", 8, direct_sound_create_stream},
    {"IDirectSound_SynchPlayback", 4, synch_playback},
    {"CDirectSound_SynchPlayback", 4, synch_playback},
    {"IDirectSound_SynchronizePlayback", 4, synch_playback},
    {"CDirectSoundStream_AddRef", 4, stream_add_ref},
    {"CDirectSoundStream_Release", 4, stream_release},
    {"CDirectSoundStream_GetStatus__r2", 8, stream_get_status},
    {"CDirectSoundStream_Process", 12, stream_process},
    {"CDirectSoundStream_Discontinuity", 4, stream_discontinuity},
    {"CDirectSoundStream_Flush", 4, stream_flush},
    // The stream's setters take the same arguments as the buffer's: the
    // C++ methods, and the C interface's thunks that jump to them.
    {"CDirectSoundStream_SetVolume", 8, set_volume},
    {"IDirectSoundStream_SetVolume", 8, set_volume},
    {"CDirectSoundStream_SetPitch", 8, set_pitch},
    {"IDirectSoundStream_SetPitch", 8, set_pitch},
    {"CDirectSoundStream_SetHeadroom", 8, set_headroom},
    {"IDirectSoundStream_SetHeadroom", 8, set_headroom},
    {"CDirectSoundStream_SetMixBins", 8, set_mix_bins},
    {"IDirectSoundStream_SetMixBins", 8, set_mix_bins},
    {"CDirectSoundStream_SetMixBinVolumes_8", 8, set_mix_bin_volumes},
    {"IDirectSoundStream_SetMixBinVolumes_8", 8, set_mix_bin_volumes},
    {"CDirectSoundStream_SetLFO", 8, set_lfo},
    {"IDirectSoundStream_SetLFO", 8, set_lfo},
    {"CDirectSoundStream_SetEG", 8, set_eg},
    {"IDirectSoundStream_SetEG", 8, set_eg},
    {"CDirectSoundStream_SetFilter", 8, set_filter},
    {"IDirectSoundStream_SetFilter", 8, set_filter},
    {"CDirectSoundStream_Set3DVoiceData", 8, set_3d_voice_data},
    {"IDirectSoundStream_Set3DVoiceData", 8, set_3d_voice_data},
    {"CDirectSoundStream_Use3DVoiceData", 8, use_3d_voice_data},
    {"IDirectSoundStream_Use3DVoiceData", 8, use_3d_voice_data},
    {"CDirectSoundStream_SetOutputBuffer", 8, set_output_buffer},
    {"IDirectSoundStream_SetOutputBuffer", 8, set_output_buffer},
    {"CDirectSoundStream_Pause", 8, stream_pause},
    {"IDirectSoundStream_Pause", 8, stream_pause},
    {"CDirectSoundStream_FlushEx", 16, stream_flush_ex},
    {"CDirectSoundStream_GetVoiceProperties", 8, voice_properties},
    {"CDirectSoundBuffer_GetVoiceProperties", 8, voice_properties},
    {"IDirectSoundBuffer_GetVoiceProperties", 8, voice_properties},
    {"IDirectSoundStream_GetVoiceProperties", 8, voice_properties},
    {"CDirectSoundStream_SetFormat", 8, stream_set_format},
    {"IDirectSoundStream_SetFormat", 8, stream_set_format},
    {"IDirectSoundStream_FlushEx", 16, stream_flush_ex},
};

}  // namespace

bool notification_passed(uint32_t offset, uint32_t prev, uint32_t pos, uint32_t loop_start, uint32_t loop_end) {
    if (pos >= prev) return offset >= prev && offset < pos;
    return (offset >= prev && offset < std::max(loop_end, prev)) || (offset >= loop_start && offset < pos);
}

void set_output_volume(float volume) {
    Lock lock_(ds().m);
    ds().volume = std::clamp(volume, 0.0f, 1.0f);
}

void set_output_sides(bool mono, float balance) {
    Lock lock_(ds().m);
    ds().mono = mono, ds().balance = std::clamp(balance, -1.0f, 1.0f);
}

void set_night_mode(bool on) {
    Lock lock_(ds().m);
    ds().night_mode = on;
}

// The game paused (the settings menu): the mix brought up to now, then
// nothing more until it resumes, when the audio clock takes up where it
// stopped, as if no time had passed.
void pause_audio(bool paused) {
    Lock lock_(ds().m);
    DirectSound& d = ds();
    if (paused == d.paused || !d.object) return;
    if (paused) {
        catch_up_locked();
        d.paused_at = host::clock::now();
        d.paused = true;
        // Down to silence over a few milliseconds, not cut off mid-wave.
        if (d.out)
            if (const std::vector<float>& tail = d.gain.stop(); !tail.empty() && tail.size() % audio::OutputGain::kRamp == 0)
                d.out->push(tail.data(), audio::OutputGain::kRamp, uint32_t(tail.size() / audio::OutputGain::kRamp));
    } else {
        d.epoch += host::clock::now() - d.paused_at;
        d.paused = false;
        if (d.out) d.out->prime();
    }
}

// The sound's device or layout changed in the settings menu: asked for
// here and opened by the mixer thread's next upkeep (AudioOut::maintain),
// outside the mixer's lock. Opening a device takes as long as the system's
// sound service, and every DirectSound call of the game waited for it, and
// for an upkeep already under way. A block mixed for the old layout and
// pushed after the change is dropped (AudioOut::push). Without a mixer
// thread (virtual time, or before DirectSoundCreate) the upkeep is here,
// still outside the lock.
namespace {
template <class Select>
void select_audio(const Select& select) {
    platform::AudioOut* out = nullptr;
    bool mixer = false;
    {
        Lock lock_(ds().m);
        out = ds().out;
        mixer = ds().mixer.joinable();
        if (out) select(*out);
        ds().wake.notify_all();
    }
    if (out && !mixer) out->maintain();
}
}  // namespace
void set_audio_device(const std::string& device) {
    select_audio([&](platform::AudioOut& out) { out.select_device(device); });
}
void set_audio_latency(uint32_t ms) {
    select_audio([&](platform::AudioOut& out) { out.select_latency(ms); });
}
void set_audio_channels(uint32_t channels) {
    select_audio([&](platform::AudioOut& out) { out.select_channels(channels); });
}

void pump_audio(rt::Context& c) {
    {
        Lock lock_(ds().m);
        catch_up(c);
        // QILIN_AUDIO_STATS=1: the streams and buffers playing, once a second.
        static const bool stats = std::getenv("QILIN_AUDIO_STATS") != nullptr;
        static auto last = std::chrono::steady_clock::now();
        if (stats && std::chrono::steady_clock::now() - last >= std::chrono::seconds(1)) {
            last = std::chrono::steady_clock::now();
            int streams = 0, buffers = 0, looping = 0;
            std::string list;
            for (auto& [addr, b] : ds().buffers) {
                if (b->voice.submix() || !b->voice.playing()) continue;
                (b->stream ? streams : buffers)++;
                if (b->stream) list += strf(" %08X(%uch %uHz vol %d)", addr, b->voice.format().channels, b->voice.format().rate, b->voice.volume);
            }
            (void)looping;
            std::printf("qilin_run: audio: %d streams, %d buffers playing;%s\n", streams, buffers, list.c_str());
        }
        // The sound log: for the first two minutes, every 10 s, what's
        // playing, how loud the mix was, and whether the device is taking
        // it (frames taken and dropped, queued for it, the rate trim), in
        // run.log.
        static const auto started = std::chrono::steady_clock::now();
        static auto logged = started;
        const auto now = std::chrono::steady_clock::now();
        if (now - started <= std::chrono::minutes(2) && now - logged >= std::chrono::seconds(10)) {
            logged = now;
            DirectSound& d = ds();
            int playing = 0;
            for (auto& [addr, b] : d.buffers)
                if (!b->voice.submix() && b->voice.playing()) ++playing;
            int held = 0;
            for (auto& [addr, b] : d.buffers)
                if (b->held || b->hold_after_release) ++held;
            std::printf("qilin_run: sound at %.0f s: %d voices playing (%d streams held), %llu frames mixed, peak %.3f; the device: %llu frames "
                        "taken, %llu dropped, %d queued, trim %.4f\n",
                        std::chrono::duration<double>(now - started).count(), playing, held, (unsigned long long)d.mixed, double(d.peak),
                        (unsigned long long)(d.out ? d.out->pushed() : 0), (unsigned long long)(d.out ? d.out->dropped() : 0),
                        d.out ? d.out->queued_frames() : -1, d.out ? double(d.out->trim()) : 0.0);
            std::fflush(stdout);
            d.peak = 0;
        }
    }
    // Without a mixer thread (virtual time) the device's upkeep is here,
    // outside the lock too.
    if (host::clock::is_virtual() && ds().out && ds().object) ds().out->maintain();
    deliver(c);
}

void shutdown_dsound() { ds().stop(); }

void register_dsound(const std::string& dump_wav, platform::AudioOut* out) {
    {
        Lock lock_(ds().m);
        ds().forget();
        ds().dump_path = dump_wav;
        ds().out = out;
    }
    add_idle_hook(pump_audio);
    register_mmio_read(0xFE80200C, "APU global sample counter", apu_global_sample_count);
    for (const DsFn& f : kDs) {
        // A function this build doesn't have (or the symbol database doesn't
        // find) isn't registered: if the game calls it after all, the call
        // stops the runtime by address. A replacement whose argument size
        // differs from what this build's function pops (xdk_ret_bytes.inc)
        // would unbalance the guest's stack, so that stops here.
        const XdkSymbol* s = xdk_symbol(f.name);
        if (!s) continue;
        const int pops = xdk_ret_bytes(f.name);
        if (pops >= 0 && uint32_t(pops) != f.arg_bytes) {
            std::fprintf(stderr, "qilin: DirectSound replacement %s pops %u argument bytes, this build's function %d\n", f.name, f.arg_bytes, pops);
            std::abort();
        }
        register_hle(s->address, f.name, f.fn);
    }
}

}  // namespace qilin::host
