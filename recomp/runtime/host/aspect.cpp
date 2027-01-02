// The game's picture shape. The game draws for a 4:3 screen into its 640×480
// frame; a wider picture is the same frame shown wider, with the 3D
// camera's view widened to match (Hor+: the same vertical view, more at the
// sides).
//
// The engine keeps one camera (docs/graphics.md, "The engine's
// projection"): its fields of view at 0x28F88C (across) and 0x28F890 (up),
// from which 0xF2E60 builds the perspective matrix and multiplies it by the
// viewport's matrix (0x28F830) into 0x28F5B0. Everything 3D reads that
// matrix from there: 0xF34A0 gives it to Direct3D as the projection, the
// visibility test (0xF2FA0) and the projection of points to the screen
// (0xF30F0) read its scales. So after each build (an after-return hook,
// game.hpp's conventions) its x is squeezed by k = (4/3)/A about the
// viewport's centre: with the viewport mapping x to sx·x + tx, the x column
// becomes k·x + (1 − k)·tx·w. The vertical view is untouched, culling
// widens with it, and 4:3 leaves the matrix exactly as the game built it.
//
// The 2D projection (0x28F5F0) is left alone: the HUD and menus are laid out
// in 640×480 and placed for the wider picture by the HUD setting (d3d.cpp,
// flat draws). The console's own widescreen setting stays off: the game is
// given the 4:3 it was built for.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

#include "host.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kProjection = 0x28F5B0;  // float[4][4], row-major (row vectors: clip = v · M)
constexpr uint32_t kViewport = 0x28F830;    // the viewport's matrix, by which the perspective was multiplied
constexpr uint32_t kNear = 0x28F884, kFar = 0x28F888;  // projection and visibility tests
constexpr float k43 = 4.0f / 3.0f;

float g_aspect = k43;                // the shape being drawn for
bool g_have = false;                 // a projection has been built since start
uint32_t g_draw_distance = 1;
float g_view = 1.0f;                 // the settings' field of view: how much more the cameras see, across and up
float g_near = 0, g_game_far = 0, g_built_far = 0, g_written_far = 0;
std::array<uint32_t, 16> g_built{};  // the builder's own matrix, as it left it

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }

// Apply the requested far plane to the visibility test and to the saved
// projection. The projection builder uses Q = far / (far - near), with
// Z coefficients Q and -near * Q + bias, then multiplies by the viewport.
void apply_far_plane(const rt::Mem& m) {
    const float far = g_game_far * float(g_draw_distance);
    if (!(g_near > 0.0f && g_built_far > g_near && far > g_near && std::isfinite(far))) return;
    if (far != g_built_far) {
        const double old_q = double(g_built_far) / (double(g_built_far) - g_near);
        const double new_q = double(far) / (double(far) - g_near);
        const float delta = float((new_q - old_q) * ldf(m, kViewport + 40));
        rt::st32(m, kProjection + 40, std::bit_cast<uint32_t>(std::bit_cast<float>(g_built[10]) + delta), 0);
        rt::st32(m, kProjection + 56, std::bit_cast<uint32_t>(std::bit_cast<float>(g_built[14]) - g_near * delta), 0);
    }
    rt::st32(m, kFar, std::bit_cast<uint32_t>(far), 0);
    g_written_far = far;
}

// The builder's matrix, adjusted for the current settings, into guest memory.
void write_widened(const rt::Mem& m) {
    for (uint32_t i = 0; i < 16; ++i) rt::st32(m, kProjection + 4 * i, g_built[i], 0);
    apply_far_plane(m);
    if (std::fabs(g_aspect - k43) <= 1e-4f && g_view == 1.0f) return;
    const float ky = 1.0f / g_view, k = k43 / g_aspect * ky;
    const float tx = ldf(m, kViewport + 4 * 12);  // row 3, column 0: the viewport's x offset
    const float ty = ldf(m, kViewport + 4 * 13);
    for (uint32_t r = 0; r < 4; ++r) {
        const float x = std::bit_cast<float>(g_built[4 * r]), w = std::bit_cast<float>(g_built[4 * r + 3]);
        rt::st32(m, kProjection + 16 * r, std::bit_cast<uint32_t>(k * x + (1.0f - k) * tx * w), 0);
        if (g_view == 1.0f) continue;
        const float y = std::bit_cast<float>(g_built[4 * r + 1]);
        rt::st32(m, kProjection + 16 * r + 4, std::bit_cast<uint32_t>(ky * y + (1.0f - ky) * ty * w), 0);
    }
}

}  // namespace

float game_aspect_ratio(float requested) {
    if (!(requested > 0)) return 16.0f / 9.0f;
    return std::clamp(requested, k43, kMaxGameAspect);
}

void set_game_aspect(const rt::Mem& m, float aspect, bool running) {
    aspect = game_aspect_ratio(aspect);
    set_console_widescreen(false);
    if (aspect == g_aspect) return;
    g_aspect = aspect;
    // Between frames: the projection the game built last, at the new shape.
    // The engine hands it to Direct3D again with its next camera (0xF34A0).
    if (running && g_have) write_widened(m);
}

void set_game_draw_distance(const rt::Mem& m, uint32_t multiplier, bool running) {
    const uint32_t distance = std::clamp(multiplier, 1u, 16u);
    if (distance == g_draw_distance) return;
    g_draw_distance = distance;
    if (running && g_have) write_widened(m);
}

void set_field_of_view(const rt::Mem& m, uint32_t percent, bool running) {
    const float view = float(std::clamp(percent, 80u, 140u)) / 100.0f;
    if (view == g_view) return;
    g_view = view;
    if (running && g_have) write_widened(m);
}

void projection_built(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    for (uint32_t i = 0; i < 16; ++i) g_built[i] = rt::ld32(m, kProjection + 4 * i, 0);
    g_near = ldf(m, kNear);
    g_built_far = ldf(m, kFar);
    if (g_built_far != g_written_far || g_written_far == 0.0f) g_game_far = g_built_far;
    g_have = true;
    write_widened(m);
}

}  // namespace qilin::host
