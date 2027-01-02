// The game's window, through SDL3. It holds no Vulkan state: the renderer
// asks it for the instance extensions a surface needs, Vulkan's loader entry
// point (so the renderer and SDL load the same library) and the surface.
//
// SDL's events are pumped from the thread that created the window, which is
// the game's main thread: macOS takes events only on the process's first
// thread, and the runtime runs the game there.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "window_place.hpp"

struct SDL_Window;
union SDL_Event;

namespace qilin::platform {

class Input;

class Window {
public:
    // A window for a picture of the given dimensions, scaled to fit the
    // main display, ready for a Vulkan surface. Returns null on failure.
    // `hidden`: never shown (nor focused), for checks run without a person:
    // it is drawn and presented to all the same.
    // `place_file`: where the window's place and size are kept between runs
    // (window_place.hpp); empty: it opens in the middle of the main display.
    static std::unique_ptr<Window> create(const std::string& title, uint32_t width, uint32_t height, bool fullscreen,
                                          std::string* error, bool hidden = false, const std::filesystem::path& place_file = {});
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    std::vector<const char*> vulkan_instance_extensions() const;  // what a surface needs, valid while the window lives
    void* vulkan_loader() const;                                   // PFN_vkGetInstanceProcAddr, as SDL loaded it
    uint64_t create_surface(void* instance, std::string* error) const;  // a VkSurfaceKHR, 0 on failure

    // The drawable area in pixels. Either output may be null.
    void pixel_size(uint32_t* width, uint32_t* height) const;
    bool minimized() const;
    // The game and its sound wait (its menu is open): the screen may go off (screen_rest.hpp). Any thread.
    void set_waiting(bool waiting) { waiting_ = waiting; }
    // The phone or tablet saves its battery (power_saving.hpp; looked at every five seconds). Any thread.
    bool saves_power() const { return saves_power_; }
    bool on_battery() const { return on_battery_; }  // a computer's (looked at as often; any thread)
    void hide();  // the end: gone from the screen at once, while saving goes on. The window's thread.
    // It is too hot to go on as it is (looked at as often). Any thread.
    bool hot() const { return hot_; }
    // The shape (width / height) of the desktop on the display the window is
    // on, or of the main display before there's a window; 0 if unknown.
    float screen_aspect() const;
    // The refresh rate of the screen the window is on, in Hz (0: not known).
    float refresh_rate() const;
    static float main_screen_aspect();

    // Dispatches this window's events and process-wide events to input
    // and then the hook. The hook can consume keys and buttons. Closing
    // this window or quitting the process always requests runtime shutdown.
    // On desktop, F11 and Alt+Enter toggle fullscreen.
    void pump(Input* input = nullptr, const std::function<bool(const SDL_Event&)>& hook = {});
    // The mouse pointer is hidden over the window once the mouse has rested
    // a few seconds (it lay over the picture for the whole game, in full
    // screen too), and is back as it moves. `on`: kept, for the settings menu.
    void keep_pointer(bool on) { keep_pointer_ = on; }
    // F11, or Alt with either Enter key: the keys that switch full screen.
    static bool fullscreen_keys(const SDL_Event& e);
    // The screens by name, the one the window is on in *current (-1: not
    // known), for the settings menu; none where there's no choice (phones).
    std::vector<std::string> screens(int* current) const;
    // Steam's game mode (gamescope) shows every window over the whole screen, a smaller one enlarged and blurred, and only
    // pretends to change the screen's mode: there the settings' full screen is the desktop's alone, and left as it is.
    static bool in_game_mode() {
#if defined(__linux__) && !defined(__ANDROID__)
        const char* const desktop = std::getenv("XDG_CURRENT_DESKTOP");
        const char* const gamescope = std::getenv("GAMESCOPE_WAYLAND_DISPLAY");
        return (desktop && std::string_view(desktop) == "gamescope") || (gamescope && *gamescope);
#else
        return false;
#endif
    }
    bool fullscreen() const;
    // Asked for from any thread, done by the next pump (a refusal is logged).
    // Never done from the game's: a window's change from another thread waits
    // for the window's own, which waits for the processor the game's holds, and
    // the game stood still for good.
    void request_fullscreen(bool on);
    void request_screen(int index) { screen_wanted_ = index; }  // by screens' order; full screen stays full screen there
    // The system refused one of these since the last call (for the menu's note).
    bool take_refused() { return refused_.exchange(false); }
    // The largest picture the window can have on its screen with its borders, in the window's own units; false: not known.
    bool room(int* width, int* height) const;
    void request_size(int width, int height) { size_requested_ = uint64_t(uint32_t(height)) << 32 | uint32_t(width); }  // applied by pump()
    // Full screen at a refresh that is a whole multiple of 60 Hz, where the
    // desktop's isn't and the screen has one at its size.
    void request_even_refresh(bool on) { even_wanted_ = on; }
    // F11, Alt+Enter or request_fullscreen switched full screen since the last call: true once,
    // with *on what was asked for (the window may still be on its way), so
    // the setting can follow it.
    bool take_fullscreen_switch(bool* on);
    ::SDL_Window* sdl() const { return window_; }
    bool quit_requested() const { return quit_; }

#if defined(QILIN_IOS)
    // iPadOS allows no GPU work in the background: from SDL's "will enter
    // background" (the app no longer in front: Control Centre, a call, the
    // home screen) until "did enter foreground" this is true, and the game
    // parks (d3d.cpp). The system's callbacks reach SDL on the main thread
    // while the game draws on its own; "did enter background" waits (a
    // second at most) for the game to say it has parked, with set_parked,
    // calling `pause` between its looks: the drawing thread may need what
    // the main thread holds to get there (the guest's processor, d3d.cpp).
    // Until one is set nothing draws, and nothing is waited for.
    bool in_background() const;
    void set_parked(bool parked);
    void set_park_pause(void (*pause)());
#else
    // Android: called with true as the app goes to the background and false
    // as it comes back, on the thread that pumps. In between SDL holds that
    // thread inside pump (SDL_HINT_ANDROID_BLOCK_ON_PAUSE), and with it the
    // guest's processor, so the game stands still without parking. No
    // desktop sends these events.
    void set_away(void (*away)(bool));
    // True once after Android gave the window another surface. Any thread.
    bool take_new_surface();
    // GameActivity's surfaceCreated says so, after SDL's own (nativeSurface, window.cpp). SDL's "did enter
    // foreground" does too, but a pause and its end queued between two pumps cancel each other out.
    static void surface_replaced();
#endif
    // The system said since the last call that it is short of memory. Any thread.
    bool take_low_memory();

private:
    Window() = default;
    std::atomic<bool> waiting_{false}, saves_power_{false}, hot_{false};
    ::SDL_Window* window_ = nullptr;
#if defined(__APPLE__) && !defined(QILIN_IOS)
    void* metal_view_ = nullptr;  // SDL's, made with the window
    bool vulkan_held_ = false;    // the Vulkan library, held past the view's making
#endif
    bool quit_ = false;
    enum class Full { None, Off, On };
    std::atomic<Full> fullscreen_wanted_{Full::None}, fullscreen_switched_{Full::None};  // (request_fullscreen, take_fullscreen_switch)
    std::atomic<int> screen_wanted_{-1};      // request_screen
    std::atomic<bool> refused_{false};        // take_refused
    std::atomic<bool> even_wanted_{false};    // request_even_refresh
    bool set_fullscreen(bool on);     // on the window's thread, as those below; false if the system refused (logged)
    bool move_to_screen(int index);
    std::atomic<bool> keep_pointer_{false};
    uint64_t pointer_until_ = 0;  // SDL's milliseconds: the pointer shows until then
    bool focus_checked_ = false;
    // The window's place as kept (note_place), and whether it's the player's
    // (from the file, or moved since) or only where the window opened by
    // itself. seen_: the last look's, and since when it's so.
    void note_place();
    std::filesystem::path place_file_;
    WindowPlace place_, seen_;
    bool place_kept_ = false;
    uint64_t seen_at_ = 0;
    bool take_full_mode();           // full screen's mode, chosen for the screen the window is on now
    uint32_t mode_screen_ = 0, moved_screen_ = 0;  // (SDL_DisplayID) the screen it was chosen for; the one the window was last seen on
    uint64_t moved_at_ = 0;
    bool even_refresh_ = false;   // as pump last applied it
    uint32_t place_display_ = 0;  // SDL's display id, maximised or full screen
    std::atomic<uint64_t> size_requested_{0};  // width, and height in the upper half
    void apply_size(int width, int height);    // the window's thread
    std::atomic<bool> on_battery_{false};
};

}  // namespace qilin::platform
