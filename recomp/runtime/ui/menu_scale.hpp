// How large the settings menu's text is, from the window: header-only, so
// it's checked without one (settings_tests).
#pragma once

#include <algorithm>

namespace qilin::ui {

// The scale of ImGui's 13-unit font for a window `width` by `height` (in the
// window's units), on a display that shows things `display` times their
// plain size (1 where the system scales the window itself).
//
// By the window's height, 1.25 at 720 lines, or its width where that's the
// shorter (a tall or narrow window's lines ran off its side); never smaller
// than the system's own text on that display (a small window on a 4K laptop
// screen); and never so large that fewer than about 70 characters fit
// across, which the pages need. `percent`: the player's own size of that
// (the settings' menu_size), within the same bounds.
inline float menu_scale(float width, float height, float display, unsigned percent = 100) {
    const float by_window = std::clamp(std::min(height / 720.0f, width / 960.0f), 0.8f, 3.0f) * 1.25f;
    const float wanted = std::max(by_window, std::clamp(display, 1.0f, 4.0f));
    return std::clamp(wanted * float(percent) / 100.0f, 0.75f, std::max(width / 490.0f, 0.75f));
}

}  // namespace qilin::ui
