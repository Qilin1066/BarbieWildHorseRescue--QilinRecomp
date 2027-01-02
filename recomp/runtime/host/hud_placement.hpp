// Corner HUD placement in guest framebuffer pixels; independent of the GPU.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>

namespace qilin::host::hud {

using Rect = std::array<float, 4>;  // left, right, top, bottom
struct Offset { float x = 0, y = 0; };
struct Vertex { float x, y, u, v; };

// Clip a sprite quad to its texture's visible alpha rectangle. Transparent
// tile padding must not become an anchor for the assembled HUD group.
inline Rect alpha_extent(const std::array<Vertex, 4>& quad, const Rect& alpha) {
    std::array<Vertex, 12> polygon{}, next{};
    std::copy(quad.begin(), quad.end(), polygon.begin());
    std::size_t count = 4;
    for (unsigned edge = 0; edge < 4 && count; ++edge) {
        const bool u = edge < 2, lower = (edge % 2) == 0;
        const float bound = alpha[edge];
        const auto distance = [&](const Vertex& p) { return ((u ? p.u : p.v) - bound) * (lower ? 1.0f : -1.0f); };
        std::size_t used = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const Vertex a = polygon[i], b = polygon[(i + 1) % count];
            const float da = distance(a), db = distance(b);
            if (used + 2 > next.size()) return {};  // malformed/non-convex input
            if (da >= 0) next[used++] = a;
            if ((da < 0) != (db < 0)) {
                const float t = da / (da - db);
                next[used++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                                a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t};
            }
        }
        polygon = next;
        count = used;
    }
    if (!count) return {};
    Rect bounds = {INFINITY, -INFINITY, INFINITY, -INFINITY};
    for (std::size_t i = 0; i < count; ++i) {
        bounds[0] = std::min(bounds[0], polygon[i].x), bounds[1] = std::max(bounds[1], polygon[i].x);
        bounds[2] = std::min(bounds[2], polygon[i].y), bounds[3] = std::max(bounds[3], polygon[i].y);
    }
    return bounds;
}

inline bool gui_projection(float cotangent, float aspect, bool depth_test, bool alpha_blend) {
    // Scrooby's native 90-degree 4:3 overlay, including in native 16:9 mode.
    return !depth_test && alpha_blend && std::fabs(cotangent - 1) < 1e-3f && std::fabs(aspect - 4.0f / 3.0f) < 1e-3f;
}

// A piece the layout can anchor on: finite, and not a backdrop across most
// of the frame.
inline bool usable(const Rect& r, float width, float height) {
    return std::ranges::all_of(r, [](float v) { return std::isfinite(v); }) &&
           r[1] > r[0] && r[3] > r[2] && r[1] - r[0] < 0.8f * width && r[3] - r[2] < 0.8f * height;
}

// Nearby pieces form one rigid group: `group` grown by every piece of the
// layout within 2% of the frame of it, until none is.
inline Rect grown(Rect group, std::span<const Rect> layout, float width, float height) {
    const float gap_x = 0.02f * width, gap_y = 0.02f * height;
    for (bool grew = true; grew;) {
        grew = false;
        for (const Rect& r : layout) {
            if (!usable(r, width, height) || r[0] > group[1] + gap_x || r[1] < group[0] - gap_x ||
                r[2] > group[3] + gap_y || r[3] < group[2] - gap_y) continue;
            const Rect joined = {std::min(group[0], r[0]), std::max(group[1], r[1]),
                                 std::min(group[2], r[2]), std::max(group[3], r[3])};
            if (joined != group) group = joined, grew = true;
        }
    }
    return group;
}

// Nearby pieces form one rigid group. Native inset viewports are included in
// the layout so the minimap, its frame, icons and clipping share an anchor.
inline Offset corner_inset(Rect group, std::span<const Rect> layout, float width, float height,
                           float squeeze, unsigned inset_x, unsigned inset_y) {
    if (!(width > 0 && height > 0 && squeeze > 0) || !usable(group, width, height)) return {};
    group = grown(group, layout, width, height);
    const float centre_x = (group[0] + group[1]) * 0.5f, centre_y = (group[2] + group[3]) * 0.5f;
    const bool left = centre_x < width / 3, right = centre_x > width * 2 / 3;
    const bool top = centre_y < height / 3, bottom = centre_y > height * 2 / 3;
    if ((!left && !right) || (!top && !bottom)) return {};  // central messages stay centred
    const float margin_x = std::max(2.0f, width * float(std::min(inset_x, 25u)) / 100);
    const float margin_y = std::max(2.0f, height * float(std::min(inset_y, 25u)) / 100);
    const auto screen_x = [&](float x) { return width * 0.5f + (x - width * 0.5f) * squeeze; };
    return {left ? margin_x - screen_x(group[0]) : width - margin_x - screen_x(group[1]),
            top ? margin_y - group[2] : height - margin_y - group[3]};
}

// The HUD setting's "custom" placement for a game whose 2D is squeezed back
// to its shape about the screen's edges (the HUD at the edges, d3d.cpp): a
// piece in the left or right third of the frame moves with its corner (every
// piece on the same side within 10% of the frame's height of it, as a timer
// and the score under it, or a column of button prompts), squeezed by
// `squeeze` about its own side of the screen (`about`: 0 or `width`) and
// moved so that the corner sits `inset_x` and `inset_y` percent of the frame
// (0-25) from its edges (0: against them). `offset` is in the frame's pixels
// after the squeeze. Nothing for a piece in the middle third across, or a
// corner whose middle is in the middle third down: messages, and pieces
// halfway down a side, keep their place.
struct Placement {
    float about = 0;
    Offset offset;
};
inline bool corner_placement(Rect group, std::span<const Rect> layout, float width, float height, float squeeze,
                             unsigned inset_x, unsigned inset_y, Placement* out) {
    if (!(width > 0 && height > 0 && squeeze > 0) || !usable(group, width, height)) return false;
    const float centre_x = (group[0] + group[1]) * 0.5f;
    const bool left = centre_x < width / 3, right = centre_x > width * 2 / 3;
    if (!left && !right) return false;
    const auto same_side = [&](const Rect& r) {
        const float x = (r[0] + r[1]) * 0.5f;
        return left ? x < width / 3 : x > width * 2 / 3;
    };
    const float gap_y = 0.1f * height;
    for (bool grew = true; grew;) {
        grew = false;
        for (const Rect& r : layout) {
            if (!usable(r, width, height) || !same_side(r) || r[2] > group[3] + gap_y || r[3] < group[2] - gap_y) continue;
            const Rect joined = {std::min(group[0], r[0]), std::max(group[1], r[1]), std::min(group[2], r[2]), std::max(group[3], r[3])};
            if (joined != group) group = joined, grew = true;
        }
    }
    const float centre_y = (group[2] + group[3]) * 0.5f;
    const bool top = centre_y < height / 3, bottom = centre_y > height * 2 / 3;
    if (!top && !bottom) return false;
    const float margin_x = std::max(2.0f, width * float(std::min(inset_x, 25u)) / 100);
    const float margin_y = std::max(2.0f, height * float(std::min(inset_y, 25u)) / 100);
    out->about = left ? 0.0f : width;
    const float side = out->about + ((left ? group[0] : group[1]) - out->about) * squeeze;  // on screen
    out->offset = {left ? margin_x - side : width - margin_x - side, top ? margin_y - group[2] : height - margin_y - group[3]};
    return true;
}

// Whether two flat pieces that touch belong to one panel. Tiles of a frame share an edge's whole length, and what lies
// in a box overlaps it; two boxes that only brush against each other are two parts of the HUD (the hearts' counter and
// the stamina bar beside it): joined, both went to the middle of a wide picture, out of line with the counters below.
// Half of the smaller one, as a picture's edge is often empty: the corner of a question's frame (177-209, 252-268) lies
// with a third of it in the empty foot of the presents' counter (37-229, 194-258), which jumped to the middle with the
// question while it was up.
inline bool one_panel(const Rect& a, const Rect& b) {
    if (!(a[0] <= b[1] + 1 && b[0] <= a[1] + 1 && a[2] <= b[3] + 1 && b[2] <= a[3] + 1)) return false;
    const float wa = a[1] - a[0], wb = b[1] - b[0], ha = a[3] - a[2], hb = b[3] - b[2];
    const auto same = [](float x0, float x1, float y0, float y1) { return std::fabs(x0 - y0) <= 2 && std::fabs(x1 - y1) <= 2; };
    if (same(a[0], a[1], b[0], b[1]) || same(a[2], a[3], b[2], b[3])) return true;
    const float over = std::max(0.0f, std::min(a[1], b[1]) - std::max(a[0], b[0])) * std::max(0.0f, std::min(a[3], b[3]) - std::max(a[2], b[2]));
    return over >= 0.5f * std::min(wa * ha, wb * hb);
}

// A row of pieces nearly as wide as the frame that hangs from one side of it and ends before the other: the title's
// name on its rope, from the tree at the left (-34 to 542 of 640). -1: from the left, 1: from the right, 0: neither
// (a backdrop goes past both sides).
inline int hangs_from(float x0, float x1, float width) {
    const bool left = x0 <= 0.01f * width, right = x1 >= 0.99f * width;
    return left && x1 < 0.95f * width ? -1 : right && x0 > 0.05f * width ? 1 : 0;
}

// A view of its own at one side of a page, not a player's half of the game: the girl whose turn it is to be chosen in the
// mini games, standing between two arrows under her name (0-360 across, 189-480 down). -1: at the left, 1: at the right,
// 0: another view. What is drawn there goes to the page's edge with the name, as a piece of it; the arrows too.
inline int portrait_side(const Rect& view, float width, float height) {
    if (!(view[1] > view[0] && view[3] > view[2]) || view[3] - view[2] >= 0.9f * height || view[1] - view[0] >= 0.75f * width) return 0;
    const bool left = view[0] <= 0.02f * width, right = view[1] >= 0.98f * width;
    return left == right ? 0 : left ? -1 : 1;
}

// How far such a view moves as the flat pieces beside it are squeezed by `squeeze` about `about`.
inline float portrait_shift(const Rect& view, float squeeze, float about) {
    const float centre = (view[0] + view[1]) * 0.5f;
    return about + (centre - about) * squeeze - centre;
}

// Whether the picture is one without its HUD, asked once a frame: the player rides, or a loading page has just ended and
// the horse isn't under way yet (the game holds the rider still for a moment, and the counters showed until then). Two
// seconds of that at most: who arrives on foot has the HUD.
struct RidingHud {
    double until = 0;  // seconds of the run's clock
    bool operator()(double now, bool loading, bool riding) {
        if (loading) until = now + 2;
        else if (riding) until = 0;
        return riding || (!loading && now < until);
    }
};

// A piece of the HUD as the player rides, not a colour or a picture across the frame (or across a player's half of it).
inline bool riding_piece(float x0, float x1, float y0, float y1, float width, float height) {
    if (!std::isfinite(x0) || !std::isfinite(x1) || !std::isfinite(y0) || !std::isfinite(y1)) return false;
    const bool across = x1 - x0 >= 0.9f * width, down = y1 - y0 >= 0.45f * height, half = x1 - x0 >= 0.45f * width && y1 - y0 >= 0.9f * height;
    return !(across && down) && !half;
}

}  // namespace qilin::host::hud
