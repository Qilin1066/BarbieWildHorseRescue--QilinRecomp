// The settings file: what is written reads back the same, every key is
// there, and a line that can't be read is named and left at its default.
// No window, no game files.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include <thread>

#include "file_store.hpp"
#include "path.hpp"
#include "quick_choice.hpp"
#include "easy_controls.hpp"
#include "settings.hpp"
#include "ui/menu_scale.hpp"
#include "ui/menu_shortcut.hpp"
#include "ui/refused_text.hpp"
#include "ui/screenshot_name.hpp"
#include "window_place.hpp"

using namespace qilin::platform;

namespace {

// The variable default_data_folder() starts from on this platform, set to
// a folder for the test and put back afterwards.
#if defined(_WIN32)
const wchar_t* const kDataVar = L"LOCALAPPDATA";
#elif defined(__APPLE__)
const char* const kDataVar = "HOME";  // + Library/Application Support
#else
const char* const kDataVar = "XDG_DATA_HOME";
#endif
struct DataVar {
    std::optional<std::filesystem::path::string_type> old;
    DataVar() {
#if defined(_WIN32)
        if (const wchar_t* v = _wgetenv(kDataVar)) old = v;
#else
        if (const char* v = std::getenv(kDataVar)) old = v;
#endif
    }
    static void set(const std::filesystem::path::value_type* v) {
#if defined(_WIN32)
        _wputenv_s(kDataVar, v ? v : L"");
#else
        if (v) setenv(kDataVar, v, 1);
        else unsetenv(kDataVar);
#endif
    }
    ~DataVar() { set(old ? old->c_str() : nullptr); }
};

int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

bool has(const std::string& text, const char* what) { return text.find(what) != std::string::npos; }


// The menu's own rules, which need no window.
// Two screenshots in a second don't take each other's place.
void screenshot_names() {
    std::vector<std::string> there;
    const auto take = [&] {
        there.push_back(qilin::screenshot_name(2026, 3, 9, 7, 5, 1, [&](const std::string& n) { return std::ranges::find(there, n) != there.end(); }));
        return there.back();
    };
    CHECK(take() == "2026-03-09 07-05-01.png");
    CHECK(take() == "2026-03-09 07-05-01 (2).png" && take() == "2026-03-09 07-05-01 (3).png");
    CHECK(qilin::screenshot_name(2026, 3, 9, 7, 5, 1, [](const std::string&) { return true; }).empty());
}

// What the menu says of an option that isn't running.
void refused_options() {
    CHECK(qilin::refused_option("SMAA", true).starts_with("SMAA is off: the graphics card has too little free memory"));
    CHECK(qilin::refused_option("FSR 3", false) == "FSR 3 is off: this graphics card can't run it.");
    CHECK(qilin::refused_resolution(4, 4, 4, 4, true).empty());
    CHECK(qilin::refused_resolution(5, 4, 2, 2, true) == "In use: 1280x960. The graphics card has too little free memory for 3200x1920.");
    CHECK(qilin::refused_resolution(5, 4, 4, 4, false).starts_with("In use: 2560x1920. The graphics card's largest picture"));
}

// What the game sees of Back and Start meanwhile: neither on the way to the
// menu, a lone press a little late, a short tap not lost.
void menu_shortcut_in_the_game() {
    using qilin::MenuShortcut;
    constexpr unsigned back = MenuShortcut::kBack, start = MenuShortcut::kStart;
    {
        MenuShortcut m;
        CHECK(!m.button(1, true, true, false, true, 1000) && m.game_buttons(1, start, 1100) == 0);
        CHECK(m.button(1, false, true, false, true, 1120));
        CHECK(m.game_buttons(1, start | back, 1130) == 0 && m.game_buttons(1, start | back, 5000) == 0);
        m.button(1, true, false, true, true, 5100);
        CHECK(m.game_buttons(1, back, 5110) == 0);
        m.button(1, false, false, true, true, 5200);
        CHECK(m.game_buttons(1, 0, 5210) == 0 && m.game_buttons(1, start, 6000) == start);
    }
    {
        MenuShortcut m;
        m.button(2, true, true, false, true, 0);
        CHECK(m.game_buttons(2, start, 10) == 0 && m.game_buttons(2, start, MenuShortcut::kChordMs) == start);
        m.button(3, true, true, false, true, 2000);
        CHECK(m.game_buttons(3, start, 2010) == 0);
        m.button(3, true, false, false, true, 2040);
        CHECK(m.game_buttons(3, 0, 2050) == start && m.game_buttons(3, 0, 2040 + MenuShortcut::kTapMs) == 0);
    }
    {
        MenuShortcut m;
        CHECK(m.button(5, true, true, true, true, 0) && m.game_buttons(5, start, 1000) == 0);  // Start closed the menu: not the game's too
        m.button(6, true, true, false, false, 0);
        CHECK(m.game_buttons(6, start, 10) == start);  // the shortcut can't fire: nothing held back
    }
}

}  // namespace

int main() {
    screenshot_names();
    refused_options();
    menu_shortcut_in_the_game();
    {
        std::vector<std::string> warnings;
        Settings s = parse_settings("[ sound ]\nvolume = +20\nvolume = -4294967276\n[display]\naspect = 16 : 9\n", warnings);
        CHECK(s.volume == 20 && s.aspect_w == 16 && s.aspect_h == 9);
        CHECK(warnings.size() == 1 && warnings[0].ends_with("(ignored)"));
        std::string numeric = "[sound]\nvolume=25";
        numeric.push_back('\0');
        numeric += "trailing\n";
        warnings.clear();
        CHECK(parse_settings(numeric, warnings).volume == default_settings().volume && warnings.size() == 1);

        s.sound_device = "  USB #2 \"studio\" \\ path\nmodel\t";
        s.keys[kCtlA] = {",", "#", "Right Shift"};
        warnings.clear();
        Settings back = parse_settings(settings_text(s), warnings);
        CHECK(warnings.empty() && back.sound_device == s.sound_device && back.keys[kCtlA] == s.keys[kCtlA]);

        back = parse_settings("[controls]\na = f9, escape, F1, f11, Space, space, Z\nb = I\nb = \"incomplete\n", warnings);
        CHECK(back.keys[kCtlA] == std::vector<std::string>({"Space", "Z"}));
        CHECK(back.keys[kCtlB] == std::vector<std::string>({"I"}));
        CHECK(warnings.size() == 1);

        uint32_t x = 0, y = 0;
        s.resolution = 0;
        resolution_scale(s, std::numeric_limits<float>::quiet_NaN(), UINT32_MAX, &x, &y);
        CHECK(x == 4 && y == 4);
        resolution_scale(s, std::numeric_limits<float>::max(), 960, &x, &y);
        CHECK(x == 8 && y == 2);
    }


    // The defaults: written, read back, written again: the same text, no warnings.
    {
        const Settings d = default_settings();
        const std::string text = settings_text(d);
        std::vector<std::string> warnings;
        const Settings back = parse_settings(text, warnings);
        CHECK(warnings.empty());
        CHECK(settings_text(back) == text);
        for (const char* section : {"[display]", "[controls]", "[sound]", "[console]"}) CHECK(has(text, section));
        for (const char* key : {"fullscreen =", "scaling =", "smooth =", "fsr =", "sharpness =", "antialiasing =", "fsr3_mode =", "fsr3_frame_generation =", "performance_overlay =", "look =", "scanlines =", "mask =",
                                "brightness =", "contrast =", "gamma =", "saturation =", "colour_aid =", "match_refresh =", "frame_limit = off", "menu_size =", "menu_language = system", "mono =", "balance =", "latency =",
                                "vsync =", "frame_rate =", "low_latency =", "anisotropy =", "texture_packs =", "dump_textures =", "graphics_card =", "auto_pause =", "pause_asleep =", "aspect =", "resolution =", "hud =", "rumble =",
                                "hud_placement =", "hud_inset_x =", "hud_inset_y =",
                                "volume =", "channels =", "language ="})
            CHECK(has(text, key));
        // Every control of the Xbox controller has a line, and the defaults give the keyboard the face buttons.
        for (uint32_t c = 0; c < kControlCount; ++c) CHECK(has(text, control_name(Control(c))));
        CHECK(!d.keys[kCtlA].empty() && !d.keys[kCtlStart].empty());
        CHECK(has(text, "Wild Horse Rescue"));
        CHECK(settings_file("folder").filename() == "wildhorserescue.ini");
    }
    // Everything changed from its default survives the round trip.
    {
        Settings s = default_settings();
        s.fullscreen = true;
        s.scaling = Settings::Scaling::Integer;
        s.smooth = true;
        s.fsr = true;
        s.sharpness = 35;
        s.smaa = true;
        s.look = Settings::Look::Crt;
        s.scanlines = 10;
        s.mask = 90;
        s.vsync = false;
        s.frame_rate = Settings::FrameRate::Unlimited;
        s.brightness = 120, s.contrast = 85, s.gamma = 140, s.saturation = 0;
        s.colour_aid = Settings::ColourAid::Tritanopia;
        s.match_refresh = true, s.frame_limit = 90, s.menu_size = 150, s.menu_language = 3;
        s.mono = true, s.balance = 35, s.sound_latency = 120;
        s.low_latency = false;
        s.performance_overlay = true;
        s.anisotropy = 16;
        s.texture_packs = false, s.dump_textures = true;
        s.aspect_w = 21, s.aspect_h = 9;
        s.resolution = 3;
        s.hud = Settings::Hud::Middle;
        s.hud_placement = Settings::HudPlacement::Custom;
        s.hud_inset_x = 5;
        s.hud_inset_y = 25;
        s.rumble = false;
        s.keys[kCtlA] = {"Z", "Return"};
        s.keys[kCtlBlack].clear();
        s.volume = 5;
        s.channels = 6;
        s.sound_device = "USB interface";
        s.language = 4;
        s.opening_films = false, s.field_of_view = 125, s.trigger_deadzone = 30, s.keyboard_steering = 180, s.hide_hud = true, s.tilt_steering = 35, s.ease_resolution = false, s.second_keys = true, s.show_keys = true, s.stays_down = 8;
        std::vector<std::string> warnings;
        const Settings b = parse_settings(std::string("\xEF\xBB\xBF") + settings_text(s), warnings);  // read past an editor's byte-order mark
        CHECK(warnings.empty());
        CHECK(b.fullscreen && b.scaling == Settings::Scaling::Integer && b.smooth && b.fsr && b.sharpness == 35 && b.smaa);
        CHECK(b.look == Settings::Look::Crt && b.scanlines == 10 && b.mask == 90 && !b.vsync);
        CHECK(b.brightness == 120 && b.contrast == 85 && b.gamma == 140 && b.saturation == 0 && b.colour_aid == Settings::ColourAid::Tritanopia);
        CHECK(b.match_refresh && b.frame_limit == 90 && b.menu_size == 150 && b.menu_language == 3 && b.mono && b.balance == 35 && b.sound_latency == 120);
        CHECK(!b.opening_films && b.field_of_view == 125 && b.trigger_deadzone == 30 && b.keyboard_steering == 180 && b.hide_hud && b.tilt_steering == 35 && !b.ease_resolution && b.second_keys && b.show_keys && b.stays_down == 8);
        {  // By hand, in any case; what there is none of leaves them off.
            std::vector<std::string> notes;
            CHECK(parse_settings("[controls]\nstays_down = b\n", notes).stays_down == 2 && notes.empty());
            CHECK(!parse_settings("[controls]\nstays_down = start\n", notes).stays_down && notes.size() == 1);
            CHECK(parse_settings("[display]\nfield_of_view = 79\n[controls]\ntrigger_deadzone = 51\n", notes).field_of_view == 100 && notes.size() == 3);
        }
        {  // The simple controls: each whole, known again, every key a control's alone, and the keyboard's leave the controller's.
            Settings simple = default_settings();
            for (const EasyControls which : {EasyControls::KeysLeftHand, EasyControls::KeysRightHand, EasyControls::KeysAndMouse}) {
                choose_easy(simple, which);
                CHECK(has_easy(simple, which) && simple.pad == default_pad_map());
                std::vector<std::string> keys;
                for (const Control control : {kCtlLeftStickUp, kCtlLeftStickDown, kCtlLeftStickLeft, kCtlLeftStickRight, kCtlA, kCtlB, kCtlX, kCtlY, kCtlStart, kCtlUp, kCtlDown})
                    CHECK(!simple.keys[control].empty());
                for (const auto& list : simple.keys) keys.insert(keys.end(), list.begin(), list.end());
                std::ranges::sort(keys);
                CHECK(std::ranges::adjacent_find(keys) == keys.end() && std::ranges::none_of(keys, key_reserved));
                std::vector<std::string> notes;
                CHECK(has_easy(parse_settings(settings_text(simple), notes), which) && notes.empty());
            }
            for (const EasyControls which : {EasyControls::PadLeftHand, EasyControls::PadRightHand}) {
                choose_easy(simple, which);
                CHECK(has_easy(simple, which) && has_easy(simple, EasyControls::KeysAndMouse));
                PadMap each = simple.pad;
                std::ranges::sort(each);
                CHECK(each == default_pad_map());  // (nothing is lost: they change places)
            }
        }
        {  // The mute, the night mode and the buttons on the screen put elsewhere: off, and kept.
            const Settings usual = default_settings();
            CHECK(!usual.muted && usual.mute_key.empty() && usual.mute_button.empty() && !usual.night_mode && usual.touch_moved == TouchMoves{} && !usual.phone_rumble && !usual.touch_feel);
            Settings own = usual;
            own.muted = own.night_mode = own.phone_rumble = own.touch_feel = true, own.mute_key = ";", own.mute_button = "paddle1";
            own.touch_moved[size_t(TouchPart::Face)] = {-12, 40}, own.touch_moved[size_t(TouchPart::Pad)] = {0, -7};
            std::vector<std::string> said;
            const Settings read = parse_settings(settings_text(own), said);
            CHECK(said.empty() && read.muted && read.night_mode && read.phone_rumble && read.touch_feel && read.mute_key == ";" && read.mute_button == "paddle1");
            CHECK(read.touch_moved == own.touch_moved);
            for (const char* bad : {"face", "face 1", "face 1 2 3", "nose 1 2", "face 3000 0", "face a b"}) {
                said.clear();
                CHECK(parse_settings("[controls]\ntouch_moved = " + std::string(bad) + "\n", said).touch_moved == TouchMoves{} && said.size() == 1);
            }
        }
        {  // Several settings by one choice; what isn't theirs stays.
            Settings s1 = default_settings();
            s1.brightness = 80, s1.fsr3 = Settings::Fsr3::Quality, s1.fsr3_fg = true;
            for (const Quality q : {Quality::Light, Quality::Balanced, Quality::Best}) {
                choose_quality(s1, q);
                for (const Quality other : {Quality::Light, Quality::Balanced, Quality::Best}) CHECK(has_quality(s1, other) == (other == q));
            }
            CHECK(s1.brightness == 80 && s1.fsr3 == Settings::Fsr3::Off && !has_least_delay(s1));
            choose_least_delay(s1);
            CHECK(has_least_delay(s1) && has_quality(s1, Quality::Best) && s1.frame_rate == default_settings().frame_rate);
        }
        CHECK(b.fsr3 == Settings::Fsr3::Off);
        // FSR 3 is the anti-aliasing, in its mode (either key first), and SMAA's off with it.
        const Settings f = parse_settings("[display]\nfsr3_mode = balanced\nantialiasing = fsr3\n", warnings);
        CHECK(warnings.empty() && f.fsr3 == Settings::Fsr3::Balanced && !f.smaa);
        CHECK(parse_settings(settings_text(f), warnings).fsr3 == Settings::Fsr3::Balanced);
        CHECK(parse_settings("[display]\nantialiasing = fsr3\n", warnings).fsr3 == Settings::Fsr3::Native);
        CHECK(parse_settings("[display]\nfsr3_frame_generation = on\n", warnings).fsr3_fg);
        CHECK(parse_settings("[display]\nfsr3_mode = performance\n", warnings).fsr3 == Settings::Fsr3::Off);
        // The mode survives a save while the anti-aliasing is something else.
        {
            const Settings k = parse_settings("[display]\nfsr3_mode = quality\nantialiasing = smaa\n", warnings);
            CHECK(k.fsr3 == Settings::Fsr3::Off && k.smaa);
            CHECK(settings_text(k).find("fsr3_mode = quality") != std::string::npos);
            Settings on = parse_settings(settings_text(k), warnings);
            CHECK(on.fsr3 == Settings::Fsr3::Off && on.fsr3_mode == Settings::Fsr3::Quality);
        }
        CHECK(warnings.empty());
        // Sections, names and words in any case, as a hand edit may write
        // them; the sound device's name and the keys keep theirs.
        {
            const Settings c = parse_settings("[Display]\nVSync = Off\nFrame_Rate = Unlimited\nAntialiasing = FSR3\nFSR3_Mode = Quality\n"
                                              "Aspect = Auto\nResolution = AUTO\n[SOUND]\nMute_Unfocused = TRUE\nDevice = USB Headset\n"
                                              "[Controls]\nRumble = No\nA = Space, K\n",
                                              warnings);
            CHECK(warnings.empty());
            CHECK(!c.vsync && c.frame_rate == Settings::FrameRate::Unlimited && c.fsr3 == Settings::Fsr3::Quality);
            CHECK(!c.aspect_w && !c.aspect_h && c.resolution == 0 && c.mute_unfocused && !c.rumble);
            CHECK(c.sound_device == "USB Headset" && c.keys[kCtlA] == std::vector<std::string>({"Space", "K"}));
            CHECK(parse_settings("[display]\nvsync = maybe\n", warnings).vsync == default_settings().vsync && warnings.size() == 1);
            warnings.clear();
        }
        CHECK(b.frame_rate == Settings::FrameRate::Unlimited && !b.low_latency && b.performance_overlay && b.anisotropy == 16);
        CHECK(!b.texture_packs && b.dump_textures);
        CHECK(b.aspect_w == 21 && b.aspect_h == 9 && b.resolution == 3 && b.hud == Settings::Hud::Middle);
        CHECK(b.hud_placement == Settings::HudPlacement::Custom && b.hud_inset_x == 5 && b.hud_inset_y == 25);
        CHECK(!b.rumble && b.keys[kCtlA] == std::vector<std::string>({"Z", "Return"}) && b.keys[kCtlBlack].empty());
        CHECK(b.volume == 5 && b.channels == 6 && b.sound_device == "USB interface" && b.language == 4);
        CHECK(settings_text(b) == settings_text(s));
    }
    // Lines that can't be read: each named, each left at its default, the rest still read.
    {
        std::vector<std::string> warnings;
        const Settings d = default_settings();
        const Settings s = parse_settings("[display]\nvsync = maybe\nanisotropy = 99\nnonsense\nsharpness = 50\n"
                                          "[sound]\nvolume = 101\nchannels = 4\n[console]\nlanguage = 9\n[nowhere]\nkey = 1\n",
                                          warnings);
        CHECK(warnings.size() == 7);
        CHECK(s.vsync == d.vsync && s.anisotropy == d.anisotropy && s.volume == d.volume && s.channels == d.channels && s.language == d.language);
        CHECK(s.sharpness == 50);
        for (const std::string& w : warnings) CHECK(w.starts_with("line "));
        // Anisotropy is a power of two, as the menu offers.
        warnings.clear();
        CHECK(parse_settings("[display]\nanisotropy = 3\n", warnings).anisotropy == d.anisotropy && warnings.size() == 1);
        warnings.clear();
        CHECK(parse_settings("[display]\nanisotropy = 8\n", warnings).anisotropy == 8 && warnings.empty());
    }
    // Saved by an editor as UTF-16 (little- or big-endian, with its mark), or
    // with old Mac line ends (CR alone): read as the settings they are.
    {
        std::vector<std::string> warnings;
        const std::string ascii = "[sound]\r\nvolume = 41\r\n[console]\r\nlanguage = 4\r\n";
        std::string le = "\xFF\xFE", be = "\xFE\xFF";
        for (const char c : ascii) le += c, le += '\0', be += '\0', be += c;
        const Settings a = parse_settings(le, warnings), b = parse_settings(be, warnings);
        CHECK(a.volume == 41 && a.language == 4 && b.volume == 41 && b.language == 4 && warnings.empty());
        CHECK(parse_settings("[console]\nlanguage = 7\n", warnings).language == 7 && warnings.empty());  // Dutch
        const Settings c = parse_settings("[sound]\rvolume = 42\r[console]\rlanguage = 5\r", warnings);
        CHECK(c.volume == 42 && c.language == 5 && warnings.empty());
    }
    // The HUD's placement: a value out of range is named and left at its default.
    {
        std::vector<std::string> warnings;
        const Settings s = parse_settings("[display]\nhud_placement = unknown\nhud_inset_x = 26\nhud_inset_y = -1\n", warnings);
        CHECK(warnings.size() == 3);
        CHECK(s.hud_placement == Settings::HudPlacement::Original && s.hud_inset_x == 0 && s.hud_inset_y == 0);
    }
    // The picture's shape and the render resolution.
    {
        Settings s = default_settings();
        {
            // Shapes outside 4:3 to 4:1 are named and left at the default.
            std::vector<std::string> aspect_warnings;
            const Settings narrow = parse_settings("[display]\naspect = 1:1\n", aspect_warnings);
            const Settings wide = parse_settings("[display]\naspect = 5:1\n", aspect_warnings);
            CHECK(aspect_warnings.size() == 2 && narrow.aspect_w == default_settings().aspect_w && wide.aspect_h == default_settings().aspect_h);
            const Settings edge = parse_settings("[display]\naspect = 4:1\n", aspect_warnings);
            const Settings original = parse_settings("[display]\naspect = 4:3\n", aspect_warnings);
            CHECK(aspect_warnings.size() == 2 && edge.aspect_w == 4 && edge.aspect_h == 1 && original.aspect_h == 3);
        }
        CHECK(aspect_ratio(s, 2.0f) == 2.0f);  // auto: the screen's own
        s.aspect_w = 4, s.aspect_h = 3;
        CHECK(aspect_ratio(s, 2.0f) > 1.33f && aspect_ratio(s, 2.0f) < 1.34f);
        uint32_t x = 0, y = 0;
        s.resolution = 2;
        resolution_scale(s, 4.0f / 3.0f, 1440, &x, &y);
        CHECK(x == 2 && y == 2);
        s.resolution = 0;  // auto: the nearest whole multiple of 480 lines to what is shown
        resolution_scale(s, 4.0f / 3.0f, 1440, &x, &y);
        CHECK(y == 3 && x >= 3);
    }
    {   // Each shape the menu offers is the one its name says, and what "21:9 ultrawide" wrote before is that one now.
        std::vector<std::string> notes;
        for (const PictureShape& k : kPictureShapes) CHECK(!k.w || std::string_view(k.name).starts_with(std::to_string(k.w) + ":" + std::to_string(k.h)));
        const Settings ultrawide = parse_settings("[display]\naspect = 64:27\n", notes);
        CHECK(ultrawide.aspect_w == 21 && ultrawide.aspect_h == 9 && notes.empty());
    }
    {
        Settings s;
        uint32_t x = 0, y = 0;
        // A 4K screen's lines at most by itself; 5x and 6x for who asks.
        resolution_scale(s, 16.0f / 9.0f, 2160, &x, &y);
        CHECK(y == 4 && x == 5);
        std::vector<std::string> notes;
        resolution_scale(parse_settings("[display]\nresolution = 6\n", notes), 16.0f / 9.0f, 1080, &x, &y);
        CHECK(notes.empty() && y == 6 && x == 8);
        CHECK(parse_settings("[display]\nresolution = 7\n", notes).resolution == 0 && notes.size() == 1);
        notes.clear();
        CHECK(!parse_settings("[display]\nease_resolution = 3\n", notes).resolution && notes.size() == 1);
        // (As written and read again, and back to the defaults.)
        Settings kept = default_settings();
        CHECK(!kept.battery_sixty && !kept.face_letters);
        kept.battery_sixty = kept.face_letters = true, kept.resolution = 5;
        notes.clear();
        Settings again = parse_settings(settings_text(kept), notes);
        CHECK(notes.empty() && again.battery_sixty && again.face_letters && again.resolution == 5);
        default_display(again);
        CHECK(!again.battery_sixty && !again.resolution && again.face_letters);
        default_controls(again);
        CHECK(!again.face_letters);
        CHECK(menu_language_in(std::filesystem::temp_directory_path() / "qilin-none-there") == 0);
    }
    // The keys the program keeps for itself can't be given to the game.
    CHECK(key_reserved("Escape") && key_reserved("F1") && key_reserved("F3") && key_reserved("F9") && key_reserved("F11") && !key_reserved("Space"));
    {
        // F3 toggles the frame-time overlay (and saves the settings) at each
        // press, so a control bound to it in the file is dropped, not kept.
        std::vector<std::string> warnings;
        const Settings parsed = parse_settings("[controls]\na = F3, Space\n", warnings);
        CHECK(warnings.empty() && parsed.keys[kCtlA] == std::vector<std::string>{"Space"});
    }

    // A data folder outside the code page (on Windows, a Japanese or accented
    // user name in LOCALAPPDATA): the folder is the one named, the settings
    // are saved there and read back, and a log written there reads back.
    {
        namespace fs = std::filesystem;
        const fs::path base = (fs::temp_directory_path() / fs::path(u8"qilin-テスト-éè")).concat("-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        fs::remove_all(base, ec);
        {
            const DataVar keep;
            DataVar::set(base.c_str());
            const fs::path folder = default_data_folder();
            CHECK(qilin::utf8_path(folder).starts_with(qilin::utf8_path(base)));
            CHECK(folder.filename() == "wildhorserescue");
            Settings s = default_settings();
            s.volume = 5;
            s.sharpness = 35;
            s.hud_placement = Settings::HudPlacement::Custom;
            s.hud_inset_x = 7;
            s.hud_inset_y = 9;
            fs::create_directories(folder, ec);
        const auto entry = settings_file(folder);
        const auto first_contents = settings_text(s);
        Settings other = s;
        other.volume = 8;
        const auto second_contents = settings_text(other);
        bool first = false, second = false;
        std::thread first_writer([&] { first = atomic_create(entry, first_contents); });
        std::thread second_writer([&] { second = atomic_create(entry, second_contents); });
        first_writer.join();
        second_writer.join();
        CHECK(first != second);
        CHECK(load_settings(folder).volume == (first ? s.volume : other.volume));
        CHECK(!atomic_create(entry, "[sound]\nvolume = 99\n"));
        CHECK(fs::directory_iterator(folder) != fs::directory_iterator());
        // (One file and the last good start's copy: no temporary left.)
        CHECK(std::ranges::count_if(fs::directory_iterator(folder), fs::directory_iterator(), [](const fs::directory_entry& e) {
                  return e.path().filename() != "wildhorserescue.ini.last";
              }) == 1);
        const auto missing_target = folder / "missing_target";
        const auto linked_folder = folder / "linked";
        fs::create_directories(linked_folder, ec);
        fs::create_symlink(missing_target, settings_file(linked_folder), ec);
        if (!ec) {
            CHECK(load_settings(linked_folder).volume == default_settings().volume);
            CHECK(fs::is_symlink(fs::symlink_status(settings_file(linked_folder))));
            CHECK(!fs::exists(missing_target));
        }
        CHECK(save_settings(folder, s));
            CHECK(fs::is_regular_file(settings_file(folder), ec));
            CHECK(!fs::exists(fs::path(settings_file(folder)).concat(".new"), ec));
            const Settings b = load_settings(folder);
            CHECK(b.volume == 5 && b.sharpness == 35);
            CHECK(b.hud_placement == Settings::HudPlacement::Custom && b.hud_inset_x == 7 && b.hud_inset_y == 9);
            if (std::FILE* f = qilin::open_file(folder / "run.log", "wb")) {
                CHECK(std::fputs("a log line\n", f) >= 0);
                std::fclose(f);
            } else {
                CHECK(!"the log opens");
            }
            std::string line;
            std::getline(std::ifstream(folder / "run.log", std::ios::binary), line);
            CHECK(line == "a log line");
        }
        CHECK(fs::exists(base, ec));
        fs::remove_all(base, ec);
    }

    // Sound and controls: muting without the focus, the rumble's strength and
    // the sticks' dead zone, kept by the file; out of range named and left at the default.
    {
        Settings t = default_settings();
        CHECK(!t.mute_unfocused && t.rumble_strength == 100 && t.stick_deadzone == 0);
        t.mute_unfocused = true, t.rumble_strength = 35, t.stick_deadzone = 12;
        std::vector<std::string> notes;
        const Settings back = parse_settings(settings_text(t), notes);
        CHECK(notes.empty() && back.mute_unfocused && back.rumble_strength == 35 && back.stick_deadzone == 12);
        const Settings bad = parse_settings("[controls]\nrumble_strength = 101\nstick_deadzone = 51\n[sound]\nmute_unfocused = maybe\n", notes);
        CHECK(notes.size() == 3 && !bad.mute_unfocused && bad.rumble_strength == 100 && bad.stick_deadzone == 0);
    }
    // The controls on the screen: by themselves on a phone alone, kept by the file, a value out of range left at its default.
    {
        Settings t = default_settings();
        CHECK(t.touch == Settings::Touch::Auto && t.touch_size == 100 && t.touch_opacity == 60 && !t.touch_left_handed);
        std::vector<std::string> notes;
        for (const Settings::Touch touch : {Settings::Touch::Always, Settings::Touch::Off, Settings::Touch::Auto}) {
            t.touch = touch, t.touch_size = 135, t.touch_opacity = 25, t.touch_left_handed = true;
            const Settings read = parse_settings(settings_text(t), notes);
            CHECK(notes.empty() && read.touch == touch && read.touch_size == 135 && read.touch_opacity == 25 && read.touch_left_handed);
        }
        const Settings odd = parse_settings("[controls]\ntouch_controls = Always\ntouch_size = 40\ntouch_opacity = 0\n", notes);
        CHECK(notes.size() == 2 && odd.touch == Settings::Touch::Always && odd.touch_size == 100 && odd.touch_opacity == 60);
        default_controls(t);
        CHECK(t.touch == Settings::Touch::Auto && t.touch_size == 100 && !t.touch_left_handed);
    }
    // The controller's buttons: each its own by default and in a file without
    // [controller]; one moved exchanges places with the control that had it;
    // kept by the file, and a line naming no control named and left as it was.
    {
        const Settings d = default_settings();
        CHECK(d.pad == default_pad_map() && d.pad[kCtlRightStickLeft] == kCtlRightStickLeft);
        std::vector<std::string> notes;
        CHECK(parse_settings("[controls]\na = Space\n", notes).pad == default_pad_map() && notes.empty());
        CHECK(has(settings_text(d), "[controller]") && has(settings_text(d), "\nleft_trigger = left_trigger\n"));
        Settings t = d;
        bind_pad(t, kCtlA, kCtlB);
        CHECK(t.pad[kCtlA] == kCtlB && t.pad[kCtlB] == kCtlA);
        bind_pad(t, kCtlStart, kCtlRightTrigger);
        CHECK(t.pad[kCtlStart] == kCtlRightTrigger && t.pad[kCtlRightTrigger] == kCtlStart);
        bind_pad(t, kCtlX, kCtlX);
        CHECK(t.pad[kCtlX] == kCtlX);
        const Settings back = parse_settings(settings_text(t), notes);
        CHECK(notes.empty() && back.pad == t.pad);
        const Settings bad = parse_settings("[Controller]\nA = B\nb = nothing\nnothing = a\n", notes);
        // "a = b" alone: B's control takes A's button, as the menu would, so
        // no button is left unbound and none presses two controls.
        CHECK(notes.size() == 2 && bad.pad[kCtlA] == kCtlB && bad.pad[kCtlB] == kCtlA);
    }
    {
        // The other INI convention's comments: a whole line, after a value
        // and after a section's name; not in the keys' lists, where ';' is a
        // key, nor inside a quoted device name.
        std::vector<std::string> notes;
        const Settings t = parse_settings("; a comment\n[display] ; the picture\nvsync = off ; no tearing\nsharpness = 40;x\n"
                                          "[controls]\na = \";\", Space\n[sound]\ndevice = \"Desk ; Speakers\" ; ours\n",
                                          notes);
        CHECK(!t.vsync && t.keys[kCtlA].size() == 2 && t.keys[kCtlA][0] == ";" && t.sound_device == "Desk ; Speakers");
        CHECK(notes.size() == 1);  // "40;x" (no space before the ';'): not a number
        Settings named;
        named.sound_device = "Desk ; Speakers";
        CHECK(parse_settings(settings_text(named), notes).sound_device == "Desk ; Speakers");  // written quoted, read back whole
    }
    {
        // Each page of the menu back to its defaults, and only its own.
        Settings t = default_settings();
        t.vsync = false, t.draw_distance = 4, t.anisotropy = 16, t.fullscreen = true, t.volume = 10, t.rumble = false, t.language = 3;
        t.gamma = 150, t.frame_limit = 90, t.balance = 0, t.colour_aid = Settings::ColourAid::Protanopia;
        t.keys[kCtlA] = {"Q"};
        bind_pad(t, kCtlA, kCtlB);
        Settings d = t;
        default_display(d);
        CHECK(d.vsync && d.draw_distance == 1 && d.anisotropy == 1 && d.fullscreen && d.volume == 10 && !d.rumble);
        CHECK(d.gamma == 100 && !d.frame_limit && d.colour_aid == Settings::ColourAid::Off && d.balance == 0);
        d = t;
        default_controls(d);
        CHECK(d.rumble && d.keys[kCtlA] == default_settings().keys[kCtlA] && d.pad == default_pad_map() && !d.vsync && d.volume == 10);
        d = t;
        default_game(d);
        CHECK(d.balance == 50 && d.gamma == 150 && d.volume == 100 && d.language == 1 && !d.vsync && !d.rumble);
        // The Original comparison draws as far as the console, and gives the distance back after.
        set_original_display(t, true);
        CHECK(t.draw_distance == 1 && t.gamma == 100 && t.colour_aid == Settings::ColourAid::Protanopia);
        set_original_display(t, false);
        CHECK(t.draw_distance == 4 && t.gamma == 150);
    }
    {
        // The menu's text: never wider than about 70 characters fit, never
        // smaller than the system's own on a scaled display.
        using qilin::ui::menu_scale;
        CHECK(menu_scale(1280, 720, 1) == 1.25f);
        CHECK(menu_scale(640, 1400, 1) <= 640.0f / 490.0f);  // tall and narrow: by its width
        CHECK(menu_scale(1280, 720, 2) == 2.0f);             // a 200% display
        CHECK(menu_scale(100, 100, 1) == 0.75f);
        // The player's own size, within the same bounds.
        CHECK(menu_scale(1280, 720, 1, 100) == 1.25f && menu_scale(1280, 720, 1, 200) == 2.5f && menu_scale(1280, 720, 1, 75) == 0.9375f);
        CHECK(menu_scale(640, 480, 1, 200) <= 640.0f / 490.0f && menu_scale(640, 480, 1, 75) == 0.75f);
    }
    {
        // Refresh rates that show 60 frames a second evenly.
        for (const double hz : {60.0, 59.94, 120.0, 119.88, 240.0, 359.99}) CHECK(even_refresh(hz));
        for (const double hz : {0.0, 50.0, 75.0, 100.0, 144.0, 165.0}) CHECK(!even_refresh(hz));
    }
    {
        // The window's place: read back as written, refused when it can't be one,
        // and moved onto a screen when its own has gone or changed.
        const WindowPlace p{{100, 80, 800, 600}, true};
        CHECK(parse_place(place_text(p)) == p);
        CHECK(!parse_place("1 2 3 4 normal") && !parse_place("x") && !parse_place("0 0 800 600 sideways"));
        const PlaceRect screens[] = {{0, 0, 1920, 1040}, {1920, 0, 1280, 984}};
        CHECK(fit_place({100, 80, 800, 600}, screens) == (PlaceRect{100, 80, 800, 600}));     // whole on the first
        CHECK(fit_place({1800, 80, 800, 600}, screens) == (PlaceRect{1800, 80, 800, 600}));   // across the two
        const PlaceRect gone = fit_place({5000, 80, 800, 600}, screens);                      // its screen unplugged
        CHECK(gone.x >= 0 && gone.x + gone.w <= 1920 && gone.y >= 0 && gone.w == 800);
        const PlaceRect big = fit_place({1920, 0, 2560, 1440}, screens);                      // larger than its screen now
        CHECK(big.x >= 1920 && big.x + big.w <= 3200 && big.h <= 984);
        const PlaceRect up = fit_place({100, -500, 800, 600}, screens);                       // its title bar out of reach
        CHECK(up.y >= 0);
    }
    {
        // The file as it is on the disk: made at the first start alone, not
        // written again when nothing changed, a hand edit made meanwhile kept.
        namespace fs = std::filesystem;
        const fs::path base = fs::temp_directory_path() / ("qilin-wildhorse-settings-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        CHECK(load_settings(base).first_start);
        Settings s = load_settings(base);
        CHECK(!s.first_start);
        s.volume = 33;
        CHECK(save_settings(base, s));
        const auto before = fs::last_write_time(settings_file(base), ec);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK(save_settings(base, s) && fs::last_write_time(settings_file(base), ec) == before);
        CHECK(qilin::platform::atomic_write(settings_file(base), "[sound]\nvolume = 7\n"));
        s.volume = 44;
        CHECK(save_settings(base, s));
        fs::path edited = settings_file(base);
        edited += ".edited";
        std::string kept;
        CHECK(qilin::platform::read_file(edited, kept) && kept == "[sound]\nvolume = 7\n");
        CHECK(load_settings(base).volume == 44);  // (the good start: kept as wildhorserescue.ini.last)
        // Left as zeros or empty by a power cut: the last good start's
        // settings, the damaged file kept aside.
        for (const std::string& ruined : {std::string(4096, '\0'), std::string()}) {
            CHECK(qilin::platform::atomic_write(settings_file(base), ruined));
            CHECK(load_settings(base).volume == 44);
            fs::path damaged = settings_file(base);
            damaged += ".damaged";
            CHECK(fs::is_regular_file(damaged, ec));
            // The second is kept beside the first.
            std::string first;
            CHECK(qilin::platform::read_file(damaged, first) && first == std::string(4096, '\0'));
            CHECK(fs::exists(fs::path(damaged) += ".1") == ruined.empty() && !fs::exists(fs::path(damaged) += ".2"));
        }
        fs::remove_all(base, ec);
        // The settings that differ, for the log: not the name of the player's own device.
        Settings few = default_settings();
        CHECK(changed_settings(few).empty() && !few.auto_pause && few.graphics_card.empty());
        few.volume = 40, few.sound_device = "Somebody's headset", few.graphics_card = "GPU; the \"second\"", few.auto_pause = true;
        const std::vector<std::string> lines = changed_settings(few);
        CHECK(lines.size() == 3 && std::ranges::none_of(lines, [](const std::string& l) { return has(l, "headset"); }));
        std::vector<std::string> warnings;
        const Settings back = parse_settings(settings_text(few), warnings);
        CHECK(warnings.empty() && back.graphics_card == few.graphics_card && back.auto_pause && back.pause_asleep);
    }
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all settings tests passed\n");
    return 0;
}
