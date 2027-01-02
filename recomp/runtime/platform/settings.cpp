#include "settings.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <ranges>
#include <sstream>
#include <vector>

#include "file_store.hpp"
#include "path.hpp"

namespace qilin::platform {
namespace {

// Text with a UTF-16 byte-order mark (FF FE little-endian, FE FF big),
// as UTF-8; anything else as it is.
std::string from_utf16(const std::string& text) {
    if (text.size() < 2) return text;
    const auto byte = [&](size_t i) { return static_cast<unsigned char>(text[i]); };
    const bool little = byte(0) == 0xFF && byte(1) == 0xFE, big = byte(0) == 0xFE && byte(1) == 0xFF;
    if (!little && !big) return text;
    std::string out;
    const auto unit = [&](size_t i) -> uint32_t { return little ? byte(i) | byte(i + 1) << 8 : byte(i) << 8 | byte(i + 1); };
    for (size_t i = 2; i + 1 < text.size(); i += 2) {
        uint32_t c = unit(i);
        if (c >= 0xD800 && c <= 0xDBFF && i + 3 < text.size() && unit(i + 2) >= 0xDC00 && unit(i + 2) <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (unit(i + 2) - 0xDC00);
            i += 2;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            c = 0xFFFD;
        }
        if (c < 0x80) {
            out += char(c);
        } else if (c < 0x800) {
            out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
        } else {
            out += char(0xF0 | c >> 18), out += char(0x80 | (c >> 12 & 0x3F)), out += char(0x80 | (c >> 6 & 0x3F)),
                out += char(0x80 | (c & 0x3F));
        }
    }
    return out;
}

// Settings files that exist but couldn't be read (another user's, a lock,
// a cloud placeholder not yet downloaded): never replaced by this run's
// defaults, which would lose every setting in them.
std::mutex g_unreadable_mutex;
std::vector<std::filesystem::path> g_unreadable;
bool unreadable(const std::filesystem::path& path) {
    std::lock_guard lock(g_unreadable_mutex);
    return std::ranges::find(g_unreadable, path) != g_unreadable.end();
}

struct ControlInfo {
    const char* name;
    const char* label;
    std::vector<std::string> keys;  // the defaults
};
const ControlInfo& info(Control c) {
    static const ControlInfo kInfo[kControlCount] = {
        {"a", "A", {"Space", "K"}},
        {"b", "B", {"L"}},
        {"x", "X", {"J"}},
        {"y", "Y", {"I"}},
        {"black", "Black", {"E"}},
        {"white", "White", {"Q"}},
        {"left_trigger", "Left trigger", {"Left Shift"}},
        {"right_trigger", "Right trigger", {"Right Shift", "O"}},
        {"start", "Start", {"Return"}},
        {"back", "Back", {"Backspace", "Tab"}},
        {"dpad_up", "D-pad up", {"Up"}},
        {"dpad_down", "D-pad down", {"Down"}},
        {"dpad_left", "D-pad left", {"Left"}},
        {"dpad_right", "D-pad right", {"Right"}},
        {"left_stick_up", "Left stick up", {"W"}},
        {"left_stick_down", "Left stick down", {"S"}},
        {"left_stick_left", "Left stick left", {"A"}},
        {"left_stick_right", "Left stick right", {"D"}},
        {"right_stick_up", "Right stick up", {"Keypad 8"}},
        {"right_stick_down", "Right stick down", {"Keypad 5"}},
        {"right_stick_left", "Right stick left", {"Keypad 4"}},
        {"right_stick_right", "Right stick right", {"Keypad 6"}},
        {"left_stick_click", "Left stick click", {"F"}},
        {"right_stick_click", "Right stick click", {"H"}},
    };
    return kInfo[c];
}

std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// Separators inside quoted settings are data. Backslashes escape the next
// character only inside quotes, so bare values keep their existing syntax.
size_t separator(std::string_view s, char delimiter) {
    bool quoted = false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (quoted && s[i] == '\\' && i + 1 < s.size()) ++i;
        else if (s[i] == '"') quoted = !quoted;
        else if (!quoted && s[i] == delimiter) return i;
    }
    return std::string_view::npos;
}

// A comment in the other INI convention after a section or a value: a ';'
// with a space or tab before it ("vsync = on ; no tearing"), outside quotes.
// Not for the keys' lists, where ';' is a key's name.
std::string without_semicolon_comment(const std::string& s) {
    bool quoted = false;
    for (size_t at = 0; at < s.size(); ++at) {
        if (quoted && s[at] == '\\' && at + 1 < s.size()) ++at;
        else if (s[at] == '"') quoted = !quoted;
        else if (!quoted && s[at] == ';' && at && (s[at - 1] == ' ' || s[at - 1] == '\t')) return trim(s.substr(0, at));
    }
    return s;
}

bool read_string(const std::string& text, std::string& result) {
    if (!text.starts_with('"')) {
        result = text;
        return true;
    }
    std::string decoded;
    for (size_t i = 1; i < text.size(); ++i) {
        char ch = text[i];
        if (ch == '"') {
            if (i + 1 != text.size()) return false;
            result = std::move(decoded);
            return true;
        }
        if (ch == '\\') {
            if (++i == text.size()) return false;
            ch = text[i];
            switch (ch) {
                case 'n': ch = '\n'; break;
                case 'r': ch = '\r'; break;
                case 't': ch = '\t'; break;
                case '"': case '\\': break;
                default: return false;
            }
        }
        decoded.push_back(ch);
    }
    return false;
}

std::string write_string(const std::string& text) {
    if (text.find_first_of("#,;\"\r\n") == std::string::npos && trim(text) == text) return text;
    std::string encoded(1, '"');
    for (char ch : text) {
        switch (ch) {
            case '\n': encoded += "\\n"; break;
            case '\r': encoded += "\\r"; break;
            case '\t': encoded += "\\t"; break;
            case '"': case '\\': encoded.push_back('\\'); [[fallthrough]];
            default: encoded.push_back(ch); break;
        }
    }
    encoded.push_back('"');
    return encoded;
}

std::string lower(std::string s) {
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch + ('a' - 'A'));
    return s;
}

bool same_key(std::string_view a, std::string_view b) {
    const auto lower = [](char ch) { return ch >= 'A' && ch <= 'Z' ? char(ch + ('a' - 'A')) : ch; };
    return std::ranges::equal(a, b, [&](char x, char y) { return lower(x) == lower(y); });
}

bool read_bool(const std::string& v, bool* out) {
    if (v == "on" || v == "true" || v == "yes" || v == "1") return *out = true, true;
    if (v == "off" || v == "false" || v == "no" || v == "0") return *out = false, true;
    return false;
}
bool read_uint(std::string_view v, uint32_t lo, uint32_t hi, uint32_t* out) {
    if (v.starts_with('+')) v.remove_prefix(1);
    if (v.empty()) return false;
    uint32_t n = 0;
    const auto end = v.data() + v.size();
    const auto result = std::from_chars(v.data(), end, n);
    if (result.ec != std::errc{} || result.ptr != end || n < lo || n > hi) return false;
    *out = n;
    return true;
}
const char* on(bool b) { return b ? "on" : "off"; }
// "auto" (0:0), or W:H with both 1-10000.
bool read_aspect(const std::string& v, uint32_t* w, uint32_t* h) {
    if (v == "auto") return *w = 0, *h = 0, true;
    const size_t colon = v.find(':');
    uint32_t a = 0, b = 0;
    if (colon == std::string::npos || !read_uint(trim(v.substr(0, colon)), 1, 10000, &a) ||
        !read_uint(trim(v.substr(colon + 1)), 1, 10000, &b))
        return false;
    // 4:3 to 4:1, as the file's comment says: a narrower or wider shape was
    // read without a word, then drawn at 4:3 or 4:1 while the menu showed it.
    if (uint64_t(a) * 3 < uint64_t(b) * 4 || uint64_t(a) > uint64_t(b) * 4) return false;
    // What the menu's "21:9 ultrawide" wrote until it was 21:9 itself.
    if (a == 64 && b == 27) a = 21, b = 9;
    return *w = a, *h = b, true;
}

}  // namespace

std::string text_as_utf8(const std::string& text) { return text.starts_with("\xef\xbb\xbf") ? text.substr(3) : from_utf16(text); }

const char* control_name(Control c) { return info(c).name; }
const char* control_label(Control c) { return info(c).label; }

static constexpr std::pair<const char*, const char*> kExtraInputs[] = {
    {"paddle1", "Paddle 1"}, {"paddle2", "Paddle 2"}, {"paddle3", "Paddle 3"},
    {"paddle4", "Paddle 4"}, {"touchpad", "Touchpad"}, {"misc", "Share button"},
};
static_assert(std::size(kExtraInputs) == kPadInputCount - kExtraPaddle1);
const char* pad_input_label(Control input) {
    if (input < kControlCount) return control_label(input);
    return input > kControlCount && uint32_t(input) < kPadInputCount ? kExtraInputs[uint32_t(input) - kExtraPaddle1].second : "None";
}
const char* pad_input_name(Control input) {
    if (input < kControlCount) return control_name(input);
    return input > kControlCount && uint32_t(input) < kPadInputCount ? kExtraInputs[uint32_t(input) - kExtraPaddle1].first : "none";
}
bool key_reserved(const std::string& name) {
    return same_key(name, "Escape") || same_key(name, "F1") || same_key(name, "F3") || same_key(name, "F9") || same_key(name, "F11");
}

// touch_controls' values, in Settings::Touch's order.
constexpr std::string_view kTouch[] = {"auto", "always", "off"};

// touch_moved's: the parts moved, by name, each with how far in and up.
constexpr std::string_view kTouchPartNames[kTouchParts] = {"face", "left_trigger", "right_trigger", "white", "black", "pad"};
std::string touch_moves_text(const TouchMoves& moves) {
    std::string out;
    for (size_t k = 0; k < kTouchParts; ++k) {
        if (moves[k] == TouchMove{}) continue;
        if (!out.empty()) out += ", ";
        out.append(kTouchPartNames[k]).append(" ").append(std::to_string(moves[k].in)).append(" ").append(std::to_string(moves[k].up));
    }
    return out;
}
bool read_touch_moves(const std::string& text, TouchMoves* out) {
    TouchMoves moves{};
    std::istringstream parts(text);
    for (std::string part; std::getline(parts, part, ',');) {
        std::istringstream words(part);
        std::string name, more;
        int in = 0, up = 0;
        if (!(words >> name)) continue;  // (nothing between two commas)
        const auto at = std::ranges::find(kTouchPartNames, std::string_view(name));
        if (at == std::end(kTouchPartNames) || !(words >> in >> up) || words >> more || in < -2000 || in > 2000 || up < -2000 || up > 2000) return false;
        moves[size_t(at - std::begin(kTouchPartNames))] = {int16_t(in), int16_t(up)};
    }
    *out = moves;
    return true;
}

void default_keys(Settings& s) {
    for (uint32_t c = 0; c < kControlCount; ++c) s.keys[c] = info(Control(c)).keys;
}

void default_controls(Settings& s) {
    const Settings d;
    default_keys(s);
    s.pad = d.pad;
    s.rumble = d.rumble;
    s.rumble_strength = d.rumble_strength;
    s.stick_deadzone = d.stick_deadzone;
    s.stick_sensitivity = d.stick_sensitivity;
    s.trigger_deadzone = d.trigger_deadzone;
    s.keyboard_steering = d.keyboard_steering;
    s.tilt_steering = d.tilt_steering;
    s.second_keys = d.second_keys;
    s.show_keys = d.show_keys;
    s.face_letters = d.face_letters;
    s.stays_down = d.stays_down;
    s.keyboard_player = d.keyboard_player;
    s.touch = d.touch;
    s.touch_size = d.touch_size;
    s.touch_opacity = d.touch_opacity;
    s.touch_left_handed = d.touch_left_handed;
    s.touch_moved = d.touch_moved;
    s.phone_rumble = d.phone_rumble;
    s.touch_feel = d.touch_feel;
}

void default_display(Settings& s) {
    const Settings d;
    // (Not full screen: that's the window's, switched as the system allows.)
    set_original_display(s, false);
    s.scaling = d.scaling;
    s.smooth = d.smooth;
    s.fsr = d.fsr;
    s.sharpness = d.sharpness;
    s.smaa = d.smaa;
    s.fsr3 = d.fsr3;
    s.fsr3_mode = d.fsr3_mode;
    s.fsr3_fg = d.fsr3_fg;
    s.look = d.look;
    s.scanlines = d.scanlines;
    s.mask = d.mask;
    s.brightness = d.brightness, s.contrast = d.contrast, s.gamma = d.gamma, s.saturation = d.saturation;
    s.colour_aid = d.colour_aid;
    s.vsync = d.vsync;
    s.match_refresh = d.match_refresh;
    s.frame_rate = d.frame_rate;
    s.frame_limit = d.frame_limit;
    s.battery_sixty = d.battery_sixty;
    s.menu_size = d.menu_size;
    s.low_latency = d.low_latency;
    s.performance_overlay = d.performance_overlay;
    s.draw_distance = d.draw_distance;
    s.anisotropy = d.anisotropy;
    s.texture_packs = d.texture_packs;
    s.dump_textures = d.dump_textures;
    s.graphics_card = d.graphics_card;
    s.aspect_w = d.aspect_w;
    s.aspect_h = d.aspect_h;
    s.resolution = d.resolution;
    s.ease_resolution = d.ease_resolution;
    s.hud = d.hud;
    s.hud_placement = d.hud_placement;
    s.hud_inset_x = d.hud_inset_x;
    s.hud_inset_y = d.hud_inset_y;
}

void default_game(Settings& s) {
    const Settings d;
    s.draw_distance = d.draw_distance;
    s.opening_films = d.opening_films;
    s.field_of_view = d.field_of_view;
    s.hide_hud = d.hide_hud;
    s.auto_pause = d.auto_pause;
    s.pause_asleep = d.pause_asleep;
    s.volume = d.volume;
    s.muted = d.muted;
    s.mute_key = d.mute_key, s.mute_button = d.mute_button;
    s.night_mode = d.night_mode;
    s.mute_unfocused = d.mute_unfocused;
    s.mono = d.mono;
    s.balance = d.balance;
    s.sound_latency = d.sound_latency;
    s.channels = d.channels;
    s.sound_device = d.sound_device;
    s.language = d.language;
}

void bind_pad(Settings& s, Control c, Control from) {
    if (c >= kControlCount || uint32_t(from) >= kPadInputCount) return;  // (kControlCount: nothing presses it)
    const Control before = s.pad[c];
    for (uint32_t other = 0; other < kControlCount; ++other)
        if (other != c && from != kControlCount && s.pad[other] == from) s.pad[other] = before;
    s.pad[c] = from;
}

float aspect_ratio(const Settings& s, float screen) {
    return s.aspect_w && s.aspect_h ? float(s.aspect_w) / float(s.aspect_h) : screen;
}

void resolution_scale(const Settings& s, float aspect, uint32_t shown_lines, uint32_t* x, uint32_t* y) {
    const uint32_t down = s.resolution ? std::clamp(s.resolution, 1u, Settings::kMostResolution)
                                       : uint32_t(std::clamp<uint64_t>((uint64_t(shown_lines) + 240) / 480, 1, 4));
    // Across: as many as the picture is wider than 4:3, so its pixels stay
    // about square on screen (the game's 640 columns are stretched to it).
    *y = down;
    if (!std::isfinite(aspect) || aspect <= 0) aspect = 4.0f / 3.0f;
    const float across = std::clamp(float(down) * aspect * 0.75f, 1.0f, 8.0f);
    *x = uint32_t(std::lround(across));
}

// fsr3_mode's word for each (native for off: what antialiasing = fsr3 starts with).
static constexpr const char* kColourAids[] = {"off", "protanopia", "deuteranopia", "tritanopia"};
static const char* fsr3_mode_name(Settings::Fsr3 f) {
    switch (f) {
        case Settings::Fsr3::Quality: return "quality";
        case Settings::Fsr3::Balanced: return "balanced";
        case Settings::Fsr3::Performance: return "performance";
        default: return "native";
    }
}

Settings default_settings() {
    Settings s;
    default_keys(s);
    return s;
}

void set_original_display(Settings& s, bool original) {
    if (original == bool(s.enhanced_display)) return;
    if (original) {
        s.enhanced_display = std::make_shared<Settings>(s);
        s.smooth = false;
        s.fsr = false;
        s.smaa = false;
        s.fsr3 = Settings::Fsr3::Off;
        s.fsr3_fg = false;
        s.look = Settings::Look::Plain;
        s.brightness = s.contrast = s.gamma = s.saturation = 100;  // (not colour_aid: a player who needs it needs it here too)
        s.frame_rate = Settings::FrameRate::Original;
        s.anisotropy = 1;
        s.texture_packs = false;
        s.aspect_w = 4;
        s.aspect_h = 3;
        s.resolution = 1;
        s.draw_distance = 1;  // the console's: the comparison showed the far scenery the console never drew
        s.field_of_view = 100;
        s.hide_hud = false;
        s.hud_placement = Settings::HudPlacement::Original;
        return;
    }
    const auto enhanced = std::move(s.enhanced_display);
    s.smooth = enhanced->smooth;
    s.fsr = enhanced->fsr;
    s.smaa = enhanced->smaa;
    s.fsr3 = enhanced->fsr3;
    s.fsr3_fg = enhanced->fsr3_fg;
    s.look = enhanced->look;
    s.brightness = enhanced->brightness, s.contrast = enhanced->contrast, s.gamma = enhanced->gamma, s.saturation = enhanced->saturation;
    s.frame_rate = enhanced->frame_rate;
    s.anisotropy = enhanced->anisotropy;
    s.texture_packs = enhanced->texture_packs;
    s.aspect_w = enhanced->aspect_w;
    s.aspect_h = enhanced->aspect_h;
    s.resolution = enhanced->resolution;
    s.draw_distance = enhanced->draw_distance;
    s.field_of_view = enhanced->field_of_view;
    s.hide_hud = enhanced->hide_hud;
    s.hud_placement = enhanced->hud_placement;
}

std::string settings_text(const Settings& s) {
    if (s.enhanced_display) {
        Settings saved = s;
        set_original_display(saved, false);
        return settings_text(saved);
    }
    std::ostringstream o;
    o << "# Barbie Horse Adventures: Wild Horse Rescue QilinRecomp: settings. The settings menu (F1 or Esc in the\n"
         "# game, or Back and Start together on a controller) changes them and writes\n"
         "# them here; this file can be edited by hand too.\n\n";
    o << "[display]\n"
         "# Borderless, at the desktop's mode (F11 or Alt+Enter switch it).\n"
         "fullscreen = " << on(s.fullscreen) << "\n"
         "# integer: whole multiples of the picture (the sharpest); fit: the largest\n"
         "# that keeps its shape; stretch: the whole window.\n"
         "scaling = " << (s.scaling == Settings::Scaling::Integer ? "integer" : s.scaling == Settings::Scaling::Stretch ? "stretch" : "fit") << "\n"
         "# on: bilinear; off: sharp pixels (each of the game's pixels a solid block).\n"
         "smooth = " << on(s.smooth) << "\n"
         "# AMD FidelityFX Super Resolution 1 where the picture is shown larger than\n"
         "# the render resolution (not at whole multiples), and its sharpening, 0-100.\n"
         "fsr = " << on(s.fsr) << "\n"
         "sharpness = " << s.sharpness << "\n"
         "# Anti-aliasing: off, smaa (SMAA 1x: jagged edges smoothed, at the\n"
         "# render resolution, before any upscaling), or fsr3 (AMD FidelityFX Super\n"
         "# Resolution 3: the 3D scene smoothed over frames, and drawn smaller and\n"
         "# upscaled by fsr3_mode).\n"
         "antialiasing = " << (s.fsr3 != Settings::Fsr3::Off ? "fsr3" : s.smaa ? "smaa" : "off") << "\n"
         "# FSR 3: native (at the render resolution), or quality, balanced or\n"
         "# performance (drawn 1.5, 1.7 or 2 times smaller).\n"
         "fsr3_mode = " << fsr3_mode_name(s.fsr3 != Settings::Fsr3::Off ? s.fsr3 : s.fsr3_mode) << "\n"
         "# With FSR 3, its frame generation: a frame made halfway between each two\n"
         "# of the game's and shown between them (best with vsync).\n"
         "fsr3_frame_generation = " << on(s.fsr3_fg) << "\n"
         "# plain, or crt: a television's raster lines and phosphor stripes.\n"
         "look = " << (s.look == Settings::Look::Crt ? "crt" : "plain") << "\n"
         "# CRT: how dark the gaps between lines are, and the stripes' strength, 0-100.\n"
         "scanlines = " << s.scanlines << "\n"
         "mask = " << s.mask << "\n"
         "# The picture's colours, in percent of the game's own: brightness and\n"
         "# contrast 50-150, gamma 50-200 (above 100 lightens the dark parts),\n"
         "# saturation 0 (black and white) to 200.\n"
         "brightness = " << s.brightness << "\n"
         "contrast = " << s.contrast << "\n"
         "gamma = " << s.gamma << "\n"
         "saturation = " << s.saturation << "\n"
         "# Colours that are easily confused moved apart: off, protanopia or\n"
         "# deuteranopia (red and green), or tritanopia (blue and yellow).\n"
         "colour_aid = " << kColourAids[size_t(s.colour_aid)] << "\n"
         "# on: at the display's refresh, no tearing; off: the lowest latency.\n"
         "vsync = " << on(s.vsync) << "\n"
         "# on: with vsync and a frame rate of original or 60, full screen at a\n"
         "# multiple of 60 Hz where the desktop's rate isn't one and the screen has it.\n"
         "match_refresh = " << on(s.match_refresh) << "\n"
         "# Frames per second: original (the console's own), 60, display (the\n"
         "# screen's refresh rate), or unlimited (capped at the refresh rate with vsync).\n"
         "frame_rate = " << (s.frame_rate == Settings::FrameRate::Original ? "original"
                             : s.frame_rate == Settings::FrameRate::Sixty  ? "60"
                             : s.frame_rate == Settings::FrameRate::Display ? "display"
                                                                            : "unlimited") << "\n"
         "# With display and unlimited, no more frames per second than this: off, or\n"
         "# 30 to 1000.\n"
         "frame_limit = " << (s.frame_limit ? std::to_string(s.frame_limit) : std::string("off")) << "\n"
         "# A computer on its battery: on: 60 frames a second at most meanwhile, for a\n"
         "# charge that lasts longer.\n"
         "battery_sixty = " << on(s.battery_sixty) << "\n"
         "# on: with vsync, at most one frame waiting for the screen (the least lag).\n"
         "low_latency = " << on(s.low_latency) << "\n"
         "# on: the frame rate counter, top left (F3 switches it).\n"
         "performance_overlay = " << on(s.performance_overlay) << "\n"
         "# The size of the settings menu's text, 75-200 percent of what suits the window.\n"
         "menu_size = " << s.menu_size << "\n"
         "# The settings menu's own language: system, english, german, french, spanish, italian or dutch.\n"
         "menu_language = " << (s.menu_language >= 1 && s.menu_language <= std::size(kMenuLanguages) ? kMenuLanguages[s.menu_language - 1] : "system") << "\n"
         "# Texture filtering: 1 (the console's), 2, 4, 8 or 16.\n"
         "anisotropy = " << s.anisotropy << "\n"
         "# World draw distance: 1 (original), 2, 4, 8 or 16.\n"
         "draw_distance = " << s.draw_distance << "\n"
         "# texture_packs: PNG files named <width>x<height>_<hash>.png in\n"
         "# textures/load in the data folder (or in folders in it) are drawn in\n"
         "# their textures' place, at any size. dump_textures: every texture drawn\n"
         "# is saved there, so named, to textures/dump, once.\n"
         "texture_packs = " << on(s.texture_packs) << "\n"
         "dump_textures = " << on(s.dump_textures) << "\n"
         "# The graphics card that draws, by its name as the settings menu lists it; empty:\n"
         "# the best one. From the next start.\n"
         "graphics_card = " << write_string(s.graphics_card) << "\n"
         "# The picture's shape, width:height: auto (the screen's own), 4:3 (the\n"
         "# original), 16:10, 16:9, 21:9, 32:9, or any other from 4:3 to 4:1.\n"
         "# Wider than 4:3, the game's cameras see more at the sides.\n"
         "aspect = ";
    if (s.aspect_w && s.aspect_h) o << s.aspect_w << ":" << s.aspect_h;
    else o << "auto";
    o << "\n"
         "# The render resolution: auto (the window's size), or 1 (640x480, the\n"
         "# original) to 6 (2880 lines), its width following the picture's shape.\n"
         "resolution = ";
    if (s.resolution) o << s.resolution;
    else o << "auto";
    o << "\n"
         "# With auto: a step lower where the graphics card can't keep up with 60\n"
         "# frames a second (on or off).\n"
         "ease_resolution = " << (s.ease_resolution ? "on" : "off") << "\n"
         "# The HUD on pictures wider than 4:3, at its own shape: edges (each part at\n"
         "# the screen's edge it's nearest), middle (the 4:3 area, as on a 4:3 TV), or\n"
         "# stretched (as the game draws it).\n"
         "hud = " << (s.hud == Settings::Hud::Middle ? "middle" : s.hud == Settings::Hud::Stretched ? "stretched" : "edges") << "\n"
         "# The HUD's corners: original (where the game puts them) or custom (moved,\n"
         "# their size kept, to the insets below: 0-25 percent of the picture from\n"
         "# its edges, 0 against them).\n"
         "hud_placement = " << (s.hud_placement == Settings::HudPlacement::Custom ? "custom" : "original") << "\n"
         "hud_inset_x = " << s.hud_inset_x << "\n"
         "hud_inset_y = " << s.hud_inset_y << "\n"
         "# How wide the game's cameras see outdoors, 80-140 percent of their own.\n"
         "field_of_view = " << s.field_of_view << "\n"
         "# The picture without the HUD, for screenshots and videos: on or off.\n"
         "hide_hud = " << on(s.hide_hud) << "\n\n";
    o << "[controls]\n"
         "# Controllers use the Xbox controller's layout. These are the keyboard's\n"
         "# keys (SDL's names, several separated by commas; empty for none) and the\n"
         "# mouse's buttons: Mouse left, Mouse middle, Mouse right, Mouse back, Mouse forward.\n"
         "rumble = " << on(s.rumble) << "\n"
         "# The rumble's strength: 0-100 percent of what the game asks for.\n"
         "rumble_strength = " << s.rumble_strength << "\n"
         "# How much of each stick's travel from the centre reads as the centre,\n"
         "# 0-50 percent (the rest stretched over the whole range); 0: the game's own only.\n"
         "stick_deadzone = " << s.stick_deadzone << "\n"
         "# How fast the sticks answer: 100 as they are, up to 200 sooner, down to 50\n"
         "# later (finer steering). Pushed fully they always read fully.\n"
         "stick_sensitivity = " << s.stick_sensitivity << "\n"
         "# How much of a trigger's travel reads as not pressed, 0-50 percent (the rest\n"
         "# stretched over the whole range): for one that no longer rests at nothing.\n"
         "trigger_deadzone = " << s.trigger_deadzone << "\n"
         "# Steering with keys: how many milliseconds the left stick's keys take to\n"
         "# push it all the way, 0 (at once) to 500.\n"
         "keyboard_steering = " << s.keyboard_steering << "\n"
         "# A controller with Nintendo's letters: its A, B, X and Y are the game's by what is\n"
         "# printed on them (on), or by where they are on the Xbox controller (off).\n"
         "face_letters = " << on(s.face_letters) << "\n"
         "# Two players at one keyboard: the arrows, right Ctrl, right Shift, full stop,\n"
         "# slash and the number pad are controller 2. on or off.\n"
         "second_keys = " << on(s.second_keys) << "\n"
         "# on: which key is A, B, X and Y stands on the screen while no controller is connected.\n"
         "show_keys = " << on(s.show_keys) << "\n"
         "# Riding by leaning the controller (one with motion sensors, or the tablet\n"
         "# or phone) to a side: how many degrees turn all the way, 15 to 60; 0: off.\n"
         "tilt_steering = " << s.tilt_steering << "\n"
         "# A button that one press holds and the next lets go, while riding: none, a, b,\n"
         "# x, y, black, white, left_trigger or right_trigger.\n"
         "stays_down = " << (s.stays_down ? control_name(Control(s.stays_down - 1)) : "none") << "\n"
         "# The player the keyboard is: 1 (with controller 1), or 2, 3 or 4 for as long\n"
         "# as controller 1 is connected.\n"
         "keyboard_player = " << s.keyboard_player << "\n"
         "# The controller drawn on the screen, for fingers: auto (on a phone or tablet,\n"
         "# once it is touched with no controller connected), always, or off. Its size,\n"
         "# 50-150 percent, how solid it is, 10-100, and on: its sides swapped.\n"
         "touch_controls = " << kTouch[size_t(s.touch)] << "\n"
         "touch_size = " << s.touch_size << "\n"
         "touch_opacity = " << s.touch_opacity << "\n"
         "touch_left_handed = " << on(s.touch_left_handed) << "\n"
         "# Its buttons put elsewhere (the menu's \"Move the buttons\"): face, left_trigger,\n"
         "# right_trigger, white, black or pad, each with how far in and up; empty: none.\n"
         "touch_moved = " << touch_moves_text(s.touch_moved) << "\n"
         "# Android, on or off: the phone's own motor plays the rumble while no controller\n"
         "# is connected; and it ticks under each button pressed on the screen.\n"
         "phone_rumble = " << on(s.phone_rumble) << "\n"
         "touch_feel = " << on(s.touch_feel) << "\n";
    for (uint32_t c = 0; c < kControlCount; ++c) {
        o << control_name(Control(c)) << " = ";
        for (size_t k = 0; k < s.keys[c].size(); ++k) o << (k ? ", " : "") << write_string(s.keys[c][k]);
        o << "\n";
    }
    o << "\n[controller]\n"
         "# Which of the controller's buttons, triggers or stick directions (by the\n"
         "# names above, in the Xbox controller's layout) presses each control: each\n"
         "# its own by default. The settings menu exchanges two when one is moved.\n";
    for (uint32_t c = 0; c < kControlCount; ++c) o << control_name(Control(c)) << " = " << pad_input_name(s.pad[c]) << "\n";
    o << "\n[game]\n"
         "# on: the game pauses, with the settings menu up, when another window takes\n"
         "# the focus or controller 1 is unplugged.\n"
         "auto_pause = " << on(s.auto_pause) << "\n"
         "# on: the same once the computer is awake again after it slept.\n"
         "pause_asleep = " << on(s.pause_asleep) << "\n";
    o << "\n[sound]\n"
         "# 0-100.\n"
         "volume = " << s.volume << "\n"
         "# on: no sound at all; the volume stays as it is.\n"
         "muted = " << on(s.muted) << "\n"
         "# What turns that on and off in play: a key, by its name (\"M\"), and a button only\n"
         "# some controllers have: misc1 (share), touchpad, paddle1 to paddle4, or leftstick or\n"
         "# rightstick (the sticks pressed in). Empty: none.\n"
         "mute_key = " << write_string(s.mute_key) << "\n"
         "mute_button = " << s.mute_button << "\n"
         "# on: quiet sounds louder and loud ones quieter, for the evening.\n"
         "night_mode = " << on(s.night_mode) << "\n"
         "# Silent while another window has the focus: on or off.\n"
         "mute_unfocused = " << on(s.mute_unfocused) << "\n"
         "# on: the same sound from both sides, for one ear or one speaker.\n"
         "mono = " << on(s.mono) << "\n"
         "# 0 (the left side only) to 100 (the right only); 50: both as they are.\n"
         "balance = " << s.balance << "\n"
         "# Milliseconds of sound kept ready, 20-200: less is sooner heard, more is\n"
         "# safer on a slow computer. It grows by itself where the sound breaks up.\n"
         "latency = " << s.sound_latency << "\n"
         "# 0: the device's own (5.1 where it has six speakers), 2: stereo, 6: 5.1.\n"
         "channels = " << s.channels << "\n"
         "# The playback device, by its name as the settings menu lists it; empty: the\n"
         "# system's default, followed when that changes.\n"
         "device = " << write_string(s.sound_device) << "\n\n";
    o << "[console]\n"
         "# The game's text: 1 English, 3 German, 4 French, 5 Spanish, 6 Italian,\n"
         "# 7 Dutch (the disc's own tables; the voices stay English). From the next start.\n"
         "language = " << s.language << "\n"
         "# on: the makers' films before the title screen; off: straight to it.\n"
         "opening_films = " << on(s.opening_films) << "\n";
    return o.str();
}

Settings parse_settings(const std::string& text, std::vector<std::string>& warnings) {
    Settings s = default_settings();
    // A file an editor saved as UTF-16 (Notepad's "Unicode"), read as the
    // UTF-8 it says; and old Mac line ends (CR alone) as lines.
    std::string utf8 = text_as_utf8(text);  // a byte-order mark from an editor
    for (size_t at = 0; (at = utf8.find('\r', at)) != std::string::npos; ++at)
        if (at + 1 >= utf8.size() || utf8[at + 1] != '\n') utf8[at] = '\n';
    std::istringstream in(utf8);
    std::string line, section;
    bool fsr3_on = false;  // antialiasing = fsr3, in fsr3_mode
    Settings::Fsr3 fsr3_mode = Settings::Fsr3::Native;
    for (int n = 1; std::getline(in, line); ++n) {
        line = trim(line.substr(0, separator(line, '#')));
        // Empty, or a whole-line comment in the other INI convention (';'),
        // which a hand edit may use: neither is a setting.
        if (line.empty() || line.front() == ';') continue;
        if (line.front() == '[') {
            // ("[display] ; the picture" was "not a setting", and what
            // followed was read in the section before.)
            const size_t end = line.find(']');
            const std::string rest = end == std::string::npos ? std::string("?") : trim(line.substr(end + 1));
            if (rest.empty() || rest.front() == ';') {
                section = lower(trim(line.substr(1, end - 1)));
                continue;
            }
        }
        const size_t eq = line.find('=');
        auto warn = [&](const std::string& why) { warnings.push_back("line " + std::to_string(n) + ": " + why + " (ignored)"); };
        if (eq == std::string::npos) {
            warn("not a setting");
            continue;
        }
        // Names and words are read whatever their case ("VSync = On", as a
        // hand edit may have it); the keyboard keys and the sound device keep theirs.
        const std::string key = lower(trim(line.substr(0, eq))), written = trim(line.substr(eq + 1));
        const bool key_list = (section == "sound" && key == "mute_key") || (section == "controls" && std::ranges::any_of(std::views::iota(0u, uint32_t(kControlCount)), [&](uint32_t c) {
                                  return key == control_name(Control(c));
                              }));
        const std::string v = key_list ? written : without_semicolon_comment(written), lv = lower(v);
        bool ok = true;
        if (section == "display") {
            if (key == "fullscreen") ok = read_bool(lv, &s.fullscreen);
            else if (key == "scaling") {
                if (lv == "integer") s.scaling = Settings::Scaling::Integer;
                else if (lv == "fit") s.scaling = Settings::Scaling::Fit;
                else if (lv == "stretch") s.scaling = Settings::Scaling::Stretch;
                else ok = false;
            } else if (key == "smooth") ok = read_bool(lv, &s.smooth);
            else if (key == "fsr") ok = read_bool(lv, &s.fsr);
            else if (key == "sharpness") ok = read_uint(v, 0, 100, &s.sharpness);
            else if (key == "antialiasing") {
                ok = lv == "smaa" || lv == "off" || lv == "fsr3";
                if (ok) s.smaa = lv == "smaa", fsr3_on = lv == "fsr3";
            } else if (key == "fsr3_frame_generation") {
                ok = read_bool(lv, &s.fsr3_fg);
            } else if (key == "fsr3_mode") {
                ok = true;
                if (lv == "native") fsr3_mode = Settings::Fsr3::Native;
                else if (lv == "quality") fsr3_mode = Settings::Fsr3::Quality;
                else if (lv == "balanced") fsr3_mode = Settings::Fsr3::Balanced;
                else if (lv == "performance") fsr3_mode = Settings::Fsr3::Performance;
                else ok = false;
            }
            else if (key == "look") {
                if (lv == "plain") s.look = Settings::Look::Plain;
                else if (lv == "crt") s.look = Settings::Look::Crt;
                else ok = false;
            } else if (key == "scanlines") ok = read_uint(v, 0, 100, &s.scanlines);
            else if (key == "mask") ok = read_uint(v, 0, 100, &s.mask);
            else if (key == "brightness") ok = read_uint(v, 50, 150, &s.brightness);
            else if (key == "contrast") ok = read_uint(v, 50, 150, &s.contrast);
            else if (key == "gamma") ok = read_uint(v, 50, 200, &s.gamma);
            else if (key == "saturation") ok = read_uint(v, 0, 200, &s.saturation);
            else if (key == "colour_aid") {
                const auto at = std::ranges::find(kColourAids, lv);
                ok = at != std::end(kColourAids);
                if (ok) s.colour_aid = Settings::ColourAid(uint8_t(at - std::begin(kColourAids)));
            } else if (key == "match_refresh") ok = read_bool(lv, &s.match_refresh);
            else if (key == "frame_limit") ok = lv == "off" ? (s.frame_limit = 0, true) : read_uint(v, 30, 1000, &s.frame_limit);
            else if (key == "menu_size") ok = read_uint(v, 75, 200, &s.menu_size);
            else if (key == "menu_language") {
                const auto at = std::ranges::find(kMenuLanguages, std::string_view(lv), [](const char* name) { return std::string_view(name); });
                ok = lv == "system" || at != std::end(kMenuLanguages);
                if (ok) s.menu_language = lv == "system" ? 0 : uint32_t(at - std::begin(kMenuLanguages)) + 1;
            }
            else if (key == "vsync") ok = read_bool(lv, &s.vsync);
            else if (key == "frame_rate") {
                if (lv == "original") s.frame_rate = Settings::FrameRate::Original;
                else if (lv == "60") s.frame_rate = Settings::FrameRate::Sixty;
                else if (lv == "display") s.frame_rate = Settings::FrameRate::Display;
                else if (lv == "unlimited") s.frame_rate = Settings::FrameRate::Unlimited;
                else ok = false;
            } else if (key == "battery_sixty") ok = read_bool(lv, &s.battery_sixty);
            else if (key == "low_latency") ok = read_bool(lv, &s.low_latency);
            else if (key == "performance_overlay") ok = read_bool(lv, &s.performance_overlay);
            else if (key == "draw_distance") {
                uint32_t asked = 0;
                ok = read_uint(v, 1, 16, &asked) && (asked & (asked - 1)) == 0;
                if (ok) s.draw_distance = asked;
            }
            else if (key == "anisotropy") {
                // 1, 2, 4, 8 or 16, as the menu offers (3 showed as "3x" with none chosen).
                uint32_t asked = 0;
                ok = read_uint(v, 1, 16, &asked) && (asked & (asked - 1)) == 0;
                if (ok) s.anisotropy = asked;
            }
            else if (key == "texture_packs") ok = read_bool(lv, &s.texture_packs);
            else if (key == "dump_textures") ok = read_bool(lv, &s.dump_textures);
            else if (key == "graphics_card") ok = read_string(v, s.graphics_card);
            else if (key == "aspect") ok = read_aspect(lv, &s.aspect_w, &s.aspect_h);
            else if (key == "hud") {
                if (lv == "edges") s.hud = Settings::Hud::Edges;
                else if (lv == "middle") s.hud = Settings::Hud::Middle;
                else if (lv == "stretched") s.hud = Settings::Hud::Stretched;
                else ok = false;
            } else if (key == "hud_placement") {
                if (lv == "original") s.hud_placement = Settings::HudPlacement::Original;
                else if (lv == "custom") s.hud_placement = Settings::HudPlacement::Custom;
                else ok = false;
            } else if (key == "hud_inset_x") ok = read_uint(v, 0, 25, &s.hud_inset_x);
            else if (key == "hud_inset_y") ok = read_uint(v, 0, 25, &s.hud_inset_y);
            else if (key == "hide_hud") ok = read_bool(lv, &s.hide_hud);
            else if (key == "field_of_view") ok = read_uint(v, 80, 140, &s.field_of_view);
            else if (key == "ease_resolution") ok = read_bool(lv, &s.ease_resolution);
            else if (key == "resolution") ok = lv == "auto" ? (s.resolution = 0, true) : read_uint(v, 1, Settings::kMostResolution, &s.resolution);
            else ok = false;
        } else if (section == "controls") {
            if (key == "rumble") {
                ok = read_bool(lv, &s.rumble);
            } else if (key == "rumble_strength") {
                ok = read_uint(v, 0, 100, &s.rumble_strength);
            } else if (key == "stick_deadzone") {
                ok = read_uint(v, 0, 50, &s.stick_deadzone);
            } else if (key == "stick_sensitivity") {
                ok = read_uint(v, 50, 200, &s.stick_sensitivity);
            } else if (key == "stays_down") {
                uint32_t c = 0;
                while (c <= kCtlRightTrigger && lv != control_name(Control(c))) ++c;
                ok = c <= kCtlRightTrigger || lv == "none";
                if (ok) s.stays_down = lv == "none" ? 0 : c + 1;
            } else if (key == "face_letters") {
                ok = read_bool(lv, &s.face_letters);
            } else if (key == "show_keys") {
                ok = read_bool(lv, &s.show_keys);
            } else if (key == "second_keys") {
                ok = read_bool(lv, &s.second_keys);
            } else if (key == "tilt_steering") {
                ok = read_uint(v, 0, 60, &s.tilt_steering);
            } else if (key == "keyboard_steering") {
                ok = read_uint(v, 0, 500, &s.keyboard_steering);
            } else if (key == "trigger_deadzone") {
                ok = read_uint(v, 0, 50, &s.trigger_deadzone);
            } else if (key == "keyboard_player") {
                ok = read_uint(v, 1, 4, &s.keyboard_player);
            } else if (key == "touch_controls") {
                const auto at = std::ranges::find(kTouch, std::string_view(lv));
                ok = at != std::end(kTouch);
                if (ok) s.touch = Settings::Touch(at - std::begin(kTouch));
            } else if (key == "touch_size") {
                ok = read_uint(v, 50, 150, &s.touch_size);
            } else if (key == "touch_opacity") {
                ok = read_uint(v, 10, 100, &s.touch_opacity);
            } else if (key == "touch_left_handed") {
                ok = read_bool(lv, &s.touch_left_handed);
            } else if (key == "touch_moved") {
                ok = read_touch_moves(lv, &s.touch_moved);
            } else if (key == "phone_rumble") {
                ok = read_bool(lv, &s.phone_rumble);
            } else if (key == "touch_feel") {
                ok = read_bool(lv, &s.touch_feel);
            } else {
                uint32_t c = 0;
                while (c < kControlCount && key != control_name(Control(c))) ++c;
                if (c == kControlCount) {
                    ok = false;
                } else {
                    std::vector<std::string> keys;
                    for (size_t start = 0; start < v.size();) {
                        const size_t size = separator(std::string_view(v).substr(start), ',');
                        std::string k;
                        if (!read_string(trim(v.substr(start, size)), k)) {
                            ok = false;
                            break;
                        }
                        if (!k.empty() && !key_reserved(k) &&
                            std::ranges::none_of(keys, [&](const std::string& existing) { return same_key(k, existing); }))
                            keys.push_back(std::move(k));
                        if (size == std::string::npos) break;
                        start += size + 1;
                    }
                    if (ok) s.keys[c] = std::move(keys);
                }
            }
        } else if (section == "controller") {
            uint32_t c = 0, from = 0;
            while (c < kControlCount && key != control_name(Control(c))) ++c;
            while (from < kPadInputCount && lv != pad_input_name(Control(from))) ++from;
            ok = c < kControlCount && from < kPadInputCount;
            // As the menu binds: the control that had it takes this one's
            // old button, so every button stays bound once ("a = b" alone
            // left the A button pressing nothing and B pressing two).
            if (ok) bind_pad(s, Control(c), Control(from));
        } else if (section == "game") {
            if (key == "auto_pause") ok = read_bool(lv, &s.auto_pause);
            else if (key == "pause_asleep") ok = read_bool(lv, &s.pause_asleep);
            else ok = false;
        } else if (section == "sound") {
            if (key == "volume") ok = read_uint(v, 0, 100, &s.volume);
            else if (key == "mute_unfocused") ok = read_bool(lv, &s.mute_unfocused);
            else if (key == "mono") ok = read_bool(lv, &s.mono);
            else if (key == "muted") ok = read_bool(lv, &s.muted);
            else if (key == "mute_key") ok = read_string(v, s.mute_key);
            else if (key == "mute_button") s.mute_button = lv, ok = true;
            else if (key == "night_mode") ok = read_bool(lv, &s.night_mode);
            else if (key == "balance") ok = read_uint(v, 0, 100, &s.balance);
            else if (key == "latency") ok = read_uint(v, 20, 200, &s.sound_latency);
            else if (key == "channels") {
                uint32_t asked = 0;
                ok = read_uint(v, 0, 6, &asked) && (asked == 0 || asked == 2 || asked == 6);
                if (ok) s.channels = asked;
            } else if (key == "device") {
                ok = read_string(v, s.sound_device);
            }
            else ok = false;
        } else if (section == "console") {
            if (key == "language") {
                uint32_t asked = 0;
                ok = read_uint(v, 1, 7, &asked) && asked != 2;  // 2 Japanese: not on this disc
                if (ok) s.language = asked;
            } else if (key == "opening_films") ok = read_bool(lv, &s.opening_films);
            else ok = false;
        } else {
            ok = false;
        }
        if (!ok) warn("can't read \"" + line + "\"");
    }
    s.fsr3 = fsr3_on ? fsr3_mode : Settings::Fsr3::Off;
    s.fsr3_mode = fsr3_mode;
    return s;
}

std::filesystem::path default_data_folder() {
    // Windows: the variable as UTF-16, so a user name outside the code page works.
    auto env = [](const char* n) -> std::filesystem::path {
#if defined(_WIN32)
        const std::wstring key(n, n + std::strlen(n));
        const wchar_t* v = _wgetenv(key.c_str());
#else
        const char* v = std::getenv(n);
#endif
        return v && *v ? std::filesystem::path(v) : std::filesystem::path();
    };
    if (const auto managed = env("QILIN_SAVE_DIR"); !managed.empty()) return managed;
#if defined(_WIN32)
    std::filesystem::path base = env("LOCALAPPDATA");
#elif defined(QILIN_IOS)
    // iPadOS and iOS: in the app's Documents (its HOME is its container),
    // which the Files app shows (On My iPad, the game), so players can see
    // and copy their saves, and backups take them.
    std::filesystem::path base = env("HOME");
    if (!base.empty()) base /= "Documents";
#elif defined(__APPLE__)
    std::filesystem::path base = env("HOME");
    if (!base.empty()) base /= "Library/Application Support";
#else
    std::filesystem::path base = env("XDG_DATA_HOME");
    if (base.empty() && !env("HOME").empty()) base = env("HOME") / ".local/share";
#endif
    if (base.empty()) base = ".";
    return base / "qilin" / "wildhorserescue";
}

std::filesystem::path settings_file(const std::filesystem::path& folder) { return folder / "wildhorserescue.ini"; }
uint32_t menu_language_in(const std::filesystem::path& folder) {
    std::string text;
    std::vector<std::string> warnings;
    return read_file(settings_file(folder), text) ? parse_settings(text, warnings).menu_language : 0;
}

namespace {
// The text of each settings file as last read or written here: what is
// found there instead at a save was written by someone else.
std::mutex g_seen_mutex;  // (the menu's saves are written on a thread of their own)
std::map<std::filesystem::path, std::string>& last_seen() {
    static std::map<std::filesystem::path, std::string> texts;
    return texts;
}
void seen(const std::filesystem::path& path, const std::string& text) {
    const std::lock_guard lock(g_seen_mutex);
    last_seen()[path] = text;
}
// Zeros in it, or nothing but blanks: no hand edit makes the one and hardly
// any the other; a power cut before the bytes reached the disk makes both.
bool damaged_text(const std::string& text) {
    const std::string plain = from_utf16(text);
    return plain.find('\0') != std::string::npos || trim(plain).empty();
}
}  // namespace

Settings load_settings(const std::filesystem::path& folder) {
    const std::filesystem::path path = settings_file(folder);
    std::string text;
    if (!read_file_waiting(path, text)) {
        Settings defaults = default_settings();
        std::error_code ec;
        // Check the entry itself, including dangling links.
        const auto status = std::filesystem::symlink_status(path, ec);
        if (status.type() == std::filesystem::file_type::not_found) {
            std::filesystem::create_directories(folder, ec);
            if (text = settings_text(defaults); !ec && atomic_create(path, text)) {
                seen(path, text);
                defaults.first_start = true;
                return defaults;
            }
        }
        // Another process may have published its settings while this one started.
        if (!read_file_waiting(path, text)) {
            const bool there = std::filesystem::symlink_status(path, ec).type() != std::filesystem::file_type::not_found;
            if (there) {
                std::lock_guard lock(g_unreadable_mutex);
                g_unreadable.push_back(path);
            }
            std::printf("qilin_run: can't read or initialize the settings at %s; using defaults%s\n", qilin::utf8_path(path).c_str(),
                        there ? " (the file is left as it is: changes made in the menu last until the game closes)" : "");
            return defaults;
        }
    }
    seen(path, text);
    // Damaged (a power cut as it was written: zeros, or nothing), every
    // setting was at its default, the keys and buttons too: the file as it
    // was at the last good start instead, the damaged one kept aside.
    std::filesystem::path good = path;
    good += ".last";
    const bool damaged = damaged_text(text);
    if (std::string last; damaged && read_file(good, last) && !damaged_text(last)) {
        // (A second damaged file took the first one's place, with what could still be read in it.)
        const std::filesystem::path aside = keep_aside(path, ".damaged", text);
        std::printf("qilin_run: %s was damaged%s; the settings of the last start are used\n", qilin::utf8_path(path.filename()).c_str(),
                    aside.empty() ? "" : (" (kept as " + qilin::utf8_path(aside.filename()) + ")").c_str());
        text = std::move(last);
        if (atomic_write(path, text)) seen(path, text);
    }
    std::vector<std::string> warnings;
    Settings s = parse_settings(text, warnings);
    for (const std::string& w : warnings) std::printf("qilin_run: %s, %s\n", qilin::utf8_path(path).c_str(), w.c_str());
    // The lines that couldn't be read go when the menu next writes the file:
    // the file as it was is kept beside it, so a hand edit isn't lost.
    if (!warnings.empty()) {
        if (const std::filesystem::path backup = keep_aside(path, ".bak", text); !backup.empty())
            std::printf("qilin_run: the settings file as it was is kept in %s\n", qilin::utf8_path(backup).c_str());
    } else if (std::string last; !damaged && (!read_file(good, last) || last != text)) {
        atomic_write(good, text);  // (a good start's, for the next damaged one)
    }
    return s;
}

std::vector<std::string> changed_settings(const Settings& s) {
    Settings shown = s;
    shown.sound_device.clear();
    const auto lines = [](const Settings& of) {
        std::vector<std::string> found;
        std::string section;
        std::istringstream in(settings_text(of));
        for (std::string line; std::getline(in, line);) {
            if (line.starts_with('[')) section = line;
            else if (!line.empty() && !line.starts_with('#')) found.push_back(section + line);
        }
        return found;
    };
    const std::vector<std::string> usual = lines(default_settings());
    std::vector<std::string> changed;
    for (const std::string& line : lines(shown))
        if (std::ranges::find(usual, line) == usual.end()) changed.push_back(line.substr(line.find(']') + 1));
    return changed;
}

bool save_settings(const std::filesystem::path& folder, const Settings& s) {
    const std::filesystem::path file = settings_file(folder);
    if (unreadable(file)) return false;  // said on screen as not saved (the menu)
    const std::string text = settings_text(s);
    if (std::string there; read_file_waiting(file, there)) {
        // Nothing changed: not written again each time the menu closes (a
        // synced folder sent it anew, and a read-only file was reported as
        // unsaved with nothing to save).
        if (there == text) {
            seen(file, text);
            return true;
        }
        // Changed by someone else since it was read: a player editing the
        // file with the game open lost the edit, without a word, at the next
        // F3 or visit to the menu. It is kept beside it.
        bool edited = false;
        {
            const std::lock_guard lock(g_seen_mutex);
            const auto at = last_seen().find(file);
            edited = at != last_seen().end() && at->second != there;
        }
        if (edited) {
            std::filesystem::path aside = file;
            aside += ".edited";
            if (atomic_write(aside, there))
                std::printf("qilin_run: %s was changed while the game ran; that copy is kept as %s\n", qilin::utf8_path(file.filename()).c_str(), qilin::utf8_path(aside.filename()).c_str());
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (ec) return false;
    // A settings file that is a link (to a copy kept in a synced or shared
    // folder) is written where it points: replacing the link itself with a
    // file cut the player's copy off without a word.
    std::filesystem::path path = file;
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(path, ec)) && !ec) {
        const std::filesystem::path target = std::filesystem::canonical(path, ec);
        if (!ec) path = target;
    }
    // Replaced whole through a checked, synced temporary (file_store.hpp): a
    // full disk or a crash leaves the settings that were there.
    if (!atomic_write(path, text)) return false;
    seen(file, text);
    return true;
}

}  // namespace qilin::platform
