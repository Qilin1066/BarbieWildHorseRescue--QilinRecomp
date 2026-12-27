// Controllers, through SDL3's gamepad API, as the Xbox's four controller
// ports. Any controller SDL knows (Xbox, PlayStation, Switch, generic, over
// USB or Bluetooth) is read through its standard layout and mapped onto the
// Xbox controller's: the face buttons, Black and White on the shoulder
// buttons, the triggers, both sticks and the d-pad.
//
// On Windows, when SDL lists no gamepad, Windows' own XInput is read
// directly instead (its four slots as the four ports), so an Xbox-compatible
// controller works whatever SDL makes of it.
//
// Controllers take the lowest free port as they connect, and keep it until
// they're removed. The keyboard also drives port 1 (index 0): merged with
// the controller there, and on its own when no controller is connected, so
// the game can be played without one.
//
// While the game's window lacks the keyboard focus the controllers read as
// idle and their motors rest: a pad used in another program would otherwise
// play the game too (SDL reports controllers in the background, which
// hot-plugging needs). A run with no window never loses the focus.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "phone_motor.hpp"
#include "quick_presses.hpp"
#include "settings.hpp"

union SDL_Event;
struct SDL_Gamepad;

namespace qilin::platform {

// One port's state, in the Xbox's terms (XINPUT_GAMEPAD).
struct PadState {
    bool connected = false;
    uint16_t buttons = 0;        // XINPUT_GAMEPAD_DPAD_UP 0x1, DOWN 0x2, LEFT 0x4, RIGHT 0x8, START 0x10, BACK 0x20,
                                 // LEFT_THUMB 0x40, RIGHT_THUMB 0x80
    uint8_t analog[8] = {};      // A, B, X, Y, BLACK, WHITE, LEFT_TRIGGER, RIGHT_TRIGGER: 0 (released) to 255
    int16_t thumbs[4] = {};      // left x, left y, right x, right y; y is positive up
    bool operator==(const PadState&) const = default;
};

enum PadButton : uint16_t {
    kPadUp = 0x1, kPadDown = 0x2, kPadLeft = 0x4, kPadRight = 0x8, kPadStart = 0x10, kPadBack = 0x20,
    kPadLeftThumb = 0x40, kPadRightThumb = 0x80,
};
enum PadAnalog : uint8_t { kPadA, kPadB, kPadX, kPadY, kPadBlack, kPadWhite, kPadLeftTrigger, kPadRightTrigger };

class Input {
public:
    static constexpr uint32_t kPorts = 4;

    // Starts SDL's gamepad support. False (with a message printed) if it
    // can't; the ports then have the keyboard only.
    Input() = default;
    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;
    bool start();
    ~Input();

    void on_event(const SDL_Event& e);  // connections, removals and the window's focus; the window forwards relevant events

    PadState state(uint32_t port) const;  // as of the last events handled
    uint32_t connected_ports() const;     // bit n: port n has a controller (or the keyboard)
    // A stable identity until the device leaves the port, or zero when absent.
    // Port 1 is always the virtual keyboard and controller combination.
    uint64_t connection_id(uint32_t port) const;
    bool has_controller(uint32_t port) const;  // a controller itself, not the keyboard

    // Rumble, the two motors' speeds from 0 to 65535 (the Xbox's left motor
    // is the low-frequency one). Lasts until changed.
    void rumble(uint32_t port, uint16_t left, uint16_t right);
    void set_rumble(bool on);
    // The settings' rumble strength (0-100 percent of what the game asks
    // for) and stick dead zone (stick_dead_zone, 0-50 percent).
    void set_rumble_strength(uint32_t percent);
    void set_stick_deadzone(uint32_t percent);
    // Every controller's motors run for a moment at the settings' strength,
    // paused or not: how strong that is, felt from the settings menu.
    // keep_rumbling ends it.
    void try_rumble();
    bool focused() const { return focused_; }  // the window has the keyboard focus (always, with no window)
    // The motors stopped while the game stands still (the settings menu, the
    // app in the background, a run ending); resume_rumble starts again what
    // the game last asked for, as its XInputSetState still holds it. Focus
    // lost and regained, and rumble turned off and on, do the same by themselves.
    void stop_rumble();
    // SDL's rumble lasts at most about 65 s: a rumble the game set once and
    // left (as XInput's motors run until changed) is asked for again before
    // then (the window's pump calls this).
    void keep_rumbling();
    // Mappings for controllers SDL doesn't know as gamepads, from a file in
    // the community's gamecontrollerdb.txt format (in the data folder); one
    // already connected is taken up at the next events. How many are for
    // this system, or -1 with none read (a missing file is no error).
    int add_mappings(const std::filesystem::path& file);
    void resume_rumble();
    // The controller drawn on the screen (touch_controls.hpp), as the fingers
    // have it now: added to player 1's, its buttons by their names (the
    // settings' own places for a controller's buttons aren't for these).
    void set_touch(const PadState& s);
    // The phone's own motor plays controller 1's rumble while none is connected (Android).
    void set_phone_rumble(bool on);
    void touch_tick() { motor_.tick(); }  // under a button pressed on the screen
    // The keyboard's keys for each control (SDL's key names).
    void set_keys(const std::vector<std::string> (&names)[kControlCount]);
    void drop_quick();  // presses the menu took: none of them the game's
    // Which of a controller's controls presses each (Settings::pad).
    void set_pad(const PadMap& pad) { pad_ = pad; }
    // What the game may see of a controller's own Back (bit 0) and Start (bit
    // 1), as held now: the settings menu keeps its shortcut from the game
    // (menu_shortcut.hpp). Set before the game reads, called on its threads.
    using ChordFilter = std::function<unsigned(uint32_t id, unsigned physical)>;
    void set_chord_filter(ChordFilter filter) {
        const std::lock_guard lock(quick_mutex_);
        chord_filter_ = std::move(filter);
    }

private:
    struct Port {
        uint32_t id = 0;  // SDL_JoystickID, 0 for none
        ::SDL_Gamepad* pad = nullptr;
        uint16_t left = 0, right = 0;  // rumble asked for (the game's last, held while the motors are off)
        uint16_t sent_left = 0, sent_right = 0;  // what SDL was last told
        uint64_t sent_at = 0;  // SDL's milliseconds when it was told (0: the motors at rest)
    };
    // The motors as asked, scaled, or off (settings, focus, paused); `again`:
    // sent even when it's what SDL was last told (keep_rumbling).
    void apply_rumble(uint32_t port, bool again = false);
    std::vector<uint32_t> unknown_;  // joysticks SDL has no gamepad mapping for, already said so in the log
    void say_unknown(uint32_t id);
    mutable std::atomic<bool> alt_enter_{false};  // the Enter down now was pressed with Alt (full screen's, not Start's)
    std::array<Port, kPorts> ports_{};
    bool started_ = false;
    bool rumble_on_ = true;
    uint64_t try_until_ = 0;  // try_rumble's end, in SDL's milliseconds (0: none under way)
    bool rumble_paused_ = false;  // stop_rumble until resume_rumble or the game's next request
    bool focused_ = true;  // the window has the keyboard focus (true with no window)
    uint32_t rumble_strength_ = 100, stick_deadzone_ = 0;
    std::array<std::vector<int>, kControlCount> keys_;  // SDL scancodes
    PadMap pad_ = default_pad_map();
    mutable std::array<std::atomic<uint16_t>, kPorts> pad_held_{};  // the controller's digital buttons last read (map_pad's held)
    // Presses too short for the game to see (quick_presses.hpp), by the
    // controller's own controls and the keys' scancodes.
    mutable std::mutex quick_mutex_;  // (and the chord filter's)
    mutable std::array<QuickPresses<kControlCount>, kPorts> quick_pads_{};
    mutable QuickPresses<512> quick_keys_;
    ChordFilter chord_filter_;
    mutable std::mutex touch_mutex_;  // (on iPadOS the events' thread isn't the game's)
    PadState touch_;
    PhoneMotor motor_;
    bool phone_rumble_ = false;
    void quick_press(const SDL_Event& e);
    void attach(uint32_t id);
    void detach(uint32_t id);
    bool any_sdl_pad() const;  // a gamepad is open through SDL (Windows' XInput is read directly only when none is)
};

// A controller's state from how far each of its own controls is pressed
// (`raw`, 0 to 32768: a button 0 or 32767, a trigger or one direction of a
// stick its travel), each control taking the one `pad` gives it. A button
// is down from halfway, and let go below three eighths so one resting near
// halfway doesn't chatter (`held`: the buttons pressed before); the face
// buttons and triggers read 0-255; each stick axis is its positive
// direction less its negative one.
PadState map_pad(const std::array<int32_t, kControlCount>& raw, const PadMap& pad, uint16_t held = 0);
// The controller's control an SDL gamepad button is (SDL_GamepadButton), or
// false for one the Xbox controller doesn't have.
bool pad_control_for_button(int sdl_button, Control* out);
// The control an SDL gamepad axis (SDL_GamepadAxis) pushed to `value` is,
// once past halfway: a trigger or a stick's direction (SDL's y is down).
bool pad_control_for_axis(int sdl_axis, int value, Control* out);
// A connected controller has a button down, or a trigger or stick pushed
// beyond a quarter of its travel.
bool gamepad_held();
// Every button and trigger held now, on every port, reads as let go until
// it is (the settings menu just closed by a press: Start, or A on Close,
// was the game's too as it resumed, and paused it or chose in its menus).
// Each on its own: one that never rests (a worn trigger) doesn't hold the
// others back. The sticks are read as they are.
void hold_until_released();

// A key held as if on the keyboard (a test run's script presses the game's
// keys this way): `name` is SDL's name for it ("Return", "Space", "W",
// "Keypad 4"). False if SDL knows no such key.
bool hold_key(const std::string& name, bool down);

// A stick's dead zone, round: within `percent` (0-50) of its travel from
// the centre it reads as the centre; beyond, the rest of its travel is
// stretched over the whole range, so a stick pushed fully still reads fully.
void stick_dead_zone(int16_t* x, int16_t* y, uint32_t percent);

}  // namespace qilin::platform
