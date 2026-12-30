#include "input.hpp"

#include "file_store.hpp"
#include "linux_pads.hpp"

#include <cmath>
#include <SDL3/SDL.h>

#include <algorithm>
#include <bitset>
#include <cerrno>
#include <utility>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace qilin::platform {
namespace {

#ifdef _WIN32
// Windows' own XInput, read directly: the fallback for an Xbox-compatible
// controller that SDL doesn't list (seen in the field: Windows had the
// controller, SDL reported none for the whole run). Loaded at run time,
// so nothing links against it; its structures as xinput.h has them. Only
// used while SDL has no gamepad open, so a controller is never read twice.
struct XiGamepad {
    WORD buttons;
    BYTE left_trigger, right_trigger;
    SHORT lx, ly, rx, ry;
};
struct XiState {
    DWORD packet;
    XiGamepad pad;
};
struct XiVibration {
    WORD left, right;
};
struct XInputApi {
    DWORD(WINAPI* get_state)(DWORD, XiState*) = nullptr;
    DWORD(WINAPI* set_state)(DWORD, XiVibration*) = nullptr;
    bool present[4] = {};
    std::chrono::steady_clock::time_point checked[4] = {};
    bool said[4] = {};
    XInputApi() {
        for (const char* dll : {"XInput1_4.dll", "XInput1_3.dll", "XInput9_1_0.dll"}) {
            const HMODULE lib = LoadLibraryExA(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!lib) continue;
            get_state = reinterpret_cast<DWORD(WINAPI*)(DWORD, XiState*)>(reinterpret_cast<void*>(GetProcAddress(lib, "XInputGetState")));
            set_state = reinterpret_cast<DWORD(WINAPI*)(DWORD, XiVibration*)>(reinterpret_cast<void*>(GetProcAddress(lib, "XInputSetState")));
            if (get_state) break;
            set_state = nullptr;
            FreeLibrary(lib);
        }
    }
    // The slot's state, or false with nothing there. An empty slot costs a
    // device scan to ask about, so it's asked once a second.
    bool read(uint32_t slot, XiState* out) {
        if (!get_state || slot >= 4) return false;
        const auto now = std::chrono::steady_clock::now();
        if (!present[slot] && now - checked[slot] < std::chrono::seconds(1)) return false;
        checked[slot] = now;
        const bool was = present[slot];
        present[slot] = get_state(slot, out) == ERROR_SUCCESS;
        if (present[slot] && !said[slot]) {
            said[slot] = true;
            std::printf("qilin_run: controller %u: Windows' XInput slot %u, read directly (SDL didn't list it)\n", slot + 1, slot + 1);
        } else if (was && !present[slot]) {
            said[slot] = false;
            std::printf("qilin_run: controller %u removed\n", slot + 1);
        }
        return present[slot];
    }

    bool vibrate(uint32_t slot, uint16_t left, uint16_t right) {
        if (!set_state || slot >= 4) return false;
        XiState state{};
        if (!present[slot] && !read(slot, &state)) return false;
        XiVibration vibration{left, right};
        const DWORD result = set_state(slot, &vibration);
        if (result == ERROR_DEVICE_NOT_CONNECTED) present[slot] = false;
        return result == ERROR_SUCCESS;
    }

    void stop_rumble() {
        if (!set_state) return;
        XiVibration zero{};
        for (uint32_t slot = 0; slot < 4; ++slot)
            if (present[slot]) set_state(slot, &zero);
    }
};
XInputApi& xinput() {
    static XInputApi api;
    return api;
}
#endif

// Two inputs on one stick axis (controller and keyboard): the larger push wins.
int16_t stronger(int16_t a, int16_t b) { return std::abs(int(a)) >= std::abs(int(b)) ? a : b; }

// Keys a test run holds (hold_key), by scancode.
std::array<bool, SDL_SCANCODE_COUNT> g_held{};

// hold_until_released: what still waits to be let go on each port, the
// buttons' bits and above them (16 up) the analog buttons' and triggers'.
std::array<std::atomic<uint32_t>, Input::kPorts> g_wait_release{};

// The keyboard, as a controller, by the settings' keys (docs/input.md has the defaults).
// `quick`: the keys pressed and let go since the game's last look.
PadState keyboard(const std::array<std::vector<int>, kControlCount>& keys, const std::bitset<512>& quick, bool focused, std::atomic<bool>& alt_enter) {
    PadState k;
    int key_count = 0;
    const bool* key = focused ? SDL_GetKeyboardState(&key_count) : nullptr;
    // Alt+Enter switches full screen (window.cpp): its Enter isn't also the
    // game's Start (Return is Start's key by default), which paused the game
    // or chose a menu entry as the window changed; nor the keypad's Enter
    // (Alt with it switches too), nor Alt+Tab's Tab the game's, where the
    // system lets the game see it as the player leaves.
    const bool alt = key && key_count > SDL_SCANCODE_RALT && (key[SDL_SCANCODE_LALT] || key[SDL_SCANCODE_RALT]);
    // The Enter pressed with Alt stays full screen's until it's let go: Alt
    // let go first, with Enter still down for a moment, was a press of Start.
    const bool enter = key && key_count > SDL_SCANCODE_KP_ENTER && (key[SDL_SCANCODE_RETURN] || key[SDL_SCANCODE_KP_ENTER]);
    if (!enter) alt_enter.store(false, std::memory_order_relaxed);
    else if (alt) alt_enter.store(true, std::memory_order_relaxed);
    const bool not_start = alt_enter.load(std::memory_order_relaxed);
    auto down = [&](Control c) {
        return std::ranges::any_of(keys[c], [&](int s) {
            if (s <= SDL_SCANCODE_UNKNOWN || s >= SDL_SCANCODE_COUNT) return false;
            if (((not_start && (s == SDL_SCANCODE_RETURN || s == SDL_SCANCODE_KP_ENTER)) || (alt && s == SDL_SCANCODE_TAB)) &&
                !g_held[static_cast<size_t>(s)])
                return false;
            return (key && s < key_count && (key[s] || (s < 512 && quick[static_cast<size_t>(s)]))) || g_held[static_cast<size_t>(s)];
        });
    };
    auto axis = [&](Control neg, Control pos) { return int16_t((down(pos) ? 32767 : 0) - (down(neg) ? 32767 : 0)); };
    static constexpr std::pair<Control, uint16_t> kButtons[] = {
        {kCtlUp, kPadUp}, {kCtlDown, kPadDown}, {kCtlLeft, kPadLeft}, {kCtlRight, kPadRight}, {kCtlStart, kPadStart},
        {kCtlBack, kPadBack}, {kCtlLeftThumb, kPadLeftThumb}, {kCtlRightThumb, kPadRightThumb}};
    for (const auto& [c, bit] : kButtons)
        if (down(c)) k.buttons |= bit;
    static constexpr std::pair<Control, PadAnalog> kAnalog[] = {
        {kCtlA, kPadA}, {kCtlB, kPadB}, {kCtlX, kPadX}, {kCtlY, kPadY}, {kCtlWhite, kPadWhite}, {kCtlBlack, kPadBlack},
        {kCtlLeftTrigger, kPadLeftTrigger}, {kCtlRightTrigger, kPadRightTrigger}};
    for (const auto& [c, a] : kAnalog)
        if (down(c)) k.analog[a] = 255;
    k.thumbs[0] = axis(kCtlLeftStickLeft, kCtlLeftStickRight);
    k.thumbs[1] = axis(kCtlLeftStickDown, kCtlLeftStickUp);
    k.thumbs[2] = axis(kCtlRightStickLeft, kCtlRightStickRight);
    k.thumbs[3] = axis(kCtlRightStickDown, kCtlRightStickUp);
    return k;
}

}  // namespace

bool Input::start() {
    if (started_) return true;
    // Controllers stay readable while the window is in the background, so a
    // second screen or a overlay doesn't stop the game seeing them.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        std::printf("qilin_run: no controllers (SDL: %s); the keyboard is controller 1\n", SDL_GetError());
        return false;
    }
    started_ = true;
    // What SDL sees now: every joystick, and whether it knows it as a gamepad
    // (one without a mapping can't be read as a controller). Gamepads are
    // opened here rather than left to their SDL_EVENT_GAMEPAD_ADDED events,
    // so one already connected is there from the first frame; the events
    // that follow for them change nothing (attach skips a known id).
    int count = 0;
    SDL_JoystickID* sticks = SDL_GetJoysticks(&count);
    if (count == 0) std::printf("qilin_run: no controllers connected (one plugged in later is picked up); the keyboard is controller 1\n");
#ifdef _WIN32
    if (count == 0) {
        // What Windows itself reports, so the log says where a controller went missing.
        uint32_t seen = 0;
        XiState st{};
        for (uint32_t slot = 0; slot < 4; ++slot) seen += xinput().read(slot, &st) ? 1 : 0;
        if (!xinput().get_state) std::printf("qilin_run: Windows' XInput couldn't be loaded either\n");
        else if (!seen) std::printf("qilin_run: Windows' XInput reports no controller in any of its four slots\n");
    }
#endif
    for (int k = 0; k < count; ++k) {
        if (SDL_IsGamepad(sticks[k])) attach(uint32_t(sticks[k]));
        else say_unknown(uint32_t(sticks[k]));
    }
    SDL_free(sticks);
#if defined(__linux__) && !defined(__ANDROID__)
    // A controller the account may not read (no udev rules for it) is one
    // SDL never lists: "no controllers" with one plugged in, and no reason.
    if (count == 0) {
        std::string list;
        if (std::FILE* const f = std::fopen("/proc/bus/input/devices", "r")) {  // (no size to read it by)
            char part[4096];
            for (size_t got; (got = std::fread(part, 1, sizeof part, f)) > 0;) list.append(part, got);
            std::fclose(f);
        }
        std::vector<std::string> refused;
        for (const ListedPad& pad : listed_pads(list))
            if (access(("/dev/input/" + pad.event).c_str(), R_OK) != 0 && errno == EACCES && std::ranges::find(refused, pad.name) == refused.end())
                refused.push_back(pad.name);
        for (const std::string& name : refused)
            std::printf("qilin_run: %s is connected, but this account may not read it, so it isn't used; the steam-devices package (or your "
                        "distribution's udev rules for controllers) allows it\n", name.c_str());
    }
#endif
    return true;
}

Input::~Input() {
    stop_rumble();
    for (Port& p : ports_)
        if (p.pad) SDL_CloseGamepad(p.pad);
    if (started_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// Once a joystick: one plugged in while the game ran was passed over
// without a word.
void Input::say_unknown(uint32_t id) {
    if (std::ranges::find(unknown_, id) != unknown_.end()) return;
    unknown_.push_back(id);
    const char* name = SDL_GetJoystickNameForID(SDL_JoystickID(id));
    std::printf("qilin_run: %s isn't known to SDL as a gamepad (no mapping), so it isn't used; a gamecontrollerdb.txt with its mapping, "
                "in the data folder, makes it one\n",
                name ? name : "a joystick");
}

int Input::add_mappings(const std::filesystem::path& file) {
    std::string text;
    std::error_code ec;
    if (!started_ || !std::filesystem::exists(file, ec) || !read_file(file, text)) return -1;
    // (From memory: SDL's own reading of a file gives no reason either.)
    text = text_as_utf8(text);  // (SDL finds no layout in UTF-16, and loses the first one after a UTF-8 mark)
    const int n = SDL_AddGamepadMappingsFromIO(SDL_IOFromConstMem(text.data(), text.size()), true);
    if (n < 0) std::printf("qilin_run: gamecontrollerdb.txt can't be read (SDL: %s)\n", SDL_GetError());
    else std::printf("qilin_run: gamecontrollerdb.txt: %d controller mappings for this system\n", n);
    return n;
}

void Input::attach(uint32_t id) {
    for (const Port& p : ports_)
        if (p.id == id) return;
    for (uint32_t n = 0; n < kPorts; ++n) {
        Port& p = ports_[n];
        if (p.id) continue;
#ifdef _WIN32
        const bool switching_from_fallback = !any_sdl_pad();
#endif
        p.pad = SDL_OpenGamepad(SDL_JoystickID(id));
        if (!p.pad) {
            std::printf("qilin_run: can't open a controller: %s\n", SDL_GetError());
            return;
        }
#ifdef _WIN32
        if (switching_from_fallback) xinput().stop_rumble();
#endif
        p.id = id;
        p.left = p.right = 0;
        apply_rumble(n);  // (the phone's own motor, if it was playing the game's rumble until now)
        SDL_SetGamepadPlayerIndex(p.pad, int(n));  // the player light, where the controller has one
        const char* name = SDL_GetGamepadName(p.pad);
        std::printf("qilin_run: controller %u: %s\n", n + 1, name ? name : "(unnamed)");
        return;
    }
    std::printf("qilin_run: a fifth controller isn't used (the Xbox has four ports)\n");
}

void Input::detach(uint32_t id) {
    for (uint32_t n = 0; n < kPorts; ++n) {
        Port& p = ports_[n];
        if (p.id != id) continue;
        SDL_RumbleGamepad(p.pad, 0, 0, 0);
        SDL_CloseGamepad(p.pad);
        p = Port{};
        std::printf("qilin_run: controller %u removed\n", n + 1);
        // A pad ignored while all four ports were occupied can now take the
        // vacancy. Existing pads keep their ports; no replug is required.
        int count = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&count);
        for (int i = 0; ids && i < count; ++i) attach(uint32_t(ids[i]));
        SDL_free(ids);
        return;
    }
}

void Input::on_event(const SDL_Event& e) {
    // The keyboard still follows focus if gamepad initialization failed.
    if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED || e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        // The motors off while another window is in front, and on again as
        // the game left them when this one is back.
        focused_ = e.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
        for (uint32_t n = 0; n < kPorts; ++n)
            if (ports_[n].left || ports_[n].right) apply_rumble(n);
        if (!focused_) drop_quick();
    }
    quick_press(e);
    if (!started_) return;
    if (e.type == SDL_EVENT_GAMEPAD_ADDED) attach(uint32_t(e.gdevice.which));
    else if (e.type == SDL_EVENT_JOYSTICK_ADDED) {
        if (SDL_IsGamepad(e.jdevice.which)) attach(uint32_t(e.jdevice.which));
        else say_unknown(uint32_t(e.jdevice.which));
    } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) {
        detach(uint32_t(e.gdevice.which));
    } else if (e.type == SDL_EVENT_JOYSTICK_REMOVED) {
        std::erase(unknown_, uint32_t(e.jdevice.which));
        detach(uint32_t(e.jdevice.which));
    }
}

// A key, button or trigger that went down, for one let go again before the
// game looks.
void Input::quick_press(const SDL_Event& e) {
    if (!focused_) return;
    if (e.type == SDL_EVENT_KEY_DOWN) {
        // (Enter with Alt is the window's.)
        if (e.key.repeat || ((e.key.scancode == SDL_SCANCODE_RETURN || e.key.scancode == SDL_SCANCODE_KP_ENTER) && (e.key.mod & SDL_KMOD_ALT))) return;
        const std::lock_guard lock(quick_mutex_);
        quick_keys_.press(size_t(e.key.scancode));
        return;
    }
    Control c = kControlCount;
    uint32_t id = 0;
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        id = uint32_t(e.gbutton.which);
        if (!pad_control_for_button(e.gbutton.button, &c)) return;
    } else if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
               (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) {
        id = uint32_t(e.gaxis.which);
        if (!pad_control_for_axis(e.gaxis.axis, e.gaxis.value, &c)) return;
    } else {
        return;
    }
    const std::lock_guard lock(quick_mutex_);
    // (A tap of Back or Start is the chord filter's to give the game.)
    if (chord_filter_ && (c == kCtlBack || c == kCtlStart)) return;
    for (uint32_t n = 0; n < kPorts; ++n)
        if (ports_[n].id == id && id) quick_pads_[n].press(size_t(c));
}

// What another program or the menu took: no press of the game's.
void Input::drop_quick() {
    const std::lock_guard lock(quick_mutex_);
    quick_keys_.drop();
    for (auto& quick : quick_pads_) quick.drop();
}

bool Input::any_sdl_pad() const {
    for (const Port& p : ports_)
        if (p.pad) return true;
    return false;
}

uint32_t Input::connected_ports() const {
    uint32_t mask = 0;
    for (uint32_t n = 0; n < kPorts; ++n)
        if (connection_id(n)) mask |= 1u << n;
    return mask;
}

uint64_t Input::connection_id(uint32_t port) const {
    if (port >= kPorts) return 0;
    if (port == 0) return uint64_t(1) << 32;  // the keyboard is always on port 1
    const Port& slot = ports_[port];
    if (slot.pad && SDL_GamepadConnected(slot.pad)) return slot.id;
#ifdef _WIN32
    if (!any_sdl_pad()) {
        XiState st{};
        if (xinput().read(port, &st)) return (uint64_t(1) << 32) + port;
    }
#endif
    return 0;
}

bool Input::has_controller(uint32_t port) const {
    if (port >= kPorts) return false;
    if (SDL_Gamepad* const g = ports_[port].pad; g && SDL_GamepadConnected(g)) return true;
#ifdef _WIN32
    if (XiState st{}; !any_sdl_pad() && xinput().read(port, &st)) return true;
#endif
    return false;
}

PadState Input::state(uint32_t port) const {
    PadState s;
    if (port >= kPorts) return s;
    // How far each of the controller's own controls is pressed (map_pad),
    // then each control from the one the settings give it.
    std::array<int32_t, kControlCount> raw{};
    if (SDL_Gamepad* g = ports_[port].pad; g && SDL_GamepadConnected(g)) {
        s.connected = true;
        // Face buttons by position (SDL's south, east, west, north), so the
        // layout is the Xbox's on every controller; on Xbox pads they're A B X Y.
        // The original controller's face buttons are pressure-sensitive; SDL's
        // aren't, so a press is fully pressed.
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b)
            if (Control c{}; pad_control_for_button(b, &c) && SDL_GetGamepadButton(g, SDL_GamepadButton(b))) raw[c] = 32767;
        auto axis = [&](SDL_GamepadAxis a) { return int32_t(SDL_GetGamepadAxis(g, a)); };
        raw[kCtlLeftTrigger] = std::clamp(axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), 0, 32767);
        raw[kCtlRightTrigger] = std::clamp(axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), 0, 32767);
        // SDL's stick y runs positive down.
        const auto stick = [&](SDL_GamepadAxis x, SDL_GamepadAxis y, Control up) {
            raw[up] = std::max(0, -axis(y));
            raw[up + 1] = std::max(0, axis(y));
            raw[up + 2] = std::max(0, -axis(x));
            raw[up + 3] = std::max(0, axis(x));
        };
        stick(SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, kCtlLeftStickUp);
        stick(SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, kCtlRightStickUp);
        std::bitset<kControlCount> down;
        for (uint32_t c = 0; c < kControlCount; ++c) down[c] = raw[c] >= 16384;
        const std::lock_guard lock(quick_mutex_);
        const auto more = quick_pads_[port].look(down, SDL_GetTicks());
        for (uint32_t c = 0; c < kControlCount; ++c)
            if (more[c]) raw[c] = 32767;
        // Back and Start on their way to the settings menu aren't the game's.
        if (chord_filter_) {
            const unsigned shown = chord_filter_(ports_[port].id, (raw[kCtlBack] ? 1u : 0u) | (raw[kCtlStart] ? 2u : 0u));
            raw[kCtlBack] = (shown & 1) ? 32767 : 0;
            raw[kCtlStart] = (shown & 2) ? 32767 : 0;
        }
    }
#ifdef _WIN32
    // No controller through SDL: Windows' XInput slot of the same number.
    // Its buttons' low byte and its sticks are the Xbox controller's own
    // layout (y positive up); the shoulders are White and Black, as above.
    if (XiState xi{}; !any_sdl_pad() && xinput().read(port, &xi)) {
        s.connected = true;
        static constexpr std::pair<Control, uint32_t> kBits[] = {
            {kCtlUp, 0x1}, {kCtlDown, 0x2}, {kCtlLeft, 0x4}, {kCtlRight, 0x8}, {kCtlStart, 0x10}, {kCtlBack, 0x20},
            {kCtlLeftThumb, 0x40}, {kCtlRightThumb, 0x80}, {kCtlWhite, 0x0100}, {kCtlBlack, 0x0200},
            {kCtlA, 0x1000}, {kCtlB, 0x2000}, {kCtlX, 0x4000}, {kCtlY, 0x8000}};
        for (const auto& [c, bit] : kBits) raw[c] = (xi.pad.buttons & bit) ? 32767 : 0;
        // 0-255 up to SDL's range, rounded up so map_pad gives back the same value.
        const auto trigger_raw = [](BYTE v) { return (int32_t(v) * 32767 + 254) / 255; };
        raw[kCtlLeftTrigger] = trigger_raw(xi.pad.left_trigger);
        raw[kCtlRightTrigger] = trigger_raw(xi.pad.right_trigger);
        const auto stick = [&](SHORT x, SHORT y, Control up) {
            raw[up] = std::max(0, int32_t(y));
            raw[up + 1] = std::max(0, -int32_t(y));
            raw[up + 2] = std::max(0, -int32_t(x));
            raw[up + 3] = std::max(0, int32_t(x));
        };
        stick(xi.pad.lx, xi.pad.ly, kCtlLeftStickUp);
        stick(xi.pad.rx, xi.pad.ry, kCtlRightStickUp);
    }
#endif
    if (s.connected) {
        s = map_pad(raw, pad_, pad_held_[port].load(std::memory_order_relaxed));
        s.connected = true;
    }
    pad_held_[port].store(s.buttons, std::memory_order_relaxed);
    if (stick_deadzone_) {  // the controller's sticks (not the keyboard's, added below)
        stick_dead_zone(&s.thumbs[0], &s.thumbs[1], stick_deadzone_);
        stick_dead_zone(&s.thumbs[2], &s.thumbs[3], stick_deadzone_);
    }
    if (!focused_) {  // connected, with nothing held (the keyboard's keys SDL has already let go)
        const bool connected = s.connected;
        s = PadState{};
        s.connected = connected;
    }
    if (port == 0) {
        std::bitset<512> held, quick;
        int count = 0;
        if (const bool* const key = SDL_GetKeyboardState(&count))
            for (int n = 0; n < std::min(count, int(held.size())); ++n) held[size_t(n)] = key[n];
        {
            const std::lock_guard lock(quick_mutex_);
            quick = quick_keys_.look(held, SDL_GetTicks());
        }
        const PadState k = keyboard(keys_, quick, focused_, alt_enter_);
        s.connected = true;
        s.buttons |= k.buttons;
        for (int i = 0; i < 8; ++i) s.analog[i] = std::max(s.analog[i], k.analog[i]);
        for (int i = 0; i < 4; ++i) s.thumbs[i] = stronger(s.thumbs[i], k.thumbs[i]);
    }
    if (port == 0 && focused_) {
        PadState t;
        {
            const std::lock_guard lock(touch_mutex_);
            t = touch_;
        }
        s.buttons |= t.buttons;
        for (int i = 0; i < 8; ++i) s.analog[i] = std::max(s.analog[i], t.analog[i]);
        for (int i = 0; i < 4; ++i) s.thumbs[i] = stronger(s.thumbs[i], t.thumbs[i]);
    }
    if (uint32_t wait = g_wait_release[port].load(std::memory_order_relaxed)) {
        // (Above 30 of 255: XInput's own trigger threshold, so a trigger
        // resting a little pressed counts as let go.)
        uint32_t held = s.buttons;
        for (uint32_t i = 0; i < 8; ++i)
            if (s.analog[i] > 30) held |= 0x10000u << i;
        wait &= held;
        g_wait_release[port].store(wait, std::memory_order_relaxed);
        s.buttons = uint16_t(s.buttons & ~wait);
        for (uint32_t i = 0; i < 8; ++i)
            if (wait & (0x10000u << i)) s.analog[i] = 0;
    }
    return s;
}

void Input::set_touch(const PadState& s) {
    const std::lock_guard lock(touch_mutex_);
    touch_ = s;
}

void hold_until_released() {
    for (auto& wait : g_wait_release) wait.store(0xFFFFFFu, std::memory_order_relaxed);
}

void Input::set_keys(const std::vector<std::string> (&names)[kControlCount]) {
    for (uint32_t c = 0; c < kControlCount; ++c) {
        keys_[c].clear();
        for (const std::string& n : names[c]) {
            const SDL_Scancode s = SDL_GetScancodeFromName(n.c_str());
            if (s != SDL_SCANCODE_UNKNOWN) keys_[c].push_back(int(s));
            else std::printf("qilin_run: no key is called \"%s\" (for %s)\n", n.c_str(), control_label(Control(c)));
        }
    }
}

void Input::try_rumble() {
    try_until_ = SDL_GetTicks() + 400;
    for (uint32_t n = 0; n < kPorts; ++n) apply_rumble(n);
}

void Input::stop_rumble() {
    rumble_paused_ = true;
    try_until_ = 0;
    motor_.set(0);
#ifdef _WIN32
    xinput().stop_rumble();
#endif
    for (Port& port : ports_)
        if (port.pad) {
            SDL_RumbleGamepad(port.pad, 0, 0, 0);
            port.sent_left = port.sent_right = 0;
            port.sent_at = 0;
        }
}

void Input::keep_rumbling() {
    // Asked again well inside SDL's longest (0xFFFF ms): the same speeds
    // only move the end on.
    const uint64_t now = SDL_GetTicks();
    if (try_until_ && now >= try_until_) {
        try_until_ = 0;
        for (uint32_t n = 0; n < kPorts; ++n) apply_rumble(n);
    }
    motor_.keep(now);
    for (uint32_t n = 0; n < kPorts; ++n)
        if (const Port& p = ports_[n]; p.pad && p.sent_at && now - p.sent_at >= 30000) apply_rumble(n, true);
}

void Input::resume_rumble() {
    if (!rumble_paused_) return;
    rumble_paused_ = false;
    for (uint32_t n = 0; n < kPorts; ++n)
        if (ports_[n].left || ports_[n].right) apply_rumble(n);
}

void Input::set_rumble_strength(uint32_t percent) {
    const uint32_t strength = std::min(percent, 100u);
    if (rumble_strength_ == strength) return;
    rumble_strength_ = strength;
    for (uint32_t index = 0; index < kPorts; ++index) {
        const Port& port = ports_[index];
        if (port.left || port.right) apply_rumble(index);
    }
}
void Input::set_stick_deadzone(uint32_t percent) { stick_deadzone_ = std::min(percent, 50u); }

void stick_dead_zone(int16_t* x, int16_t* y, uint32_t percent) {
    const float zone = float(std::min(percent, 50u)) / 100.0f;
    const float fx = float(*x) / 32767.0f, fy = float(*y) / 32767.0f, length = std::sqrt(fx * fx + fy * fy);
    if (length <= zone) {
        *x = *y = 0;
        return;
    }
    const float scale = (length - zone) / (1.0f - zone) / length;
    const auto axis = [&](float v) { return int16_t(std::lround(std::clamp(v * scale * 32767.0f, -32768.0f, 32767.0f))); };
    *x = axis(fx), *y = axis(fy);
}

void Input::set_phone_rumble(bool on) {
    if (std::exchange(phone_rumble_, on) != on) apply_rumble(0);
}

void Input::set_rumble(bool on) {
    if (rumble_on_ == on) return;
    rumble_on_ = on;
    for (uint32_t n = 0; n < kPorts; ++n)
        if (ports_[n].left || ports_[n].right) apply_rumble(n);
}

void Input::rumble(uint32_t port, uint16_t left, uint16_t right) {
    if (port >= kPorts) return;
    Port& slot = ports_[port];
    rumble_paused_ = false;  // the game is running again: it asks
    slot.left = left;
    slot.right = right;
    apply_rumble(port);
}

void Input::apply_rumble(uint32_t port, bool again) {
    Port& slot = ports_[port];
    const bool trying = try_until_ != 0;  // (its own speed, under the menu too)
    const bool on = rumble_on_ && focused_ && (!rumble_paused_ || trying);
    const auto scale = [&](uint16_t speed) { return on ? uint16_t(uint32_t(speed) * rumble_strength_ / 100) : uint16_t(0); };
    constexpr uint16_t kTried = 0xC000;  // a hard knock's, about
    const uint16_t left = scale(trying ? kTried : slot.left), right = scale(trying ? kTried : slot.right);
#ifdef _WIN32
    if (!any_sdl_pad()) {
        xinput().vibrate(port, left, right);
        return;
    }
#endif
    if (port == 0) motor_.set(phone_rumble_ && !slot.pad ? std::max(left, right) : uint16_t(0));
    if (!slot.pad) return;
    // XInputSetState's motors run until the game sets them again (as the
    // XInput path above has them), so the rumble is held as long as SDL
    // allows (its longest, about 65 s) rather than ending after a moment:
    // a game that starts the motors and stops them later felt only a tap.
    constexpr uint32_t kUntilChanged = 0xFFFF;
    if (!again && left == slot.sent_left && right == slot.sent_right && (left || right) == (slot.sent_at != 0)) return;
    SDL_RumbleGamepad(slot.pad, left, right, kUntilChanged);
    slot.sent_left = left, slot.sent_right = right;
    slot.sent_at = left || right ? std::max<uint64_t>(SDL_GetTicks(), 1) : 0;
}

PadState map_pad(const std::array<int32_t, kControlCount>& raw, const PadMap& pad, uint16_t held) {
    PadState s;
    const auto value = [&](Control c) { return pad[c] < kControlCount ? std::clamp(raw[pad[c]], 0, 32768) : 0; };
    static constexpr std::pair<Control, uint16_t> kButtons[] = {
        {kCtlUp, kPadUp}, {kCtlDown, kPadDown}, {kCtlLeft, kPadLeft}, {kCtlRight, kPadRight}, {kCtlStart, kPadStart},
        {kCtlBack, kPadBack}, {kCtlLeftThumb, kPadLeftThumb}, {kCtlRightThumb, kPadRightThumb}};
    // Pressed from halfway, let go below three eighths (a stick or trigger
    // given a button): at one line, one resting near it pressed and let go
    // from frame to frame and skipped a menu's cursor along.
    for (const auto& [c, bit] : kButtons)
        if (value(c) >= ((held & bit) ? 12288 : 16384)) s.buttons |= bit;
    static constexpr std::pair<Control, PadAnalog> kAnalog[] = {
        {kCtlA, kPadA}, {kCtlB, kPadB}, {kCtlX, kPadX}, {kCtlY, kPadY}, {kCtlWhite, kPadWhite}, {kCtlBlack, kPadBlack},
        {kCtlLeftTrigger, kPadLeftTrigger}, {kCtlRightTrigger, kPadRightTrigger}};
    for (const auto& [c, a] : kAnalog) s.analog[a] = uint8_t(std::min(value(c), 32767) * 255 / 32767);
    const auto axis = [&](Control neg, Control pos) { return int16_t(std::clamp(value(pos) - value(neg), -32768, 32767)); };
    s.thumbs[0] = axis(kCtlLeftStickLeft, kCtlLeftStickRight);
    s.thumbs[1] = axis(kCtlLeftStickDown, kCtlLeftStickUp);
    s.thumbs[2] = axis(kCtlRightStickLeft, kCtlRightStickRight);
    s.thumbs[3] = axis(kCtlRightStickDown, kCtlRightStickUp);
    return s;
}

bool pad_control_for_button(int sdl_button, Control* out) {
    switch (sdl_button) {
        case SDL_GAMEPAD_BUTTON_SOUTH: *out = kCtlA; return true;
        case SDL_GAMEPAD_BUTTON_EAST: *out = kCtlB; return true;
        case SDL_GAMEPAD_BUTTON_WEST: *out = kCtlX; return true;
        case SDL_GAMEPAD_BUTTON_NORTH: *out = kCtlY; return true;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: *out = kCtlWhite; return true;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: *out = kCtlBlack; return true;
        case SDL_GAMEPAD_BUTTON_START: *out = kCtlStart; return true;
        case SDL_GAMEPAD_BUTTON_BACK: *out = kCtlBack; return true;
        case SDL_GAMEPAD_BUTTON_DPAD_UP: *out = kCtlUp; return true;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: *out = kCtlDown; return true;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: *out = kCtlLeft; return true;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: *out = kCtlRight; return true;
        case SDL_GAMEPAD_BUTTON_LEFT_STICK: *out = kCtlLeftThumb; return true;
        case SDL_GAMEPAD_BUTTON_RIGHT_STICK: *out = kCtlRightThumb; return true;
        default: return false;
    }
}

bool pad_control_for_axis(int sdl_axis, int value, Control* out) {
    if (value > -16384 && value < 16384) return false;
    const bool negative = value < 0;
    switch (sdl_axis) {
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: *out = kCtlLeftTrigger; return !negative;
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: *out = kCtlRightTrigger; return !negative;
        case SDL_GAMEPAD_AXIS_LEFTX: *out = negative ? kCtlLeftStickLeft : kCtlLeftStickRight; return true;
        case SDL_GAMEPAD_AXIS_LEFTY: *out = negative ? kCtlLeftStickUp : kCtlLeftStickDown; return true;
        case SDL_GAMEPAD_AXIS_RIGHTX: *out = negative ? kCtlRightStickLeft : kCtlRightStickRight; return true;
        case SDL_GAMEPAD_AXIS_RIGHTY: *out = negative ? kCtlRightStickUp : kCtlRightStickDown; return true;
        default: return false;
    }
}

bool gamepad_held() {
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) return false;
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    bool held = false;
    for (int i = 0; ids && i < count && !held; ++i) {
        SDL_Gamepad* g = SDL_GetGamepadFromID(ids[i]);
        if (!g) continue;
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && !held; ++b)
            if (Control c{}; pad_control_for_button(b, &c)) held = SDL_GetGamepadButton(g, SDL_GamepadButton(b));
        for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT && !held; ++a) held = std::abs(int(SDL_GetGamepadAxis(g, SDL_GamepadAxis(a)))) > 8192;
    }
    SDL_free(ids);
    return held;
}

bool hold_key(const std::string& name, bool down) {
    const SDL_Scancode code = SDL_GetScancodeFromName(name.c_str());
    if (code <= SDL_SCANCODE_UNKNOWN || code >= SDL_SCANCODE_COUNT) return false;
    g_held[size_t(code)] = down;
    return true;
}

}  // namespace qilin::platform
