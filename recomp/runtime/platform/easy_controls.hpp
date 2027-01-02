// The keys and buttons for a hand alone, or a hand on the mouse, chosen at
// once: most who play this game are children, and giving twenty controls their
// keys one by one is more than they, or the one beside them, will do.
#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "settings.hpp"

namespace qilin::platform {

enum class EasyControls : uint8_t { KeysLeftHand, KeysRightHand, KeysAndMouse, PadLeftHand, PadRightHand };

namespace easy {

using Keys = std::vector<std::pair<Control, std::vector<std::string>>>;

// Riding, the buttons the game's help names, Start and the D-pad, all around the fingers. A control not here keeps no key.
inline Keys keys(EasyControls which) {
    switch (which) {
        case EasyControls::KeysLeftHand:
            return {{kCtlLeftStickUp, {"W"}}, {kCtlLeftStickDown, {"S"}}, {kCtlLeftStickLeft, {"A"}}, {kCtlLeftStickRight, {"D"}},
                    {kCtlA, {"Space"}}, {kCtlB, {"E"}}, {kCtlX, {"Q"}}, {kCtlY, {"R"}}, {kCtlStart, {"Tab"}}, {kCtlBack, {"Z"}},
                    {kCtlLeftTrigger, {"Left Shift"}}, {kCtlRightTrigger, {"F"}}, {kCtlWhite, {"X"}}, {kCtlBlack, {"C"}},
                    {kCtlUp, {"1"}}, {kCtlDown, {"2"}}, {kCtlLeft, {"3"}}, {kCtlRight, {"4"}}};
        case EasyControls::KeysRightHand:
            return {{kCtlLeftStickUp, {"Up"}}, {kCtlLeftStickDown, {"Down"}}, {kCtlLeftStickLeft, {"Left"}}, {kCtlLeftStickRight, {"Right"}},
                    {kCtlA, {"Right Ctrl", "Keypad 0"}}, {kCtlB, {"Right Shift", "Keypad ."}}, {kCtlX, {"Keypad 1"}}, {kCtlY, {"Keypad 2"}},
                    {kCtlStart, {"Return", "Keypad Enter"}}, {kCtlBack, {"Backspace"}},
                    {kCtlLeftTrigger, {"Keypad 4"}}, {kCtlRightTrigger, {"Keypad 5"}}, {kCtlWhite, {"Keypad 3"}}, {kCtlBlack, {"Keypad 6"}},
                    {kCtlUp, {"Home"}}, {kCtlDown, {"End"}}, {kCtlLeft, {"Delete"}}, {kCtlRight, {"PageDown"}}};
        case EasyControls::KeysAndMouse:
            return {{kCtlLeftStickUp, {"W", "Up"}}, {kCtlLeftStickDown, {"S", "Down"}}, {kCtlLeftStickLeft, {"A", "Left"}}, {kCtlLeftStickRight, {"D", "Right"}},
                    {kCtlA, {"Mouse left", "Space"}}, {kCtlB, {"Mouse right", "E"}}, {kCtlX, {"Q", "Mouse back"}}, {kCtlY, {"Mouse middle", "R"}},
                    {kCtlStart, {"Return", "Tab"}}, {kCtlBack, {"Backspace"}},
                    {kCtlLeftTrigger, {"Left Shift"}}, {kCtlRightTrigger, {"F", "Mouse forward"}}, {kCtlWhite, {"X"}}, {kCtlBlack, {"C"}},
                    {kCtlUp, {"1"}}, {kCtlDown, {"2"}}, {kCtlLeft, {"3"}}, {kCtlRight, {"4"}}};
        default: return {};
    }
}

// A controller in one hand: its own side's stick, D-pad or buttons, trigger and shoulder do the whole game. Pairs that
// change places (bind_pad), so nothing is lost: the other side has what this one gave up.
inline std::vector<std::pair<Control, Control>> pad(EasyControls which) {
    if (which == EasyControls::PadLeftHand)
        return {{kCtlA, kCtlLeftTrigger}, {kCtlB, kCtlWhite}, {kCtlY, kCtlLeftThumb}, {kCtlX, kCtlBack}};
    if (which == EasyControls::PadRightHand)
        return {{kCtlLeftStickUp, kCtlRightStickUp}, {kCtlLeftStickDown, kCtlRightStickDown}, {kCtlLeftStickLeft, kCtlRightStickLeft},
                {kCtlLeftStickRight, kCtlRightStickRight}};
    return {};
}

}  // namespace easy

inline void choose_easy(Settings& s, EasyControls which) {
    if (const easy::Keys keys = easy::keys(which); !keys.empty()) {
        for (auto& list : s.keys) list.clear();
        for (const auto& [control, names] : keys) s.keys[control] = names;
        return;
    }
    s.pad = default_pad_map();
    for (const auto& [control, from] : easy::pad(which)) bind_pad(s, control, from);
}

inline bool has_easy(const Settings& s, EasyControls which) {
    Settings t;
    choose_easy(t, which);
    return easy::keys(which).empty() ? s.pad == t.pad : std::ranges::equal(s.keys, t.keys);
}

}  // namespace qilin::platform
