// The settings menu (Dear ImGui over the game's window), as ApbArcade--QilinRecomp and
// PunchOutWii--QilinRecomp have theirs: F1 or Esc, or Back and Start together on a
// controller, open it, and the game pauses under it. Its pages are the
// settings file's sections (platform/settings.hpp); closing it saves them.
// A hint names the keys for the first seconds of a run.
#pragma once

#include "low_battery.hpp"
#include "menu_shortcut.hpp"
#include "menu_touch.hpp"
#include "menu_preview_input.hpp"

#include "frame_times.hpp"
#include <string>
#include <utility>
#include <vector>
#include <mutex>
#include <optional>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "earlier_saves.hpp"
#include "input.hpp"
#include "low_battery.hpp"
#include "mods.hpp"
#include "settings.hpp"
#include "touch_controls.hpp"

// A phone or tablet: the menu without what only a computer has (a window, screens to choose, F keys).
// Defined by hand too, to draw that menu in a test (menu_layout_test.cpp).
#if (defined(QILIN_IOS) || defined(__ANDROID__)) && !defined(QILIN_MENU_HANDHELD)
#define QILIN_MENU_HANDHELD 1
#endif

union SDL_Event;
struct ImDrawList;
struct ImFont;

namespace qilin::gfx {
class Renderer;
struct Overlay;
}
namespace qilin::platform {
class Window;
class Input;
}  // namespace qilin::platform

namespace qilin::ui {

class Menu {
public:
    // `apply` puts settings into effect (the renderer's picture, the sound's
    // volume, the controls); it's called whenever one changes.
    Menu(platform::Window& window, gfx::Renderer& renderer, platform::Settings& settings, std::filesystem::path folder,
         std::function<void(const platform::Settings&)> apply, platform::Input* input = nullptr);
    ~Menu();
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;

    bool ok() const { return ok_; }  // the menu can draw (a window that takes a UI)
    bool open() const { return open_; }
    // Closes the menu, saving its settings, as leaving it does (for the window closing while it's open).
    void close_and_save() { close(); }
    // What was changed so far, the menu staying open: a phone may end an app that isn't in front without a word.
    void keep() {
        if (open_) save();
    }
    bool quit_requested() const { return quit_; }

    // An event from the window, first: true if the menu takes it (the game
    // doesn't see keys and buttons while the menu is up).
    bool handle(const SDL_Event& e);
    // With the menu open, before tick: whether the picture is worth drawing
    // again now (nothing going on in the menu: four times a second).
    bool wants_frame();
    // Builds what's drawn over the next frame shown (the menu, or the hint),
    // or nothing.
    void tick();
    // A frame reached the screen, this long after the last (the counter's);
    // `details` are lines the counter shows under its numbers.
    void frame_shown(double ms, std::vector<std::string> details);
    // Frames between these two aren't counted (the menu's pause).
    void restart_frame_times() { frame_times_.clear(); }
    // The computer slept in the middle of the game: this menu opens, unless
    // the settings say not to.
    void computer_slept();
    // A renderer was made in a lost one's place (gfx::Renderer::renew). Before
    // it, on the lost device still: what the menu has there is given up, and
    // it draws nothing. After it, once the window has shown a frame: made
    // again; false where it can't be yet. Then said to the player, the game
    // paused as after the computer's sleep.
    void let_go();
    bool take_up();
    bool let_go_of() const { return gone_; }
    void card_back(bool another);
    // F9 was pressed since the last call: a capture of the next frames is wanted.
    bool take_capture() { return std::exchange(capture_frames_, false); }
    // Reload (texture packs) was pressed since the last call: the load folder is read again.
    bool take_reload_textures() { return std::exchange(reload_textures_, false); }
    // A line shown bottom left for a few seconds (where the hint goes).
    void banner(std::string text);
    std::function<std::string()> back_up_saves;  // all of them kept (host/save_box.hpp): why not, empty when done
    // For the preview's pictures of the pages: the page to open at, and the
    // screen's scale to lay it out for in place of the window's own (0: that).
    void preview_view(int page, float screen_scale) { want_page_ = page, screen_scale_ = screen_scale; }
    // A phone or tablet: the controls on the screen come up as it is touched (or the preview's --phone).
    void phone();

private:
    friend struct MenuLayoutTest;
    void save();  // the settings, on the files' thread (platform/file_worker.hpp)
    void save_screenshot();  // the last frame shown, as the window shows it but without the menu
    LowBattery low_battery_;
    void saves_section();
    void about_section();
    unsigned game_buttons(uint32_t id, unsigned physical);  // platform::Input::ChordFilter
    std::mutex shortcut_mutex_;  // (the game reads its controller on a thread of its own)
    qilin::MenuShortcut menu_shortcut_;
    platform::Input* input_ = nullptr;
    bool away_ = false, away_seen_ = false;  // the window without the focus, by its events and as tick last saw it
    bool pad_there_ = false;                 // controller 1 connected, as tick last saw it
    const char* pause_why_ = nullptr;        // the menu opened by itself: why
    bool screenshot_wanted_ = false;         // F12, or the display page's button
    std::string last_screenshot_;            // its file's name
    std::string about_note_;
    std::vector<platform::EarlierSave> earlier_;  // as listed when the page was opened
    std::optional<platform::EarlierSave> restore_;
    bool earlier_listed_ = false;
    qilin::MenuPreviewInput preview_input_;
    void toggle();
    void close();
    std::vector<platform::Mod> mods_;  // listed with them
    std::vector<std::string> packed_mods_;
    std::string folder_note_;  // why a folder_button did nothing
    bool letters_ = false;     // the controller's A, B, X and Y count by their letters, as tick last saw it
    std::string report() const;  // what "Copy details for a report" copies
#if !defined(QILIN_MENU_HANDHELD)
    void folder_button(const char* label, const char* folder);  // one in the data folder, made if it isn't there
    void window_sizes();
#endif
    void unknown_pads();
    void easy_controls();
    void take_button(platform::Control from);
    bool shortcut(uint32_t id, bool start, bool down, bool allowed);
    // Controllers read through Windows' XInput directly (Input::direct_pad): what SDL's events give for the others.
    void direct_pads();
    void direct_nav();
    bool direct_held() const;  // a direct controller has a button held, or a stick or trigger pushed
    std::array<platform::PadState, 4> direct_{};  // each port's direct controller as last seen (all released: none)
    std::array<bool, 4> direct_there_{};
    void draw_menu();
    void draw_hint();
    void draw_keys();  // the keyboard's keys by the game's buttons
    bool keys_wanted(uint64_t now) const;
    void draw_frame_times();
    void controls_page();
    void display_page();
    void aspect_combo();
    void game_page();
    void changed();
    bool confirmed_button(const char* label, const char* what, const char* yes);

    void touch_settings();
    // menu_more.inc:
    static constexpr int kMuteCapture = 1000;  // capture_ while the mute's key is awaited (past every control)
    void mute(bool off);
    bool mute_pressed(const SDL_Event& e) const;
    void mute_settings();
    void quick_choices();
    // A controller as the controls page shows it: its sticks (x, y positive up, left then right), its triggers from 0 to 1.
    struct PadView {
        std::string name, pressed;
        std::array<int16_t, 4> sticks{};
        std::array<float, 2> triggers{};
        int battery = -1;  // percent, -1: unknown or on a cable
        bool charging = false, b = false;  // b: held
    };
    void controller_view();
    void stop_trying() {  // however the menu is closed: the controllers are its own again
        if (trying_pads_) end_trying_ = true;
        trying_pads_ = false, try_b_from_ = 0;
    }
    void more_pad_views(std::vector<PadView>* to) const;  // those SDL doesn't list
    void as_the_game_reads(int16_t* x, int16_t* y) const;  // a stick with the settings' dead zone (and sensitivity)
    bool direct_pads_there() const;
    bool arrange(const SDL_Event& e);  // the controls on the screen being moved: an event of it
    void draw_arranging();
    void touch_more();
    platform::TouchLayout touch_layout_now(bool moved) const;
    bool arranging_ = false;        // ... over the game, in place of the menu
    int arranged_ = -1;             // the part held (platform::TouchPart), or -1
    float arranged_x_ = 0, arranged_y_ = 0;  // from the finger to its middle
    uint64_t arranging_finger_ = 0;
    uint32_t touch_felt_ = 0;       // the buttons on the screen that have had their tick (touch_feel)
    bool trying_pads_ = false;      // the controls page shows the sticks: the menu leaves the controllers alone meanwhile
    bool end_trying_ = false;       // ... to be closed as the page is drawn next
    uint64_t try_b_from_ = 0;       // since when B is held in it (0: it isn't)
    uint64_t used_at_ = 0, drawn_at_ = 0;  // wants_frame: when the menu was last used, and drawn
    uint64_t pad_quiet_from_ = 0;   // when pad_quiet_ began (0: it's off)

    // Fingers: the controller drawn on the screen (touch_controls.hpp), and
    // the menu itself (menu_touch.hpp).
    bool finger(const SDL_Event& e);
    void place_touch();             // the layout for the window as it is now
    float touch_unit() const;       // a 160th of an inch, in the window's units
    void menu_finger_input();       // the menu's finger to ImGui, before its frame
    void menu_finger_scroll();      // and what it scrolls, in it
    void draw_touch(ImDrawList* to, const platform::TouchLayout& l, bool whole) const;
    // The page's lists and the tables' buttons, larger where a finger works the menu (finger_menu_).
    bool small_button(const char* label);
    bool list(const char* label, int* value, const char* const names[], int count);
    bool begin_list(const char* label, const char* shown);
    void end_list();
    void finger_rows(bool begin) const;
    // What was last drawn while nothing but the controls was: the same again isn't.
    struct TouchPicture {
        platform::TouchLayout layout;
        platform::TouchControls::Show show = platform::TouchControls::Show::None;
        platform::TouchControls::Stick left, right;
        uint32_t pressed = 0, opacity = 0;
        uint16_t pad = 0;
        bool operator==(const TouchPicture&) const = default;
    };
    platform::TouchControls touch_;
    ImFont* touch_font_ = nullptr;  // one that is sharp at any size (ImGui's own is made of pixels in a small window)
    TouchPicture touch_drawn_;
    qilin::MenuTouch menu_touch_;
    qilin::MenuTouch::Step menu_step_;
    unsigned scroll_window_ = 0;    // the ImGui window the finger scrolls (its id; 0: none yet)
#if defined(QILIN_MENU_HANDHELD)
    bool touch_device_ = true;
#else
    bool touch_device_ = false;
#endif
    bool touch_last_ = false;       // the player's last input was a finger's, not a controller's
    bool finger_menu_ = false;      // the menu was opened by one: laid out for fingers until it closes
    uint64_t touch_try_until_ = 0;  // the controls shown over the menu while their settings change

    float screen_scale_ = 0;        // preview_view's

    bool start_drawing(const gfx::Overlay& o);  // ImGui's part on the renderer's device
    bool gone_ = false;                         // let_go: until take_up
    platform::Window& window_;
    gfx::Renderer& renderer_;
    platform::Settings& s_;
    std::filesystem::path folder_;
    std::function<void(const platform::Settings&)> apply_;
    bool ok_ = false, sdl_backend_ = false, vulkan_backend_ = false;
    bool open_ = false, quit_ = false, close_asked_ = false, peek_ = false, drawing_ = false;
    // The window's full screen as last seen: what the player changes (F11,
    // Alt+Enter, the menu) is kept, a --fullscreen start alone isn't.
    bool window_full_ = false;
    bool focus_next_ = false;  // focus the settings window at the next draw (each visit's first)
    int page_ = 0, want_page_ = -1;  // the page shown, and one a shoulder button asked for
    bool nav_busy_ = false;  // a list, a value, a popup or a binding has the controller: B and the shoulders are theirs
    bool textures_waiting_ = false;  // the last frame's overlay uploads ImGui's textures: the next waits for it
    uint64_t hint_until_ = 0, keys_until_ = 0;
    FrameTimes frame_times_;
    std::vector<std::string> frame_details_;
    int capture_ = -1;            // the control waiting for a key, or -1
    uint64_t capture_until_ = 0;  // when waiting gives up
    bool capture_pad_ = false;    // capture_ waits for a controller's button rather than a key
    bool pad_armed_ = false;      // ... and what was held when it began has been let go
    bool pad_quiet_ = false;      // the menu ignores the controller until the button just taken is let go
    std::string note_;
    bool capture_frames_ = false;
    bool reload_textures_ = false;
    std::string banner_;
    uint64_t banner_until_ = 0;
};

}  // namespace qilin::ui
