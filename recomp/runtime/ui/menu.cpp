#include "menu.hpp"

#include <array>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "audio_out.hpp"
#include "file_worker.hpp"
#include "device_lost.hpp"
#include "gfx.hpp"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_vulkan.h"
#include "imgui_internal.h"
#include "input.hpp"
#include "refused_text.hpp"
#include "menu_language.hpp"
#include "menu_scale.hpp"
#include "menu_rest.hpp"
#include "menu_widgets.hpp"
#include "mute_button.hpp"
#include "pad_words.hpp"
#include "path.hpp"
#include "quick_choice.hpp"
#include "screenshot_name.hpp"
#include "texture.hpp"
#include "window.hpp"

#ifndef QILIN_VERSION
#define QILIN_VERSION "?"
#endif

namespace qilin::ui {

namespace ImGui = qilin::widgets;  // (each text shown is said in the menu's language)

namespace {

// A key as the player's keyboard layout names it: the settings keep SDL's
// scancode names (the key's place on a US keyboard), which on AZERTY or
// QWERTZ name another key than the one written on it.
std::string key_label(const std::string& scancode_name) {
    const SDL_Scancode scancode = SDL_GetScancodeFromName(scancode_name.c_str());
    if (scancode == SDL_SCANCODE_UNKNOWN) return scancode_name;
    const char* name = SDL_GetKeyName(SDL_GetKeyFromScancode(scancode, SDL_KMOD_NONE, false));
    if (!name || !*name) return scancode_name;
    // A letter the menu's font doesn't have (a Russian or Greek layout's: all
    // of them showed as "?", the same for every key): the key's place on a
    // US keyboard instead.
    if (ImGui::GetCurrentContext())
        if (const auto& fonts = ImGui::GetIO().Fonts->Fonts; !fonts.empty()) {
            const char* p = name;
            while (const Uint32 c = SDL_StepUTF8(&p, nullptr))
                if (c > 0xFFFF || !fonts[0]->IsGlyphInFont(ImWchar(c))) return scancode_name;
        }
    return name;
}

// The next item on the last one's line if `width` more fits there, else on
// the next line (it ran off the right of a narrow window).
void beside(float width) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) ImGui::SameLine();
}
float button_width(const char* label) { return ImGui::width_of(label) + 2 * ImGui::GetStyle().FramePadding.x; }
// A radio button's or checkbox's: its square and its label.
float box_width(const char* label) { return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::width_of(label); }

// Greyed text, wrapped at the window's edge (TextDisabled ran off it).
void dim(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}
// The same about the item before, beside it where it fits.
void dim_beside(const char* text) {
    beside(ImGui::CalcTextSize(text).x);
    dim(text);
}
void warn(const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.85f, 0.4f, 1));
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

VkFormat g_format = VK_FORMAT_UNDEFINED;  // the window's, which ImGui's pipeline info points at while it lives
ImGui_ImplVulkan_PipelineInfo g_main_pipeline{};  // as given at the start, made again for a new format

void check_vk(VkResult r) {
    if (r == VK_SUCCESS) return;
    std::fprintf(stderr, "qilin: Vulkan error %d in the settings menu\n", int(r));
    gfx::overlay_failed(int(r));
}

#if defined(QILIN_IOS)
constexpr const char* kHint = "Controller: Back + Start (keyboard: F1 or Esc): settings";
#elif defined(QILIN_MENU_HANDHELD)
constexpr const char* kHint = "Back (controller: Back + Start): settings";
#else
constexpr const char* kHint = "F1 or Esc (controller: Back + Start): settings";
#endif
constexpr const char* kTouchHint = "Touch the screen for the controls; the cog at the top opens the settings (controller: Back + Start)";

// The control a controller's own button is, or -1.
int pad_control(int button) {
    platform::Control c{};
    return platform::pad_control_for_button(button, &c) ? int(c) : -1;
}
bool pad_held() { return platform::gamepad_held(); }

// A controller's button, as the controller calls it.
const char* pad_label(platform::Control c) {
    // (The first four letters: what the player's own controller has there.)
    const std::array kFaces{platform::kCtlA, platform::kCtlB, platform::kCtlX, platform::kCtlY};
    if (const auto* words = qilin::text::g_buttons.load(std::memory_order_relaxed))
        for (std::size_t i = 0; i < kFaces.size(); ++i)
            if (c == kFaces[i] && words->faces[i]) return words->faces[i];
    return platform::control_label(c);
}
#if defined(QILIN_MENU_HANDHELD)
constexpr const char* kCloseLabel = "Close";
constexpr const char* kDisplayDefaults = "Every setting on this page goes back to its default.";
#else
constexpr const char* kCloseLabel = "Close (Esc)";
constexpr const char* kDisplayDefaults = "Every setting on this page but full screen goes back to its default.";
#endif

#if !defined(QILIN_MENU_HANDHELD)
// A folder as an address the system opens (in its file manager).
std::string folder_url(const std::filesystem::path& folder) {
    std::error_code ec;
    const std::filesystem::path whole = std::filesystem::absolute(folder, ec);
    const std::u8string path = (ec ? folder : whole).generic_u8string();
    std::string url = path.starts_with(u8'/') ? "file://" : "file:///";
    for (const char8_t ch : path) {
        const uint8_t c = uint8_t(ch);
        if (c < 128 && (std::isalnum(c) || std::string_view("/:._-~").contains(char(c)))) {
            url += char(c);
        } else {
            char hex[4];
            std::snprintf(hex, sizeof hex, "%%%02X", unsigned(c));
            url += hex;
        }
    }
    return url;
}
#endif

struct Language {
    uint32_t value;
    const char* name;
};
// The console's languages the disc has string tables for. This US build always loads
// the US English table; the runtime gives it the one asked for here instead
// (host/game_hooks.cpp). The disc's Dutch and UK English tables have no console
// language. The voices are English whatever the text.
constexpr Language kLanguages[] = {{1, "English"}, {3, "Deutsch"}, {4, "Fran\xc3\xa7" "ais"}, {5, "Espa\xc3\xb1ol"}, {6, "Italiano"}};

// The display's own scale, less what the window's units already have of it (macOS, Wayland).
float shown_scale(SDL_Window* window, float screen_scale) {
    const float shown = SDL_GetWindowDisplayScale(window), density = SDL_GetWindowPixelDensity(window);
    return screen_scale > 0 ? screen_scale : shown > 0 && density > 0 ? shown / density : 1.0f;
}

// The menu's look at a scale of ImGui's own. `fingers`: rows a finger can hit.
void set_menu_scale(float scale, bool fingers = false) {
    auto& current = ImGui::GetStyle();
    if (current.FontScaleMain == scale && (current.TouchExtraPadding.y > 0) == fingers) return;
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    // The explanations beside the settings: ImGui's grey for them was hard to
    // read over a bright picture showing through.
    style.Colors[ImGuiCol_TextDisabled] = ImVec4(0.72f, 0.72f, 0.72f, 1.0f);
    if (fingers) {
        style.FramePadding = ImVec2(9, 10);
        style.ItemSpacing = ImVec2(9, 8);
        style.TouchExtraPadding = ImVec2(4, 4);
        style.GrabMinSize = 26;
        style.ScrollbarSize = 18;
    }
    style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
    current = style;
}
void apply_menu_size(SDL_Window* window, unsigned percent, float screen_scale = 0, bool fingers = false) {
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window, &width, &height) || width <= 0 || height <= 0) return;
    set_menu_scale(menu_scale(float(width), float(height), shown_scale(window, screen_scale), percent), fingers);
}

}  // namespace

Menu::Menu(platform::Window& window, gfx::Renderer& renderer, platform::Settings& settings, std::filesystem::path folder,
           std::function<void(const platform::Settings&)> apply, platform::Input* input)
    : window_(window), renderer_(renderer), s_(settings), folder_(std::move(folder)), apply_(std::move(apply)) {
    input_ = input;
    qilin::text::choose_language(s_.menu_language);
    pad_there_ = input_ && input_->has_controller(0);
    window_full_ = window_.fullscreen();
    gfx::Overlay o;
    if (!renderer_.overlay(o)) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // no layout file: the settings are wildhorserescue.ini
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    apply_menu_size(window_.sdl(), s_.menu_size);
    if (touch_device_) phone();
    if (!ImGui_ImplSDL3_InitForVulkan(window_.sdl())) return;
    // Every controller works the menu, not only the first one SDL lists
    // (which can be a virtual pad, or a wheel's base).
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    sdl_backend_ = true;
    if (!start_drawing(o)) return;
    ok_ = true;
    if (input_) input_->set_chord_filter([this](uint32_t id, unsigned physical) { return game_buttons(id, physical); });
    // (Only the first time: it lay over the picture at every start.)
    if (std::exchange(s_.first_start, false)) hint_until_ = SDL_GetTicks() + 10000;
}

bool Menu::start_drawing(const gfx::Overlay& o) {
    g_format = VkFormat(o.format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = static_cast<VkInstance>(o.instance);
    info.PhysicalDevice = static_cast<VkPhysicalDevice>(o.physical_device);
    info.Device = static_cast<VkDevice>(o.device);
    info.QueueFamily = o.queue_family;
    info.Queue = static_cast<VkQueue>(o.queue);
    info.PipelineCache = static_cast<VkPipelineCache>(o.pipeline_cache);  // (the game's own, on disk: the menu's shaders are compiled once)
    info.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    info.MinImageCount = std::max<uint32_t>(2, o.min_images);
    info.ImageCount = std::max(info.MinImageCount, o.images);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = VkPipelineRenderingCreateInfo{};
    info.PipelineInfoMain.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g_format;
    info.CheckVkResultFn = check_vk;
    g_main_pipeline = info.PipelineInfoMain;
    vulkan_backend_ = ImGui_ImplVulkan_Init(&info);
    return vulkan_backend_;
}

// ImGui's textures are made again from its own copy of their texels: its
// backend marks them as wanted as it lets them go.
void Menu::let_go() {
    if (!ok_ || gone_) return;
    renderer_.set_overlay({});
    renderer_.finish_overlay();
    drawing_ = textures_waiting_ = false;
    if (vulkan_backend_) ImGui_ImplVulkan_Shutdown();
    vulkan_backend_ = false;
    gone_ = true;
}
bool Menu::take_up() {
    gfx::Overlay o;
    if (!gone_ || !renderer_.overlay(o) || !start_drawing(o)) return false;
    gone_ = false;
    return true;
}
void Menu::card_back(bool another) {
    const char* const said = another ? "The graphics card stopped or is gone: another one draws now, and the game goes on where it was."
                                     : "The graphics card stopped and was started again: the game goes on where it was. If it happens often, update its driver.";
#if !defined(QILIN_MENU_HANDHELD)
    if (ok_ && !open_ && s_.pause_asleep) {
        toggle();
        pause_why_ = said;
        return;
    }
#endif
    banner(said);
}

Menu::~Menu() {
    if (input_) input_->set_chord_filter({});
    renderer_.set_overlay({});
    if (vulkan_backend_) {
        gfx::Overlay o;
        if (renderer_.overlay(o)) vkDeviceWaitIdle(static_cast<VkDevice>(o.device));
        ImGui_ImplVulkan_Shutdown();
    }
    if (sdl_backend_) ImGui_ImplSDL3_Shutdown();
    if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
}

namespace {
// Android's Back, which the window keeps from ending the game (window.cpp):
// it opens and closes the menu, as Esc does.
bool android_back([[maybe_unused]] const SDL_Event& e) {
#if defined(__ANDROID__)
    return e.key.key == SDLK_AC_BACK;
#else
    return false;
#endif
}
}  // namespace

void Menu::changed() {
    if (apply_) apply_(s_);
}

// Back and Start together open the menu; the game sees neither of them then
// (menu_shortcut.hpp).
unsigned Menu::game_buttons(uint32_t id, unsigned physical) {
    const std::lock_guard lock(shortcut_mutex_);
    return menu_shortcut_.game_buttons(id, physical, SDL_GetTicks());
}

bool Menu::handle(const SDL_Event& e) {
    if (!ok_) return false;
    if (open_ && stirs(e, trying_pads_)) used_at_ = SDL_GetTicks();
    if (open_ && arranging_ && arrange(e)) return true;
    if (e.type == SDL_EVENT_LOCALE_CHANGED && s_.menu_language == 0) qilin::text::choose_language(0);
    switch (e.type) {
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: return finger(e);
        // (SDL gives a finger as the mouse too: it would press everything twice.)
        case SDL_EVENT_MOUSE_MOTION:
            if (e.motion.which == SDL_TOUCH_MOUSEID) return open_;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.which == SDL_TOUCH_MOUSEID) return open_;
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: touch_last_ = false; break;
        default: break;
    }
    if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) away_ = true;
    else if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) away_ = false;
    const bool lost_focus = e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
                            e.type == SDL_EVENT_DID_ENTER_BACKGROUND;
    if (lost_focus) {
        const std::lock_guard lock(shortcut_mutex_);
        menu_shortcut_.clear();
        preview_input_.clear();
        touch_.release();
        menu_touch_.cancel();
        if (input_) input_->set_touch({});
    }
    const bool sync_backend = e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
                              e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
                              e.type == SDL_EVENT_WINDOW_FOCUS_LOST;
    if (sync_backend) ImGui_ImplSDL3_ProcessEvent(&e);
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND)
        ImGui::GetIO().AddFocusEvent(false);
    if (e.type == SDL_EVENT_GAMEPAD_REMOVED || e.type == SDL_EVENT_GAMEPAD_REMAPPED) {
        const std::lock_guard lock(shortcut_mutex_);
        menu_shortcut_.remove(e.gdevice.which);
    }

    bool pad_shortcut = false;
    if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
        (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK || e.gbutton.button == SDL_GAMEPAD_BUTTON_START)) {
        const std::lock_guard lock(shortcut_mutex_);
        pad_shortcut = menu_shortcut_.button(e.gbutton.which, e.gbutton.button == SDL_GAMEPAD_BUTTON_START,
                                             e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, open_,
                                             !peek_ && !preview_input_.waiting() && capture_ < 0 && !trying_pads_, SDL_GetTicks());
    }
    if (capture_ >= 0 && lost_focus) {
        capture_ = -1;
        note_ = "Binding cancelled: the window lost focus.";
    }
    const auto preview_event = preview_input_.update(e, peek_);
    if (preview_event.reveal) {
        peek_ = false;
        auto& io = ImGui::GetIO();
        io.ClearEventsQueue();
        io.ClearInputKeys();
        io.ClearInputMouse();
    }
    if (preview_event.consume) return true;
    if (mute_pressed(e)) {
        mute(!s_.muted);
        return true;
    }
    // Setting a control's controller button: the next button, trigger or
    // stick direction pressed, once what was held as it began (the button
    // that chose it) is let go (tick). Escape gives up.
    if (capture_ >= 0 && capture_pad_) {
        platform::Control from{};
        const bool pressed = pad_armed_ && ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && platform::pad_control_for_button(e.gbutton.button, &from)) ||
                                            (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && platform::pad_control_for_axis(e.gaxis.axis, e.gaxis.value, &from)));
        if (pressed) {
            const auto c = platform::Control(capture_);
            const platform::Control before = s_.pad[c];
            note_.clear();
            for (uint32_t other = 0; other < platform::kControlCount; ++other)
                if (other != uint32_t(c) && s_.pad[other] == from && from != before)
                    note_ = std::string(pad_label(from)) + " moved here from " + platform::control_label(platform::Control(other)) +
                            ", which takes " + pad_label(before) + ".";
            platform::bind_pad(s_, c, from);
            capture_ = -1;
            pad_quiet_ = true;  // (ImGui would take the button still held as a press)
            changed();
            return true;
        }
        if (e.type == SDL_EVENT_KEY_DOWN) {
            if (!e.key.repeat && e.key.scancode == SDL_SCANCODE_ESCAPE) capture_ = -1, note_ = "Unchanged.";
            return true;
        }
    }
    // Setting a control's key: the next key pressed (Escape gives up).
    if (capture_ >= 0 && !capture_pad_ && e.type == SDL_EVENT_KEY_DOWN) {
        if (SDL_GetTicks() >= capture_until_) {
            capture_ = -1;
            note_ = "Nothing was pressed: unchanged.";
            return true;
        }
        if (!e.key.repeat) {
            const char* name = SDL_GetScancodeName(e.key.scancode);
            if (e.key.scancode == SDL_SCANCODE_ESCAPE) {
                capture_ = -1, note_ = "Unchanged.";
            } else if (name && *name && !platform::key_reserved(name)) {
                const std::string key = name;
                note_.clear();
                // In any case, as the keys are read ("a = space" written by
                // hand was left on A, and Space then pressed both).
                const auto same = [&](const std::string& k) {
                    return std::ranges::equal(k, key, [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); });
                };
                for (uint32_t c = 0; c < platform::kControlCount; ++c) {  // a key presses one control
                    auto& list = s_.keys[c];
                    if (std::erase_if(list, same) && int(c) != capture_)
                        note_ = key + " moved here from " + platform::control_label(platform::Control(c)) + ".";
                }
                if (capture_ == kMuteCapture) {
                    s_.mute_key = key;
                } else {
                    if (same(s_.mute_key)) s_.mute_key.clear(), note_ = key_label(key) + " moved here from Mute.";
                    s_.keys[capture_].push_back(key);
                }
                capture_ = -1;
                changed();
            }
        }
        return true;
    }
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            // Give an active editor or popup the first chance to handle Escape.
            if (e.key.key == SDLK_ESCAPE && open_ &&
                (ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))) break;
            if (!e.key.repeat && (e.key.key == SDLK_F1 || e.key.key == SDLK_ESCAPE || android_back(e))) {
                toggle();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F3) {  // the frame rate counter, kept in the settings
                s_.performance_overlay = !s_.performance_overlay;
                save();
                return true;
            }
            // A screenshot, unless the player has given a control that key.
            if (!e.key.repeat && e.key.key == SDLK_F12 &&
                std::ranges::none_of(s_.keys, [](const std::vector<std::string>& keys) {
                    return std::ranges::any_of(keys, [](const std::string& k) { return SDL_GetScancodeFromName(k.c_str()) == SDL_SCANCODE_F12; });
                })) {
                screenshot_wanted_ = true;
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F9) {  // a capture of the next frames, for a report
                capture_frames_ = true;
                return true;
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            // Back and Start together (alone they're the game's); with the
            // menu open, Start alone closes it too.
            if (pad_shortcut) {
                toggle();
                return true;
            }
            break;
        }
        default: break;
    }
    // F11 and Alt+Enter switch full screen with the menu up too, as its
    // Full screen entry says (the window does it: window.cpp). They aren't
    // ImGui's: its Enter also pressed the item the keyboard was on.
    if (platform::Window::fullscreen_keys(e)) return false;
    if (e.type == SDL_EVENT_KEY_DOWN && (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) && (e.key.mod & SDL_KMOD_ALT)) return open_;  // held: its repeats
    // (A key held since before the menu or a question came up only repeats: ImGui would take that for a new press, and
    // answer. It makes its own repeats of the keys it has seen pressed.)
    const bool repeated = e.type == SDL_EVENT_KEY_DOWN && e.key.repeat;
    if (!repeated && !sync_backend && (open_ || e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED))
        ImGui_ImplSDL3_ProcessEvent(&e);
    if (!open_) return false;
    switch (e.type) {  // the game doesn't see input while the menu is up
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: return true;
        default: return false;
    }
}

void Menu::toggle() {
    if (open_) {
        close();
        return;
    }
    open_ = true;
    used_at_ = SDL_GetTicks();
    finger_menu_ = touch_last_ || (touch_device_ && !(input_ && input_->has_controller(0)));
    touch_.release();
    if (input_) input_->set_touch({});
    pause_why_ = nullptr;
    earlier_listed_ = false;
    nav_busy_ = true;  // (the press that opened it isn't also B or a shoulder button's)
    window_.keep_pointer(true);  // (hidden over the game while the mouse rests: window.cpp)
    focus_next_ = true;  // (see draw: the window is focused at each visit's first frame)
    hint_until_ = 0;
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
    ImGui::GetIO().ClearInputMouse();
}

void Menu::close() {
    // (Saved from the window as it was, a one-off --fullscreen became
    // fullscreen = on for every start after.)
    if (const bool full = window_.fullscreen(); full != window_full_ && !platform::Window::in_game_mode()) window_full_ = full, s_.fullscreen = full;
    save();
    if (input_) input_->drop_quick();
    pause_why_ = nullptr;
    about_note_.clear();
    if (open_) ImGui::SetWindowFocus(nullptr);
    if (open_) platform::hold_until_released();  // the press that closed it isn't also the game's
    open_ = peek_ = false;
    window_.keep_pointer(false);
    preview_input_.clear();
    menu_touch_.cancel();
    arranging_ = false;
    stop_trying();
    touch_try_until_ = 0;
    capture_ = -1;
    note_.clear();
}

float Menu::touch_unit() const { return shown_scale(window_.sdl(), screen_scale_); }

void Menu::phone() {
    touch_device_ = true;
    // (By itself ImGui takes its font of pixels on a phone whose units are three pixels each.)
    if (auto* const fonts = ImGui::GetIO().Fonts; fonts->Fonts.empty()) touch_font_ = fonts->AddFontDefaultVector();
}

void Menu::place_touch() {
    touch_.place(touch_layout_now(true));
}

bool Menu::finger(const SDL_Event& e) {
    // (A mouse as a finger, which SDL makes on phones; a laptop's touchpad.)
    if (e.tfinger.touchID == SDL_MOUSE_TOUCHID) return open_;
    if (const SDL_TouchDeviceType kind = SDL_GetTouchDeviceType(e.tfinger.touchID);
        kind == SDL_TOUCH_DEVICE_INDIRECT_ABSOLUTE || kind == SDL_TOUCH_DEVICE_INDIRECT_RELATIVE) return open_;
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window_.sdl(), &width, &height)) return open_;
    const uint64_t id = e.tfinger.fingerID, now = SDL_GetTicks();
    const float x = e.tfinger.x * float(width), y = e.tfinger.y * float(height);
    const bool down = e.type == SDL_EVENT_FINGER_DOWN;
    if (down) touch_last_ = true;
    if (open_) {
        if (e.tfinger.touchID == SDL_PEN_TOUCHID) return true;  // (a pen is the mouse here, as SDL gives it)
        if (peek_) {  // a touch comes back from looking at the picture, and presses nothing in the menu
            if (down) peek_ = false;
            return true;
        }
        if (down) menu_touch_.down(id, x, y, 10 * touch_unit(), now);
        else if (e.type == SDL_EVENT_FINGER_MOTION) menu_touch_.move(id, x, y);
        else if (e.type == SDL_EVENT_FINGER_UP) menu_touch_.up(id);
        else menu_touch_.cancel();
        return true;
    }
    if (!input_) return false;
    if (down) {
        place_touch();
        touch_.down(id, x, y, now);
    } else if (e.type == SDL_EVENT_FINGER_MOTION) {
        touch_.move(id, x, y);
    } else {
        touch_.up(id, e.type == SDL_EVENT_FINGER_UP, now);
    }
    const uint32_t felt = touch_.pressed();
    if (s_.touch_feel && (felt & ~touch_felt_)) input_->touch_tick();
    touch_felt_ = felt;
    if (touch_.take_settings()) toggle();
    else input_->set_touch(touch_.state());
    return true;
}

void Menu::menu_finger_input() {
    menu_step_ = menu_touch_.step(SDL_GetTicks());
    if (!menu_step_.pointer && !menu_step_.leave) return;
    // (After the backend's own frame, which gives the mouse's place: the finger's is the one that counts.)
    ImGuiIO& io = ImGui::GetIO();
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    if (menu_step_.leave) {
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        return;
    }
    io.AddMousePosEvent(menu_step_.x, menu_step_.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, menu_step_.button);
}

void Menu::menu_finger_scroll() {
    if (!menu_step_.scrolls) {
        scroll_window_ = 0;
        return;
    }
    if (!scroll_window_) {
        // The window the finger began on, or the one around it that scrolls (a list is one of its own).
        ImGuiWindow* on = nullptr;
        ImGui::FindHoveredWindowEx(ImVec2(menu_step_.from_x, menu_step_.from_y), false, &on, nullptr);
        while (on && on->ScrollMax.y <= 0 && (on->Flags & ImGuiWindowFlags_ChildWindow)) on = on->ParentWindow;
        if (!on) return;
        scroll_window_ = on->ID;
    }
    if (ImGuiWindow* on = ImGui::FindWindowByID(scroll_window_); on && menu_step_.scroll != 0)
        ImGui::SetScrollY(on, std::clamp(on->Scroll.y - menu_step_.scroll, 0.0f, on->ScrollMax.y));
}

void Menu::tick() {
    // Full screen as last left with F11 or Alt+Enter, kept for the next
    // start (it was saved only when this menu was closed afterwards).
    if (bool full = false; window_.take_fullscreen_switch(&full) && full != s_.fullscreen) {
        s_.fullscreen = full;
        if (!open_) save();
    }
    if (window_.take_refused() && open_) note_ = "The system refused the switch.";
    if (!ok_ || gone_) return;
    for (std::string& said : platform::file_writes().take_notes()) banner(std::move(said));
    if (std::exchange(screenshot_wanted_, false)) save_screenshot();
    // The game paused by itself, under this menu, as the player has asked:
    // it went on while they were at another window, or with a flat battery
    // (the game never sees controller 1 go: the keyboard is there).
    const bool there = input_ && input_->has_controller(0);
    const bool went = std::exchange(pad_there_, there) && !there, left = std::exchange(away_seen_, away_) != away_ && away_;
    // (Not for a controller that went while the player had the one on the screen.)
    const bool on_screen = touch_last_ && touch_.show() == platform::TouchControls::Show::All;
    if (s_.auto_pause && !open_ && ((went && !on_screen) || left)) {
        toggle();
#if defined(QILIN_MENU_HANDHELD)
        pause_why_ = went ? "Paused: controller 1 is gone." : "Paused: another app was in front.";
#else
        pause_why_ = went ? "Paused: controller 1 is gone." : "Paused: another window has the focus.";
#endif
    }
    const uint64_t now = SDL_GetTicks();
    // A controller's button being chosen: waiting starts once nothing is held,
    // or after a second and a half (a stick or button that hangs is never let go).
    if (capture_ >= 0 && capture_pad_ && !pad_armed_ && (!platform::gamepad_held() || now + 3500 >= capture_until_)) pad_armed_ = true, capture_until_ = now + 5000;
    if (!pad_quiet_) pad_quiet_from_ = now;
    if (pad_quiet_ && (capture_ >= 0 || !platform::gamepad_held() || now - pad_quiet_from_ >= 3000)) pad_quiet_ = false;
    if (capture_ >= 0 && now >= capture_until_) capture_ = -1, note_ = "Nothing was pressed: unchanged.";
    // The controls on the screen: by themselves on a phone or tablet while no
    // controller is connected, elsewhere only where the settings ask for them.
    if (input_ && (touch_device_ || s_.touch == platform::Settings::Touch::Always)) {
        bool pad = false;
        for (uint32_t port = 0; port < platform::Input::kPorts && !pad; ++port) pad = input_->has_controller(port);
        place_touch();
        touch_.update(s_.touch, touch_device_, pad, now);
        if (!open_) input_->set_touch(touch_.state());
    } else if (touch_.show() != platform::TouchControls::Show::None) {
        touch_.update(s_.touch, touch_device_, false, now);
        if (input_) input_->set_touch({});
    }
    const bool touch = (!open_ || peek_) && touch_.show() != platform::TouchControls::Show::None;
    if (touch && touch_.show() == platform::TouchControls::Show::All) hint_until_ = 0;  // (it has done its work, and lay over the buttons)
    const bool hint = !open_ && (now < hint_until_ || now < banner_until_);
    const bool counter = !open_ && s_.performance_overlay;
    if (!open_ && !hint && !counter && !touch) {
        if (drawing_) renderer_.set_overlay({}), drawing_ = false;
        return;
    }
    // The controls alone, and nothing about them changed: what was drawn last
    // is drawn again, without a new frame of ImGui's.
    TouchPicture picture;
    if (touch && !open_ && !hint && !counter)
        picture = {touch_.layout(), touch_.show(), touch_.left(), touch_.right(), touch_.pressed(), s_.touch_opacity, touch_.pad()};
    if (drawing_ && !textures_waiting_ && picture.show != platform::TouchControls::Show::None && picture == touch_drawn_) return;
    touch_drawn_ = picture;
    drawing_ = true;
    // ImGui's textures, uploaded by the last frame's overlay at its present
    // (on the render thread), stay as they are until that's done.
    if (std::exchange(textures_waiting_, false)) renderer_.finish_overlay();
    // The window's image format changed (another monitor, HDR switched): the
    // menu's pipeline, made for the old one, is made again for it; drawn
    // with the old, the menu showed nothing from then on. The last frame's
    // overlay is done with it first.
    if (const auto format = VkFormat(renderer_.window_format()); format != VK_FORMAT_UNDEFINED && format != g_format) {
        renderer_.finish_overlay();
        gfx::Overlay o;
        if (renderer_.overlay(o)) vkDeviceWaitIdle(static_cast<VkDevice>(o.device));
        g_format = format;
        ImGui_ImplVulkan_PipelineInfo main = g_main_pipeline;
        main.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g_format;
        ImGui_ImplVulkan_CreateMainPipeline(&main);
    }
    if ((touch || touch_try_until_ || arranging_) && !touch_font_) {
        auto* const fonts = ImGui::GetIO().Fonts;
        if (fonts->Fonts.empty()) fonts->AddFontDefault();  // (the menu's stays the first)
        touch_font_ = fonts->AddFontDefaultVector();
    }
    qilin::text::name_buttons();
    ImGui_ImplVulkan_NewFrame();
    apply_menu_size(window_.sdl(), s_.menu_size, screen_scale_, open_ && finger_menu_);
    // The pointer is ImGui's to show while the menu is up; otherwise the
    // window hides it once the mouse rests (the backend showed it again at
    // every frame of the hint or the frame times).
    if (open_ && !peek_) ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    else ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ImGui_ImplSDL3_NewFrame();
    menu_finger_input();
    if (!((SDL_GetWindowFlags(window_.sdl()) & SDL_WINDOW_INPUT_FOCUS)) || peek_ || preview_input_.waiting() ||
        (capture_ >= 0 && capture_pad_) || pad_quiet_)
        ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    if (std::exchange(trying_pads_, false)) ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;  // (its page sets it again)
    ImGui::NewFrame();
    menu_finger_scroll();
#if defined(QILIN_MENU_HANDHELD)
    // A phone or tablet: the menu, the hint and the frame times keep to SDL's safe area
    // (the window less the rounded corners, a camera's cutout and the system's bars),
    // as Toy Commander's menu does; every page places itself in WorkPos and
    // WorkSize.
    if (ImGuiViewport* vp = ImGui::GetMainViewport()) {
        SDL_Rect safe{};
        if (SDL_GetWindowSafeArea(window_.sdl(), &safe) && safe.w > 0 && safe.h > 0) {
            const float x0 = std::max(vp->WorkPos.x, vp->Pos.x + float(safe.x)), y0 = std::max(vp->WorkPos.y, vp->Pos.y + float(safe.y));
            const float x1 = std::min(vp->WorkPos.x + vp->WorkSize.x, vp->Pos.x + float(safe.x + safe.w));
            const float y1 = std::min(vp->WorkPos.y + vp->WorkSize.y, vp->Pos.y + float(safe.y + safe.h));
            if (x1 > x0 && y1 > y0) vp->WorkPos = ImVec2(x0, y0), vp->WorkSize = ImVec2(x1 - x0, y1 - y0);
        }
    }
#endif
    if (touch) draw_touch(ImGui::GetBackgroundDrawList(), touch_.layout(), touch_.show() == platform::TouchControls::Show::All);
    if (counter) draw_frame_times();
    if (hint) draw_hint();
    else if (open_ && !peek_ && arranging_) draw_arranging();
    else if (open_ && !peek_) draw_menu();
    ImGui::Render();
    // The frame's draw lists, copied: the overlay draws them at the present,
    // on the render thread (gfx::make_threaded), while this thread goes on to
    // the next frame. ImGui's textures are left out unless one has an upload
    // waiting; then the next frame waits for this one's present first.
    struct Snapshot {
        ImDrawData data;
        ~Snapshot() {
            for (ImDrawList* l : data.CmdLists) IM_DELETE(l);
        }
    };
    if (const ImDrawData* live = ImGui::GetDrawData()) {
        auto snap = std::make_shared<Snapshot>();
        snap->data = *live;
        snap->data.CmdLists.resize(0);
        for (ImDrawList* l : live->CmdLists) snap->data.CmdLists.push_back(l->CloneOutput());
        bool uploads = false;
        if (live->Textures)
            for (const ImTextureData* t : *live->Textures) uploads |= t->Status != ImTextureStatus_OK;
        if (!uploads) snap->data.Textures = nullptr;
        textures_waiting_ = uploads;
        renderer_.set_overlay([snap](void* cmd) { ImGui_ImplVulkan_RenderDrawData(&snap->data, static_cast<VkCommandBuffer>(cmd)); });
    }
    if (close_asked_) close_asked_ = false, close();
}

// Written and synced on a thread of its own: the game stood still for it (F3
// in play). What it says comes back in tick: a file that can't be written (a
// full disk, or held by a sync client or a virus scanner) is said on screen too.
void Menu::save() {
    platform::file_writes().post([folder = folder_, s = s_]() -> std::string {
        if (platform::save_settings(folder, s)) return {};
        const std::string where = qilin::utf8_path(platform::settings_file(folder));
        std::printf("qilin_run: the settings can't be saved to %s\n", where.c_str());
        return "The settings couldn't be saved to " + where + ": they last until the game closes";
    }, platform::kSettingsFileSlot);
}

void Menu::computer_slept() {
#if defined(QILIN_MENU_HANDHELD)
    return;  // (an app in the background isn't asked about)
#else
    if (!ok_ || open_ || !s_.pause_asleep) return;
    toggle();
    pause_why_ = "Paused: the computer slept.";
#endif
}

void Menu::save_screenshot() {
    uint32_t width = 0, height = 0;
    window_.pixel_size(&width, &height);
    const std::filesystem::path folder = folder_ / "screenshots";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    gfx::Image picture = renderer_.read_presented(width, height);
    for (size_t k = 3; k < picture.rgba.size(); k += 4) picture.rgba[k] = 255;  // as a window shows it: its bars are black, not see-through
    std::string file;
    if (SDL_Time now = 0; !ec && !picture.rgba.empty() && SDL_GetCurrentTime(&now)) {
        SDL_DateTime at{};
        if (SDL_TimeToDateTime(now, &at, true))
            file = screenshot_name(at.year, at.month, at.day, at.hour, at.minute, at.second, [&](const std::string& name) {
                std::error_code none;
                return name == last_screenshot_ || std::filesystem::exists(folder / name, none);  // (the last may still be being written)
            });
    }
    if (file.empty()) {
        std::printf("qilin_run: the screenshot can't be saved to %s\n", qilin::utf8_path(folder).c_str());
        banner("The screenshot couldn't be saved.");
    } else {
        last_screenshot_ = file;
        gfx::write_png_later(qilin::utf8_path(folder / file), std::move(picture));  // on a thread of its own: the game isn't held up
        banner("Screenshot: screenshots/" + file + " in the data folder.");
    }
}

void Menu::banner(std::string text) {
    banner_until_ = SDL_GetTicks() + std::max<uint64_t>(6000, text.size() * 60);  // (a long one: the time to read it)
    banner_ = std::move(text);
}

void Menu::frame_shown(double ms, std::vector<std::string> details) {
    frame_times_.add(ms);
    frame_details_ = std::move(details);
}

// F3: how fast and how evenly frames reach the screen, top left. The lows
// are the frame rates of the slowest 1% and 0.1% of frames over the last
// 20 s (as PunchOutWii--QilinRecomp's counter).
void Menu::draw_frame_times() {
    const FrameTimes::Summary s = frame_times_.summary();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 8.0f, vp->WorkPos.y + 8.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("##frame times", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    if (s.frames == 0) {
        ImGui::TextUnformatted("frame times: waiting for frames");
    } else {
        ::ImGui::Text("%.1f fps  %.2f ms", s.fps, s.average_ms);
        ImGui::Text("1%% low %.1f  0.1%% low %.1f", s.low1_fps, s.low01_fps);
        ImGui::Text("worst %.1f ms", s.worst_ms);
        std::array<float, 240> samples;
        const auto recent = frame_times_.recent(samples);
        // (Sized with the text: a fixed 240 by 48 was a sliver beside it at 4K.)
        ImGui::PlotLines("##ft", recent.data(), int(recent.size()), 0, nullptr, 0.0f, 50.0f,
                         ImVec2(15.0f * ImGui::GetFontSize(), 3.0f * ImGui::GetFontSize()));
    }
    for (const std::string& line : frame_details_) ImGui::TextUnformatted(line.c_str());
    ImGui::End();
}

void Menu::draw_hint() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 12, vp->WorkPos.y + vp->WorkSize.y - 12), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##hint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    // (A capture's or a file's path can be longer than the window is wide.)
    ImGui::PushTextWrapPos(std::max(ImGui::GetFontSize() * 8, vp->WorkSize.x - 48));
    ImGui::TextUnformatted(SDL_GetTicks() < banner_until_ ? banner_.c_str() : touch_device_ ? kTouchHint : kHint);
    ImGui::PopTextWrapPos();
    ImGui::End();
}

bool Menu::small_button(const char* label) { return finger_menu_ ? ImGui::Button(label) : ImGui::SmallButton(label); }

// White, on a darker edge so they show over a bright picture; what is held is lit.
void Menu::draw_touch(ImDrawList* to, const platform::TouchLayout& l, bool whole) const {
    using platform::TouchKey;
    const float u = l.unit, solid = float(s_.touch_opacity) / 100.0f;
    const uint32_t pressed = touch_.pressed();
    const auto ink = [&](float grey, float alpha) { return ImGui::GetColorU32(ImVec4(grey, grey, grey, alpha * solid)); };
    const auto held = [&](TouchKey k) { return ((pressed >> unsigned(k)) & 1u) != 0; };
    const auto label = [&](ImVec2 at, const char* text, float size, ImU32 colour) {
        ImFont* const font = touch_font_ ? touch_font_ : ImGui::GetFont();
        const ImVec2 box = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        const ImVec2 from(std::round(at.x - box.x / 2), std::round(at.y - box.y / 2));
        to->AddText(font, size, ImVec2(from.x + u, from.y + u), ink(0, 0.6f), text);
        to->AddText(font, size, from, colour, text);
    };
    // Round, or a bar with round ends.
    const auto plate = [&](const platform::TouchSpot& s, ImVec4 fill, bool lit) {
        const ImVec2 a(s.x - s.w, s.y - s.h), b(s.x + s.w, s.y + s.h);
        const float round = std::min(s.w, s.h);
        fill.w *= solid;
        to->AddRectFilled(a, b, ImGui::GetColorU32(fill), round);
        to->AddRect(a, b, ink(0, 0.55f), round, 4.0f * u);
        to->AddRect(a, b, ink(1, lit ? 1.0f : 0.85f), round, 2.0f * u);
    };
    {  // the settings' cog
        const auto& s = l.at(TouchKey::Settings);
        const bool lit = held(TouchKey::Settings);
        plate(s, lit ? ImVec4(1, 1, 1, 0.5f) : ImVec4(0, 0, 0, 0.35f), lit);
        for (int k = 0; k < 8; ++k) {
            const float angle = float(k) * 0.7853982f, c = std::cos(angle), n = std::sin(angle);
            to->AddLine(ImVec2(s.x + c * 6 * u, s.y + n * 6 * u), ImVec2(s.x + c * 11 * u, s.y + n * 11 * u), ink(1, 1), 3.6f * u);
        }
        to->AddCircle(ImVec2(s.x, s.y), 6 * u, ink(1, 1), 0, 3.4f * u);
    }
    if (!whole) return;
    struct Key {
        TouchKey key;
        const char* name;
        ImVec4 colour;  // the Xbox controller's own
        float text;
    };
    static const Key kKeys[] = {
        {TouchKey::A, "A", ImVec4(0.35f, 0.85f, 0.35f, 1), 30},       {TouchKey::B, "B", ImVec4(1.0f, 0.38f, 0.33f, 1), 30},
        {TouchKey::X, "X", ImVec4(0.45f, 0.68f, 1.0f, 1), 28},        {TouchKey::Y, "Y", ImVec4(1.0f, 0.85f, 0.3f, 1), 28},
        {TouchKey::LeftTrigger, "LT", ImVec4(1, 1, 1, 1), 22},        {TouchKey::RightTrigger, "RT", ImVec4(1, 1, 1, 1), 22},
        {TouchKey::Back, "BACK", ImVec4(1, 1, 1, 1), 14},             {TouchKey::Start, "START", ImVec4(1, 1, 1, 1), 14}};
    for (const Key& k : kKeys) {
        const auto& s = l.at(k.key);
        const bool lit = held(k.key);
        plate(s, lit ? ImVec4(k.colour.x, k.colour.y, k.colour.z, 0.75f) : ImVec4(0, 0, 0, 0.35f), lit);
        ImVec4 text = k.colour;
        text.w = solid;
        label(ImVec2(s.x, s.y), k.name, k.text * u, lit ? ink(1, 1) : ImGui::GetColorU32(text));
    }
    // Black and White: their colours say which is which, as on the controller.
    plate(l.at(TouchKey::Black), held(TouchKey::Black) ? ImVec4(0.45f, 0.45f, 0.45f, 1) : ImVec4(0, 0, 0, 0.9f), held(TouchKey::Black));
    plate(l.at(TouchKey::White), held(TouchKey::White) ? ImVec4(0.55f, 0.55f, 0.55f, 1) : ImVec4(1, 1, 1, 0.8f), held(TouchKey::White));
    {  // the D-pad: a disc with four arrows
        const auto& s = l.at(TouchKey::Pad);
        plate(s, ImVec4(0, 0, 0, 0.35f), false);
        const uint16_t ways = touch_.pad();
        const auto arrow = [&](float dx, float dy, uint16_t bit) {
            const float r = s.w, x = s.x + dx * r * 0.6f, y = s.y + dy * r * 0.6f, h = r * 0.2f;
            const ImVec2 tip(x + dx * h, y + dy * h), one(x - dx * h - dy * h * 1.3f, y - dy * h + dx * h * 1.3f),
                two(x - dx * h + dy * h * 1.3f, y - dy * h - dx * h * 1.3f);
            if (ways & bit) to->AddCircleFilled(ImVec2(x, y), r * 0.36f, ink(1, 0.45f));
            to->AddTriangleFilled(tip, two, one, ink(1, 1));
        };
        arrow(0, -1, platform::kPadUp), arrow(0, 1, platform::kPadDown), arrow(-1, 0, platform::kPadLeft), arrow(1, 0, platform::kPadRight);
    }
    // The sticks: where the thumb has them, or faintly where it might land.
    const auto stick = [&](const platform::TouchSpot& home, const platform::TouchControls::Stick& now, float knob) {
        const ImVec2 middle(now.held ? now.x : home.x, now.held ? now.y : home.y), top(now.held ? now.at_x : home.x, now.held ? now.at_y : home.y);
        const float faint = now.held ? 1.0f : 0.55f;
        to->AddCircleFilled(middle, home.w, ink(0, 0.3f * faint));
        to->AddCircle(middle, home.w, ink(0, 0.55f * faint), 0, 4.0f * u);
        to->AddCircle(middle, home.w, ink(1, 0.85f * faint), 0, 2.0f * u);
        to->AddCircleFilled(top, knob, ink(1, (now.held ? 0.7f : 0.45f) * faint));
        to->AddCircle(top, knob, ink(0, 0.5f * faint), 0, 1.5f * u);
    };
    stick(l.stick, touch_.left(), 24 * u);
    stick(l.look, touch_.right(), 15 * u);
    if (!touch_.right().held) label(ImVec2(l.look.x, l.look.y - l.look.w - 9 * u), qilin::text::say("right stick").c_str(), 13 * u, ink(1, 0.7f));
}

void Menu::draw_menu() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::SetNextWindowBgAlpha(0.88f);
    // close() clears ImGui's focus, and ImGui focuses a window by itself only when it is new or missed a frame:
    // with no frames between visits the window would open unfocused, and a controller or the keyboard can't move in it
    // (ToyCommander issue 11). So it is focused at the first frame of every visit.
    if (std::exchange(focus_next_, false)) {
        ImGui::SetNextWindowFocus();
        ImGui::SetNavCursorVisible(true);  // (the first press of a controller's A or Enter counts: a hidden highlight takes none)
    }
    ImGui::Begin("Settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    const bool gamepad = (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad) != 0;
    ImGui::TextWrapped(gamepad ? "Barbie Horse Adventures: Wild Horse Rescue - settings (the game is paused; shoulder buttons: pages, B: close)"
                               : "Barbie Horse Adventures: Wild Horse Rescue - settings (the game is paused)");
    if (pause_why_) warn(pause_why_);
    // Close and Quit, top right on every page, as in the other recomps.
    const ImGuiStyle& st = ImGui::GetStyle();
    const float buttons = ImGui::CalcTextSize(finger_menu_ ? "Close" : kCloseLabel).x + ImGui::CalcTextSize("Quit the game").x +
                          4 * st.FramePadding.x + st.ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const float offset = available - buttons;
    if (offset >= ImGui::GetItemRectMax().x - ImGui::GetCursorScreenPos().x + st.ItemSpacing.x)
        ImGui::SameLine(ImGui::GetCursorPosX() + offset);
    if (ImGui::Button(finger_menu_ ? "Close" : kCloseLabel)) close_asked_ = true;
    if (available >= buttons) ImGui::SameLine();
    // Asked first: the button sits beside Close, where a controller's press or a slip of the mouse lands, and
    // quitting at once lost what the game hadn't saved (as Captain Toad's).
    if (ImGui::Button("Quit the game")) ImGui::OpenPopup("Quit the game?");
    if (ImGui::begin_question("Quit the game?", vp->WorkPos, vp->WorkSize, ImGuiWindowFlags_NoMove)) {
        ImGui::TextUnformatted("Quit Wild Horse Rescue? Progress since the game last saved is lost.");
        if (ImGui::Button("Keep playing") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
            ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();  // (the controller's first press keeps playing)
        ImGui::SameLine();
        if (ImGui::Button("Quit")) {
            ImGui::CloseCurrentPopup();
            close();
            quit_ = true;
        }
        ImGui::end_question();
    }
    // A controller alone: B closes the menu, as Start does, and the shoulder
    // buttons turn its pages (from a page's foot its tabs were dozens of
    // presses up), when they aren't a popup's, a list's or a value's.
    static constexpr std::pair<const char*, void (Menu::*)()> kPages[] = {
        {"Controls", &Menu::controls_page}, {"Display", &Menu::display_page}, {"Game", &Menu::game_page}};
    constexpr int kPageCount = int(std::size(kPages));
    if (gamepad && !nav_busy_ && capture_ < 0) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) close_asked_ = true;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) want_page_ = (page_ + 1) % kPageCount;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) want_page_ = (page_ + kPageCount - 1) % kPageCount;
    }
    const int want = std::exchange(want_page_, -1);
    ImGui::Separator();
    // The note's room, at the foot: beside the settings' top it was out of
    // view from the rows it's about, and one line, cut off at the side.
    const float note_height =
        note_.empty() ? 0.0f : ::ImGui::CalcTextSize(qilin::text::say(note_).c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y + 2 * st.ItemSpacing.y;
    if (ImGui::BeginTabBar("pages")) {
        for (int k = 0; k < kPageCount; ++k) {
            if (!ImGui::BeginTabItem(kPages[k].first, nullptr, want == k ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None)) continue;
            if (page_ != k) {
                // What was said or waited for was the last page's: a key set
                // from there was taken unseen by the next one pressed here.
                page_ = k;
                note_.clear();
                capture_ = -1;
                about_note_.clear();
                earlier_listed_ = false;
            }
            // Each page scrolls by itself, with a bar to say there's more and
            // to drag (a touch screen has no wheel); Close stays in view.
            if (ImGui::BeginChild(kPages[k].first, ImVec2(0, -note_height), ImGuiChildFlags_NavFlattened)) {
                ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
                (this->*kPages[k].second)();
                ImGui::PopItemWidth();
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    if (!note_.empty()) warn(note_);
    nav_busy_ = ImGui::IsAnyItemActive() || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) || capture_ >= 0 || pad_quiet_;
    ImGui::End();
}

// The picture's shape: the game's cameras widen to it (see host/aspect.cpp).
void Menu::aspect_combo() {
    struct Shape {
        uint32_t w, h;
        const char* name;
    };
    static const Shape kShapes[] = {
        {0, 0, "Auto (the screen's shape)"}, {4, 3, "4:3 (the original)"}, {16, 10, "16:10"},
        {16, 9, "16:9 (the console's widescreen)"}, {64, 27, "21:9 ultrawide"}, {32, 9, "32:9 super ultrawide"},
    };
    std::string current = std::to_string(s_.aspect_w) + ":" + std::to_string(s_.aspect_h);
    for (const Shape& k : kShapes)
        if (k.w == s_.aspect_w && k.h == s_.aspect_h) current = k.name;
    if (begin_list("Aspect ratio", current.c_str())) {
        for (const Shape& k : kShapes)
            if (ImGui::Selectable(k.name, k.w == s_.aspect_w && k.h == s_.aspect_h)) s_.aspect_w = k.w, s_.aspect_h = k.h, changed();
        end_list();
    }
    dim_beside("(wider: more at the sides)");

    // The render resolution, with the size it gives at the shape shown.
    const float aspect = renderer_.picture().aspect;
    auto size_of = [&](uint32_t lines) {
        platform::Settings t = s_;
        t.resolution = lines;
        uint32_t sx = 1, sy = 1;
        platform::resolution_scale(t, aspect, 480 * lines, &sx, &sy);
        return std::to_string(640 * sx) + "x" + std::to_string(480 * sy);
    };
    const std::string now = std::to_string(640 * renderer_.resolution_scale_x()) + "x" + std::to_string(480 * renderer_.resolution_scale_y());
    // (The size in use is auto's only while auto is chosen: with 2x chosen,
    // auto's entry named 2x's size as the window's.)
    const std::string names[5] = {s_.resolution ? std::string("Auto (the window's size)") : "Auto (the window's size: " + now + ")", "1x, " + size_of(1) + " (the original)", "2x, " + size_of(2),
                                  "3x, " + size_of(3), "4x, " + size_of(4)};
    {
        static const char* const kHud[] = {"At the screen's edges", "In the middle 4:3 (as on a 4:3 TV)", "Stretched (as the game draws it)"};
        int hud = int(s_.hud);
        if (list("HUD (wider than 4:3)", &hud, kHud, 3)) s_.hud = platform::Settings::Hud(hud), changed();
    }
    if (begin_list("Render resolution", names[std::min<uint32_t>(s_.resolution, 4)].c_str())) {
        for (uint32_t k = 0; k <= 4; ++k)
            if (ImGui::Selectable(names[k].c_str(), s_.resolution == k)) s_.resolution = k, changed();
        end_list();
    }
    // (Auto names the size in use itself.)
    if (const gfx::Renderer::Refusals refused = renderer_.refusals(); s_.resolution && refused.scale_x) {
        uint32_t sx = 1, sy = 1;
        platform::resolution_scale(s_, aspect, 480 * s_.resolution, &sx, &sy);
        if (sx == refused.scale_x && sy == refused.scale_y)
            if (const std::string note = refused_resolution(sx, sy, renderer_.resolution_scale_x(), renderer_.resolution_scale_y(),
                                                            refused.scale == gfx::Renderer::Refusals::Why::Memory);
                !note.empty())
                warn(note);
    }
}

void Menu::display_page() {
    bool original = bool(s_.enhanced_display);
    if (ImGui::Checkbox("Original", &original)) {
        set_original_display(s_, original);
        changed();
    }
    if (original) {
        ImGui::TextWrapped("Resume the game to compare. Untick Original to use your display settings.");
        return;
    }
#if !defined(QILIN_MENU_HANDHELD)  // a phone or tablet: the whole screen, always
    ImGui::SeparatorText("Window");
    const bool game_mode = platform::Window::in_game_mode();  // (the box is the desktop's there)
    bool full = game_mode ? s_.fullscreen : window_.fullscreen();
    // (Saved only as the window is, by tick: a switch the system refused isn't
    // kept as full screen for the next start.)
    if (ImGui::Checkbox("Full screen (F11 or Alt+Enter)", &full)) {
        if (game_mode) s_.fullscreen = full;
        else window_.request_fullscreen(full);
    }
    {
        int on = -1;
        const std::vector<std::string> screens = window_.screens(&on);
        if (screens.size() > 1 && begin_list("Screen", on >= 0 ? screens[size_t(on)].c_str() : "?")) {
            for (int k = 0; k < int(screens.size()); ++k)
                if (::ImGui::Selectable(screens[size_t(k)].c_str(), k == on) && k != on) window_.request_screen(k);
            end_list();
        }
    }
#endif
    {
        const auto percent = [](uint32_t size) { return size == 100 ? std::string("100% (what suits the window)") : std::to_string(size) + "%"; };
        if (begin_list("Menu size", percent(s_.menu_size).c_str())) {
            for (const uint32_t size : {75u, 100u, 125u, 150u, 175u, 200u})
                if (ImGui::Selectable(percent(size).c_str(), s_.menu_size == size)) s_.menu_size = size, changed();
            end_list();
        }
    }
#if defined(QILIN_MENU_HANDHELD)
    if (ImGui::Button("Save a screenshot")) screenshot_wanted_ = true;
#else
    if (ImGui::Button("Save a screenshot (F12)")) screenshot_wanted_ = true;
#endif
    dim_beside("(the picture without this menu, in the data folder)");
    quick_choices();
    ImGui::SeparatorText("Picture");
    aspect_combo();
    int scaling = int(s_.scaling);
    bool any = false;
    any |= ImGui::RadioButton("Whole multiples (sharpest)", &scaling, int(platform::Settings::Scaling::Integer));
    beside(box_width("Fit (keeps its shape)"));
    any |= ImGui::RadioButton("Fit (keeps its shape)", &scaling, int(platform::Settings::Scaling::Fit));
    beside(box_width("Fill the window"));
    any |= ImGui::RadioButton("Fill the window", &scaling, int(platform::Settings::Scaling::Stretch));
    if (any) s_.scaling = platform::Settings::Scaling(scaling), changed();
    if (ImGui::Checkbox("Smooth (bilinear; off: sharp pixels)", &s_.smooth)) changed();
    const gfx::Renderer::Refusals refused = renderer_.refusals();
    const auto say_refused = [](const char* name, gfx::Renderer::Refusals::Why why) {
        if (why != gfx::Renderer::Refusals::Why::No) warn(refused_option(name, why == gfx::Renderer::Refusals::Why::Memory));
    };
    {
        // Anti-aliasing: one of SMAA and FSR 3 (in its mode), or neither.
        using Fsr3 = platform::Settings::Fsr3;
        static const char* const kAa[] = {"Off", "SMAA", "AMD FSR 3: native", "AMD FSR 3: quality (1.5x)", "AMD FSR 3: balanced (1.7x)",
                                          "AMD FSR 3: performance (2x)"};
        int aa = s_.fsr3 != Fsr3::Off ? 1 + int(s_.fsr3) : s_.smaa ? 1 : 0;
        if (list("Anti-aliasing", &aa, kAa, 6)) {
            s_.smaa = aa == 1, s_.fsr3 = aa >= 2 ? Fsr3(aa - 1) : Fsr3::Off;
            if (s_.fsr3 != Fsr3::Off) s_.fsr3_mode = s_.fsr3;  // kept for the file while it's off
            changed();
        }
        dim_beside(aa >= 3   ? "(the 3D scene smoothed over frames, drawn smaller and upscaled)"
                   : aa == 2 ? "(the 3D scene smoothed over frames)"
                             : "(smooths jagged edges; with a higher render resolution, smoother still)");
        if (aa == 1) say_refused("SMAA", refused.smaa);
        if (s_.fsr3 != Fsr3::Off) {
            say_refused("FSR 3", refused.fsr3);
            if (ImGui::Checkbox("FSR 3 frame generation", &s_.fsr3_fg)) changed();
            dim_beside("(a frame made between each two; best with vsync)");
            if (s_.fsr3_fg && refused.fsr3 == gfx::Renderer::Refusals::Why::No) say_refused("FSR 3 frame generation", refused.fsr3_fg);
        }
    }
    if (ImGui::Checkbox("AMD FSR 1 upscaling", &s_.fsr)) changed();
    if (s_.fsr) say_refused("FSR 1", refused.fsr);
    dim_beside(s_.scaling == platform::Settings::Scaling::Integer ? "(not at whole multiples)"
                                                                  : "(where the picture is shown larger than it's drawn)");
    if (s_.fsr || s_.fsr3 != platform::Settings::Fsr3::Off) {  // FSR 1's and FSR 3's
        int sharp = int(s_.sharpness);
        if (ImGui::SliderInt("FSR sharpness", &sharp, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.sharpness = uint32_t(sharp), changed();
    }
    int look = int(s_.look);
    any = ImGui::RadioButton("Plain", &look, int(platform::Settings::Look::Plain));
    beside(box_width("CRT television"));
    any |= ImGui::RadioButton("CRT television", &look, int(platform::Settings::Look::Crt));
    if (any) s_.look = platform::Settings::Look(look), changed();
    if (s_.look == platform::Settings::Look::Crt) {
        int scan = int(s_.scanlines), mask = int(s_.mask);
        if (ImGui::SliderInt("Scanlines", &scan, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.scanlines = uint32_t(scan), changed();
        if (ImGui::SliderInt("Phosphor stripes", &mask, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.mask = uint32_t(mask), changed();
    }
    ImGui::SeparatorText("Colours");
    {
        // In percent of the game's.
        const auto percent = [&](const char* label, uint32_t& value, int least, int most) {
            int v = int(value);
            if (ImGui::SliderInt(label, &v, least, most, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = uint32_t(v), changed();
        };
        percent("Brightness", s_.brightness, 50, 150);
        percent("Contrast", s_.contrast, 50, 150);
        percent("Gamma (the dark parts' light)", s_.gamma, 50, 200);
        percent("Saturation", s_.saturation, 0, 200);
        if (ImGui::Button("Colours as the game's")) s_.brightness = s_.contrast = s_.gamma = s_.saturation = 100, changed();
        static const char* const kAids[] = {"Off", "Red and green (protanopia)", "Red and green (deuteranopia)", "Blue and yellow (tritanopia)"};
        int aid = int(s_.colour_aid);
        if (list("Colour blindness aid", &aid, kAids, 4)) s_.colour_aid = platform::Settings::ColourAid(uint8_t(aid)), changed();
        dim_beside("(moves apart the colours that are easily confused)");
    }
    ImGui::SeparatorText("Frame rate");
    if (ImGui::Checkbox("Vsync (off: the lowest latency, may tear)", &s_.vsync)) changed();
    {
        static const char* const kRates[] = {"Original (the console's)", "60", "The display's refresh rate", "Unlimited"};
        int rate = int(s_.frame_rate);
        if (list("Frame rate", &rate, kRates, 4)) s_.frame_rate = platform::Settings::FrameRate(rate), changed();
        if (window_.saves_power()) dim("(60 at most while this device saves its battery)");
        else if (window_.hot()) dim("(60 at most until this device has cooled down)");
        using Rate = platform::Settings::FrameRate;
        if (s_.frame_rate == Rate::Display || s_.frame_rate == Rate::Unlimited) {
            bool limit = s_.frame_limit != 0;
            if (ImGui::Checkbox("At most", &limit)) s_.frame_limit = limit ? 90 : 0, changed();
            if (limit) {
                ImGui::SameLine();
                int most = int(s_.frame_limit);
                if (ImGui::SliderInt("frames a second", &most, 30, 1000, "%d", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic))
                    s_.frame_limit = uint32_t(most), changed();
            } else {
#if defined(QILIN_MENU_HANDHELD)
                dim_beside("(a limit of your own, for a cooler device)");
#else
                dim_beside("(a limit of your own, for a variable refresh screen or a cooler computer)");
#endif
            }
        }
#if !defined(QILIN_MENU_HANDHELD)
        else if (s_.vsync) {
            if (ImGui::Checkbox("Full screen at a multiple of 60 Hz", &s_.match_refresh)) changed();
            dim_beside("(where the screen has one and the desktop's rate isn't)");
        }
#endif
    }
    if (ImGui::Checkbox("Low latency (with vsync: at most one frame waiting)", &s_.low_latency)) changed();
#if defined(QILIN_MENU_HANDHELD)
    if (ImGui::Checkbox("Frame times", &s_.performance_overlay)) changed();
#else
    if (ImGui::Checkbox("Frame times (F3)", &s_.performance_overlay)) changed();
#endif
    if (ImGui::Button("Look at the picture")) peek_ = true;
    dim_beside("(any key or button comes back)");

    ImGui::SeparatorText("HUD");
    {
        static const char* const kPlacement[] = {"Original", "Custom"};
        int placement = int(s_.hud_placement);
        if (list("HUD placement", &placement, kPlacement, 2))
            s_.hud_placement = platform::Settings::HudPlacement(placement), changed();
        if (s_.hud_placement == platform::Settings::HudPlacement::Custom) {
            int x = int(s_.hud_inset_x), y = int(s_.hud_inset_y);
            if (ImGui::SliderInt("Horizontal inset", &x, 0, 25, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_x = uint32_t(x), changed();
            if (ImGui::SliderInt("Vertical inset", &y, 0, 25, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_y = uint32_t(y), changed();
        }
        if (ImGui::Button("HUD back to the original")) {
            s_.hud_placement = platform::Settings::HudPlacement::Original;
            s_.hud_inset_x = s_.hud_inset_y = 0;
            changed();
        }
        dim("Corner HUD groups move together; central messages stay centred. Placement updates when play resumes.");
    }

    ImGui::SeparatorText("Enhancements");
    const auto distance_name = [](uint32_t distance) {
        return distance == 1 ? std::string("Original (1x)") : std::to_string(distance) + "x";
    };
    if (begin_list("Draw distance", distance_name(s_.draw_distance).c_str())) {
        for (const uint32_t distance : {1u, 2u, 4u, 8u, 16u}) {
            if (ImGui::Selectable(distance_name(distance).c_str(), s_.draw_distance == distance)) {
                s_.draw_distance = distance;
                changed();
            }
        }
        end_list();
    }
    const uint32_t most = renderer_.max_anisotropy();
    if (most > 1) {
        // (A setting past this GPU's most is used at that: 16x on an 8x GPU
        // showed "16x" with no entry of the list chosen.)
        const uint32_t chosen = std::min(s_.anisotropy, most);
        const std::string label = chosen <= 1 ? std::string("Off (the console's)") : std::to_string(chosen) + "x";
        if (begin_list("Anisotropic filtering", label.c_str())) {
            for (uint32_t level = 1; level <= most; level *= 2)
                if (ImGui::Selectable(level == 1 ? "Off (the console's)" : (std::to_string(level) + "x").c_str(), chosen == level))
                    s_.anisotropy = level, changed();
            end_list();
        }
    } else {
        dim("Anisotropic filtering: this GPU doesn't have it.");
    }
    if (ImGui::Checkbox("Texture packs", &s_.texture_packs)) changed();
    beside(button_width("Reload"));
    if (ImGui::Button("Reload")) reload_textures_ = true;
    beside(box_width("Save the textures drawn"));
    if (ImGui::Checkbox("Save the textures drawn", &s_.dump_textures)) changed();
    dim("(textures/load and textures/dump in the data folder: <width>x<height>_<hash>.png)");
    ImGui::SeparatorText("Graphics device");
    dim(("In use: " + renderer_.device_name() + ".").c_str());
    if (const std::vector<std::string>& cards = renderer_.cards(); cards.size() > 1 || !s_.graphics_card.empty()) {
        if (begin_list("Graphics card (from the next start)", s_.graphics_card.empty() ? "The best one" : s_.graphics_card.c_str())) {
            if (ImGui::Selectable("The best one", s_.graphics_card.empty())) s_.graphics_card.clear(), changed();
            for (const std::string& name : cards)
                if (::ImGui::Selectable(name.c_str(), s_.graphics_card == name)) s_.graphics_card = name, changed();
            end_list();
        }
        if (const std::string& why = renderer_.card_refused(); !why.empty()) warn("The one chosen when the game started isn't in use: " + why + ".");
    }
    ImGui::Separator();
    if (confirmed_button("This page back to the defaults", kDisplayDefaults, "Reset")) {
        platform::default_display(s_);
        changed();
    }
}

void Menu::controls_page() {
    ImGui::SeparatorText("Controllers");
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    if (n == 0) dim(touch_device_ ? "None connected: touch the screen in the game to play with the controls drawn on it."
                                  : "None connected: the keyboard plays controller 1.");
    for (int i = 0; i < n; ++i) {
        const char* name = SDL_GetGamepadNameForID(ids[i]);
        ImGui::BulletText("%s", name ? name : "A controller");
    }
    SDL_free(ids);
    if (input_) touch_settings();
    if (ImGui::Checkbox("Rumble", &s_.rumble)) changed();
    if (s_.rumble) {
        int strength = int(s_.rumble_strength);
        if (ImGui::SliderInt("Rumble strength", &strength, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp))
            s_.rumble_strength = uint32_t(strength), changed();
        if (input_) {
            beside(button_width("Try it"));
            if (ImGui::Button("Try it")) input_->try_rumble();
        }
    }
    int zone = int(s_.stick_deadzone);
    if (ImGui::SliderInt("Stick dead zone", &zone, 0, 50, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.stick_deadzone = uint32_t(zone), changed();
    dim_beside("(0: the game's own only)");
    controller_view();
    ImGui::SeparatorText("Keys and buttons");
    ImGui::TextWrapped("Controllers use the Xbox controller's layout (Black and White are the shoulder buttons). "
                       "The keyboard is controller 1; click a control's Add to give it a key, choose a key to remove it. "
                       "Click a control's controller button, then press the button, trigger or stick direction to use instead "
                       "(the two exchange places).");
    if (ImGui::BeginTable("keys", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        const float width = ImGui::GetContentRegionAvail().x;
        ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthFixed, width * 0.25f);
        ImGui::TableSetupColumn("Keys");
        ImGui::TableSetupColumn("Controller", ImGuiTableColumnFlags_WidthFixed, width * 0.3f);
        ImGui::TableHeadersRow();
        for (uint32_t c = 0; c < platform::kControlCount; ++c) {
            ImGui::PushID(int(c));
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(platform::control_label(platform::Control(c)));
            ImGui::TableSetColumnIndex(1);
            auto& list = s_.keys[c];
            for (size_t k = 0; k < list.size(); ++k) {
                ImGui::PushID(int(k));
                // Shown as the keyboard's layout names the key (AZERTY's "Z"
                // for the key saved by its US position, "W"); saved as before.
                const std::string label = key_label(list[k]) + "##key";
                if (k) beside(button_width(label.c_str()));
                // (Removed by a right-click alone, a key given by mistake
                // couldn't be taken away with a controller or by touch.)
                if (small_button(label.c_str())) ImGui::OpenPopup("key");
                bool remove = ImGui::IsItemClicked(ImGuiMouseButton_Right);
                if (ImGui::BeginPopup("key")) {
                    finger_rows(true);
                    remove |= ImGui::Selectable("Remove this key");
                    ImGui::Selectable("Keep it");
                    finger_rows(false);
                    ImGui::EndPopup();
                }
                ImGui::PopID();
                if (remove) {
                    list.erase(list.begin() + long(k));
                    changed();
                    break;
                }
            }
            if (!list.empty()) beside(button_width("Add"));
            if (capture_ == int(c) && !capture_pad_) {
                ImGui::TextColored(ImVec4(1, 0.85f, 0.4f, 1), "Press a key (Esc: cancel)");
            } else if (small_button("Add")) {
                capture_ = int(c);
                capture_pad_ = false;
                capture_until_ = SDL_GetTicks() + 5000;
                note_.clear();
            }
            ImGui::TableSetColumnIndex(2);
            if (capture_ == int(c) && capture_pad_) {
                ImGui::TextColored(ImVec4(1, 0.85f, 0.4f, 1), pad_armed_ ? "Press a button (Esc: cancel)" : "Let go of the controller");
            } else if (small_button((std::string(pad_label(s_.pad[c])) + "##pad").c_str())) {
                capture_ = int(c);
                capture_pad_ = true;
                pad_armed_ = false;
                capture_until_ = SDL_GetTicks() + 5000;
                note_.clear();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    // (Asked first: one press of it lost every key and button set by hand.)
    if (confirmed_button("This page back to the defaults", "Every key, controller button, the controls on the screen, rumble and the dead zone go back to their defaults.",
                         "Reset")) {
        platform::default_controls(s_);
        capture_ = -1, capture_pad_ = false;  // a binding under way would land on top of the defaults
        note_.clear();
        changed();
    }
#if defined(QILIN_IOS)
    dim("Controller: Back + Start (keyboard: F1 or Esc): this menu.");
#elif defined(QILIN_MENU_HANDHELD)
    dim("Back (controller: Back + Start): this menu.");
#else
    dim("F1 or Esc (controller: Back + Start): this menu. F3: frame times. F9: capture frames for a report. F12: a screenshot. F11 or Alt+Enter: full screen.");
#endif
}

// A list whose rows a finger can hit.
bool Menu::begin_list(const char* label, const char* shown) {
    if (!::ImGui::BeginCombo(ImGui::named(label, ImGui::give_way(label)).c_str(), qilin::text::say(shown).c_str(),
                             finger_menu_ ? ImGuiComboFlags_HeightLargest : ImGuiComboFlags_None))
        return false;
    finger_rows(true);
    return true;
}
void Menu::end_list() {
    finger_rows(false);
    ImGui::EndCombo();
}
bool Menu::list(const char* label, int* value, const char* const names[], int count) {
    if (!finger_menu_) return ImGui::Combo(label, value, names, count);
    bool chosen = false;
    if (begin_list(label, *value >= 0 && *value < count ? names[*value] : "")) {
        for (int k = 0; k < count; ++k)
            if (ImGui::Selectable(names[k], k == *value) && k != *value) *value = k, chosen = true;
        end_list();
    }
    return chosen;
}
// (A row of a list takes up the space between rows: that is what is made larger.)
void Menu::finger_rows(bool begin) const {
    const ImGuiStyle& style = ImGui::GetStyle();
    if (!finger_menu_) return;
    if (begin) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x, 2 * style.FramePadding.y + style.ItemSpacing.y));
    else ImGui::PopStyleVar();
}

void Menu::touch_settings() {
    using Touch = platform::Settings::Touch;
    static const char* const kShow[] = {"On phones and tablets, when touched", "Always", "Off"};
    int show = int(s_.touch);
    if (list("Controls on the screen", &show, kShow, 3)) s_.touch = Touch(show), changed();
    if (s_.touch == Touch::Off && touch_device_) dim("(touch the screen for the settings button alone)");
    if (s_.touch == Touch::Off || (!touch_device_ && s_.touch != Touch::Always)) return;
    dim(touch_device_ && s_.touch == Touch::Auto ? "(gone while a controller is connected; touch the screen then for the settings button alone)"
                                                 : "(for fingers: a controller drawn over the game)");
    bool any = false, trying = false;
    const auto slider = [&](const char* label, uint32_t* value, int least, int most) {
        int v = int(*value);
        if (ImGui::SliderInt(label, &v, least, most, "%d%%", ImGuiSliderFlags_AlwaysClamp)) *value = uint32_t(v), any = true;
        trying |= ImGui::IsItemActive();
    };
    slider("Their size", &s_.touch_size, 50, 150);
    slider("How solid they are", &s_.touch_opacity, 10, 100);
    if (ImGui::Checkbox("Left-handed (steer on the right)", &s_.touch_left_handed)) any = trying = true;
    if (any) changed();
    touch_more();
    // Shown over the menu while they change.
    const uint64_t now = SDL_GetTicks();
    if (trying) touch_try_until_ = now + 1200;
    if (now < touch_try_until_) draw_touch(ImGui::GetForegroundDrawList(), touch_.layout(), true);
}

void Menu::game_page() {
    ImGui::SeparatorText("Pause");
#if defined(QILIN_MENU_HANDHELD)
    if (ImGui::Checkbox("Pause when another app is in front", &s_.auto_pause)) changed();
#else
    if (ImGui::Checkbox("Pause when I leave the window", &s_.auto_pause)) changed();
#endif
    dim_beside("(or controller 1 is unplugged: this menu opens)");
#if !defined(QILIN_MENU_HANDHELD)
    if (ImGui::Checkbox("Pause when the computer sleeps", &s_.pause_asleep)) changed();
#endif
    ImGui::SeparatorText("Sound and language");
    int volume = int(s_.volume);
    if (ImGui::SliderInt("Volume", &volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.volume = uint32_t(volume), changed();
    mute_settings();
#if !defined(QILIN_MENU_HANDHELD)
    if (ImGui::Checkbox("Mute when another window has the focus", &s_.mute_unfocused)) changed();
#endif
    if (ImGui::Checkbox("Night mode (quiet sounds louder, loud ones quieter)", &s_.night_mode)) changed();
    if (ImGui::Checkbox("Mono (the same from both sides)", &s_.mono)) changed();
    int balance = int(s_.balance);
    const std::string side = balance == 50 ? std::string("Middle") : (balance < 50 ? "Left: " : "Right: ") + std::to_string(2 * std::abs(balance - 50)) + "%%";
    if (ImGui::SliderInt("Balance", &balance, 0, 100, side.c_str(), ImGuiSliderFlags_AlwaysClamp)) s_.balance = uint32_t(balance), changed();
    int latency = int(s_.sound_latency);
    if (ImGui::SliderInt("Sound latency", &latency, 20, 200, "%d ms", ImGuiSliderFlags_AlwaysClamp)) s_.sound_latency = uint32_t(latency), changed();
#if defined(QILIN_MENU_HANDHELD)
    dim_beside("(less is sooner heard; more is safer on a slow device)");
#else
    dim_beside("(less is sooner heard; more is safer on a slow computer)");
#endif
    static const char* kChannels[] = {"The device's own (5.1 where it has six speakers)", "Stereo", "5.1"};
    int channels = s_.channels == 2 ? 1 : s_.channels == 6 ? 2 : 0;
    if (list("Sound output", &channels, kChannels, 3)) s_.channels = channels == 1 ? 2 : channels == 2 ? 6 : 0, changed();
    // The playback device: the system's default (followed when it changes:
    // a controller with a headset socket, a streaming app or a monitor can
    // take the default over while the game runs), or one by name.
    if (begin_list("Sound device", s_.sound_device.empty() ? "The system's default" : s_.sound_device.c_str())) {
        static std::vector<std::string> devices;
        if (ImGui::IsWindowAppearing()) devices = platform::AudioOut::playback_devices();
        if (ImGui::Selectable("The system's default", s_.sound_device.empty())) s_.sound_device.clear(), changed();
        for (const std::string& name : devices)
            if (::ImGui::Selectable(name.c_str(), s_.sound_device == name)) s_.sound_device = name, changed();
        end_list();
    }
    const char* current = "English";
    for (const Language& l : kLanguages)
        if (l.value == s_.language) current = l.name;
    if (begin_list("The game's language (from the next start)", current)) {
        for (const Language& l : kLanguages)
            if (::ImGui::Selectable(l.name, l.value == s_.language)) s_.language = l.value, changed();
        end_list();
    }
    const uint32_t menu_language = s_.menu_language;
    qilin::text::language_list(s_.menu_language);
    if (s_.menu_language != menu_language) changed();

    ImGui::Separator();
    if (confirmed_button("This page back to the defaults", "Every setting on this page goes back to its default.",
                         "Reset")) {
        platform::default_game(s_);
        changed();
    }
    saves_section();
    about_section();
}

// An earlier state of a save, put back at the next start (platform/earlier_saves.hpp).
void Menu::saves_section() {
    if (!earlier_listed_) earlier_ = platform::earlier_saves(folder_), restore_ = platform::restore_asked(folder_), earlier_listed_ = true;
    if (earlier_.empty() && !restore_) return;
    ImGui::SeparatorText("Saves");
    const auto label = [&](const platform::EarlierSave& at) { return (at.name.empty() ? at.folder : at.name) + ", as it was until " + at.when; };
    std::string shown = "The saves as they are";
    if (restore_) {
        const auto at = std::ranges::find(earlier_, *restore_);
        shown = label(at != earlier_.end() ? *at : *restore_);
    }
    if (begin_list("At the next start", shown.c_str())) {
        if (ImGui::Selectable("The saves as they are", !restore_)) platform::cancel_restore(folder_), restore_.reset(), about_note_.clear();
        for (size_t k = 0; k < earlier_.size(); ++k) {
            ImGui::PushID(int(k));
            if (ImGui::Selectable(label(earlier_[k]).c_str(), restore_ && *restore_ == earlier_[k])) {
                about_note_.clear();
                if (platform::ask_restore(folder_, earlier_[k])) restore_ = earlier_[k];
                else about_note_ = "This can't be kept for the next start: the data folder can't be written to.";
            }
            ImGui::PopID();
        }
        end_list();
    }
    if (restore_) ImGui::TextWrapped("Quit and start the game again. The save as it is now is kept too, and can be put back the same way.");
}

void Menu::about_section() {
    ImGui::SeparatorText("About");
#if defined(QILIN_MENU_HANDHELD)
    ImGui::TextWrapped("Barbie Horse Adventures: Wild Horse Rescue QilinRecomp %s: a static recompilation, the game's own code compiled for this device.",
                       QILIN_VERSION);
#else
    ImGui::TextWrapped("Barbie Horse Adventures: Wild Horse Rescue QilinRecomp %s: a static recompilation, the game's own code compiled for this computer.",
                       QILIN_VERSION);
#endif
    ImGui::TextWrapped("Graphics: Vulkan. Window, sound and input: SDL3 (zlib). Menu: Dear ImGui (MIT).");
    ImGui::TextWrapped("Settings file: %s", qilin::utf8_path(platform::settings_file(folder_)).c_str());
#if !defined(QILIN_MENU_HANDHELD)
    if (ImGui::Button("Open the data folder") && !SDL_OpenURL(folder_url(folder_).c_str())) about_note_ = "The system couldn't open the folder.";
    beside(button_width("Copy details for a report"));
#endif
    if (ImGui::Button("Copy details for a report")) {
        // The program, the computer and the settings that aren't the
        // defaults. No names of folders or of the player's own devices.
        std::string text = std::string("Barbie Horse Adventures: Wild Horse Rescue QilinRecomp ") + QILIN_VERSION + "\nSystem: " + SDL_GetPlatform() + "\nGraphics: " + renderer_.device_name() + "\n";
        uint32_t w = 0, h = 0;
        window_.pixel_size(&w, &h);
        text += "Window: " + std::to_string(w) + "x" + std::to_string(h) + (window_.fullscreen() ? ", full screen, " : ", ") +
                std::to_string(int(window_.refresh_rate() + 0.5f)) + " Hz\nSettings not at their defaults:\n";
        for (const std::string& line : platform::changed_settings(s_)) text += "  " + line + "\n";
        about_note_ = SDL_SetClipboardText(text.c_str()) ? "Copied: paste it into your report." : "The system refused the copy.";
    }
    if (!about_note_.empty()) warn(about_note_);
}

// A button whose act is asked about first, in a popup beside it (Cancel
// chosen at first, for a controller's next press): true once it's confirmed.
bool Menu::confirmed_button(const char* label, const char* what, const char* yes) {
    if (ImGui::Button(label)) ImGui::OpenPopup(label);
    bool confirmed = false;
    if (ImGui::BeginPopup(label)) {
        ImGui::SetNavCursorVisible(true);  // (Cancel is highlighted whatever opened it: a hidden highlight takes no key and no button)
        ImGui::PushTextWrapPos(ImGui::GetMainViewport()->WorkSize.x * 0.7f);
        ImGui::TextUnformatted(what);
        ImGui::PopTextWrapPos();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button(yes)) confirmed = true, ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    return confirmed;
}

void Menu::more_pad_views(std::vector<PadView>*) const {}  // (SDL lists all that the menu can work with)
bool Menu::direct_pads_there() const { return false; }
void Menu::as_the_game_reads(int16_t* x, int16_t* y) const { platform::stick_dead_zone(x, y, s_.stick_deadzone); }

#include "menu_more.inc"

}  // namespace qilin::ui
