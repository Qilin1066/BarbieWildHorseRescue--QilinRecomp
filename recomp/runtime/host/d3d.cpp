// Direct3D 8 (the XDK's D3D8 library), replaced natively over the Vulkan
// renderer (recomp/runtime/gfx). From GBTGhoulies--QilinRecomp v0.41.3,
// whose docs/graphics.md describes the design; this project's
// docs/graphics.md records the port to this game's XDK build. Every address
// the code uses is this build's (v0.13.0: the last two pieces that needed
// the sister build's, its frame clock and SetPixelShaderConstant, which this
// build doesn't have, are gone). Comments below that cite addresses of "the
// original" are the sister build's unless they say otherwise.
//
// What stays in guest memory, in the original layout:
// - D3D's state tables and dirty flags (D3D__RenderState at 0x181B70 and the
//   tables around it): the game's inline SetRenderState / SetTextureStageState
//   write them directly, so the renderer reads them from there when it draws.
// - Resources (surfaces, textures, buffers): the game passes their headers
//   around and may read them. Each header the runtime makes is in contiguous
//   guest memory; its pixels live in the renderer.
// The device object itself is the runtime's: the game never reads it. The
// lifted D3D resource code (recomp/src/main.cpp, kLiftedD3d) reads a few of
// its fields, which mirror_device keeps current in the original layout.
//
// Anything not modelled yet (a Swap flag, a partial colour clear, a call
// that isn't registered) stops the runtime with its name.
#include <bit>
#include <cmath>
#include <algorithm>
#include <array>
#include <atomic>
#include <string_view>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <unordered_map>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <set>
#include <utility>
#include <vector>

#include "start_steps.hpp"
#include "capture.hpp"
#include "device_lost.hpp"
#include "gfx.hpp"
#include "held_save.hpp"
#include "nv2a_shaders.hpp"
#include "spirv.hpp"
#include "texture.hpp"
#include "vsh.hpp"
#include "clock.hpp"
#include "host.hpp"
#include "build_line.hpp"
#include "hud_placement.hpp"
#include "save_box.hpp"
#include "polygon_offset.hpp"
#include "scene_motion.hpp"
#include "stop_notice.hpp"
#include "qilin/host/thread_priority.hpp"
#include "sched.hpp"
#include "start_up.hpp"
#include "picture_rate.hpp"
#include "window.hpp"
#include "input.hpp"
#include "file_worker.hpp"
#include "held_back.hpp"
#include "log.hpp"
#include "../platform/power_saving.hpp"
#include "menu.hpp"
#include "path.hpp"
#include "profiler.hpp"
#include "settings.hpp"
#include "surface_memory.hpp"
#include "strf.hpp"
#include "texture_packs.hpp"
#if defined(QILIN_IOS)
#include "ios.hpp"
#endif

namespace qilin::host {
namespace {

// ---------------------------------------------------------------- guest layout
// D3D's globals, found in this build's XDK symbols by register_d3d
// (find_d3d_globals). Those the symbol database doesn't name are where XDK
// 5558's D3D8 lays its data out beside the ones it does: the dirty flags
// just before the texture-stage table, the static device object just after
// the device pointer (checked: the pinned build has them so).
uint32_t g_device_pointer = 0;  // D3D_g_pDevice (D3D__pDevice)
uint32_t g_device_storage = 0;  // the static device object it points to: D3D_g_pDevice + 8
uint32_t g_dirty_flags = 0;     // D3D__DirtyFlags: D3D_g_DeferredTextureState - 8
uint32_t g_render_state = 0;    // D3D_g_RenderState (D3D__RenderState: the pixel shader's registers first)
uint32_t g_texture_state = 0;   // D3D_g_DeferredTextureState (D3D__TextureState): 32 dwords per stage
uint32_t g_stream_table = 0;    // D3D_g_Stream: {stride, offset, vertex buffer} per stream
constexpr uint32_t kPushBufferSize = 0x17A4D4, kKickOffSize = 0x17A4D0;  // Direct3D_SetPushBufferSize's globals

// D3DResource.Common
constexpr uint32_t kRefMask = 0xFFFF, kTypeMask = 0x70000, kTypeSurface = 0x50000, kTypePushBuffer = 0x20000;
constexpr uint32_t kIntRef1 = 0x80000, kIntRefMask = 0x780000, kD3DCreated = 0x01000000;

// D3DFORMAT values (D3DPixelContainer.Format bits 8-15)
constexpr uint32_t kMultisampleNone = 0x11;  // D3DMULTISAMPLE_NONE on the Xbox (1x1 samples)
// Device fields the lifted resource code reads (offsets in the original device object).
constexpr uint32_t kDevMultisample = 0x195C, kDevRenderTarget = 0x19F4, kDevDepth = 0x19F8, kDevFrameBuffers = 0x1A04;
constexpr uint32_t kDevFence = 0x2C;  // the device's current fence
constexpr uint32_t kDevViewport = 0xED0;
constexpr uint32_t kDevRefs = 0x934;  // the device object's reference count
constexpr uint32_t kDevVertexShader = 0x790;
constexpr uint32_t kFmtA8R8G8B8 = 0x06, kFmtX8R8G8B8 = 0x07, kFmtLinA8R8G8B8 = 0x12, kFmtLinX8R8G8B8 = 0x1E,
                   kFmtD24S8 = 0x2A, kFmtLinD24S8 = 0x2E;

// D3DCLEAR
constexpr uint32_t kClearTarget = 0xF0, kClearZBuffer = 0x01, kClearStencil = 0x02;
// The write tracking's pages (Device::Tracking): 4 KB, the console's.
constexpr uint32_t kTrackPageBits = 12;

rt::Mem mem(const rt::Context& c) { return rt::Mem{c.mem, c.mem_size}; }
uint32_t ld(const rt::Context& c, uint32_t a) { return rt::ld32(mem(c), a, 0); }
void st(const rt::Context& c, uint32_t a, uint32_t v) { rt::st32(mem(c), a, v, 0); }

[[noreturn]] void unmodelled(const char* fn, const std::string& what) {
    static std::string why;
    why = strf("%s: %s isn't modelled yet", fn, what.c_str());
    rt::trap(0, why.c_str());
}

// ---------------------------------------------------------------- device state
struct Device {
    std::unique_ptr<gfx::Renderer> renderer;
    // Told apart from a device made later at the same address (issue_draw's state cache).
    const uint64_t serial = [] {
        static uint64_t made = 0;
        return ++made;
    }();
    std::unique_ptr<ui::Menu> menu;  // the settings menu, once the window has shown a frame
    gfx::Picture picture;            // how frames are shown (the settings)
    bool settings_changed = false;   // by the menu, since the last frame
    struct Sound {
        uint32_t channels = 0;
        std::string device;
    };
    std::optional<Sound> sound;      // the sound settings in effect (apply_settings)
    float aspect = 0;                // the shape the game draws for and frames are shown at (0: not yet set)
    D3dConfig config;
    uint32_t width = 0, height = 0, interval = 1;
    // The frame rate (the settings'): original (the game's interval) and 60
    // keep the console's vblank clock; display and unlimited pace frames by
    // the display (frame_pacing). The game takes its time step from rdtsc
    // whatever the rate (see frame_pacing).
    platform::Settings::FrameRate frame_rate = platform::Settings::FrameRate::Original;
    uint32_t frame_limit = 0;                            // the settings': frames a second at most, 0 for none
    ui::ResolutionEase ease;       // the automatic resolution lowered on a card that can't keep up
    uint32_t eased_from = 0;       // the lines it began from (update_aspect)
    bool scale_wanted = false;     // another is due (ease)
    ui::HeldBackWatch held_back;  // what holds the frame rate back, for the counter (long_frames)
    double paced_ms = 0;          // the last frame's wait for its time (frame_pacing)
    bool saves_power = false;                            // the phone saves its battery, as last looked at (Window::saves_power)
    std::chrono::steady_clock::time_point next_frame{};  // the next frame's time, pacing without vsync
    std::chrono::steady_clock::time_point last_refresh{};
    std::chrono::steady_clock::time_point last_shown{};
    bool loading = false;         // a loading page, paced by its work (loading_page)
    hud::RidingHud riding_hud;    // whether the player rides, for a picture without the HUD:
    bool no_hud = false;          // its answer at the last Swap
    uint32_t loading_frames = 0;  // the page's so far, and since when
    std::chrono::steady_clock::time_point loading_from{}, loading_shown{};  // (shown: one of its frames last presented)
    // The flat draws' extents in the frame buffer (x0, x1, y0, y1, the
    // game's pixels), this frame's and the last's: a line of text the game
    // draws in pieces moves as one when the HUD is re-anchored.
    std::vector<std::array<float, 4>> flat_now, flat_before;  // the last Swap's present (the frame rate counter)  // when the last early acquire returned (the display's refresh)
    // The last frame's flat draws joined where they touch or overlap, any
    // height (x0, x1, y0, y1): a page laid out as one (a menu's frame of
    // tiles with its buttons, panel and text) moves as one.
    std::vector<std::array<float, 4>> flat_panels;
    std::vector<std::array<float, 4>> portraits_now, portraits_before;  // hud::portrait_side's views, this frame and the last
    std::vector<uint32_t> frame_buffers;  // guest surfaces; frame_buffers[i] is the renderer's buffer i
    // Frame buffers the CPU locked (cpu_frames.cpp below): the renderer's
    // buffer index and the hash of guest memory as the image was copied there.
    struct CpuFrame {
        uint32_t index;
        uint64_t hash;
    };
    std::vector<CpuFrame> cpu_frames;
    std::chrono::steady_clock::time_point cpu_frames_checked;
    uint32_t depth = 0;                   // guest surface, or 0
    uint32_t vblank_callback = 0, vblank_data = 0;
    uint32_t vblanks = 0, swaps = 0;
    // FSR 3 (Picture::fsr3, docs/graphics.md "FSR 3"): this frame's 3D draws
    // into the back buffer, each projection to the screen, and last frame's,
    // for the lens and the reprojection (scene_motion.hpp); whether a 3D draw
    // came yet, and whether the scene was ended (the HUD's first draw).
    struct Scene {
        struct Seen {
            uint32_t draws = 0;
            scene_motion::Mat clip{}, screen{};
        };
        std::unordered_map<uint64_t, Seen> cameras;  // this frame's camera matrices (with the screen's), by their floats
        scene_motion::Mat before{};                  // last frame's camera's screen matrix
        bool had = false;                            // last frame had one
        float width = 640, height = 480;             // the back buffer's, the game's pixels
        bool drawn = false, ended = false;
        // Things that move on their own (DrawCmd::vs_uniforms_before): each
        // 3D draw's vertex uniforms, this frame's and last frame's, by the
        // draw (its program, primitive, vertices, indices and first texture,
        // and how many such came before it this frame).
        struct Object {
            std::vector<float> now, before;
            uint32_t swap = ~0u;  // d.swaps when `now` was written
        };
        std::unordered_map<uint64_t, Object> objects;
        std::unordered_map<uint64_t, uint32_t> occurrences;               // this frame's, by the draw
        struct Masks {
            std::array<uint64_t, 4> compared{}, read{};  // the vec4s compared (its position's), and kept (all it reads)
        };
        std::unordered_map<uint64_t, Masks> masks;  // by program
        uint32_t swept = 0;                                              // d.swaps at the last sweep of objects
        uint32_t moved = 0;                                              // this frame's draws that moved on their own
    } scene;
    // The video overlay (UpdateOverlay): the vblank count when it was last
    // updated, and the frame it was shown over (the front buffer as the game
    // left it, read back once per Swap), which the colour key cuts through.
    uint32_t overlay_vblank = 0;
    uint64_t frames_shown = 0;  // presented by Swap or by an overlay update (--dump-frames, --frames)
    gfx::Image overlay_base;
    uint32_t overlay_base_swaps = ~0u;
    bool movie_shape = false;  // the overlay's frames, or a loading page, are being shown at 4:3 (show_movie_shape)
    // Bumped whenever the CPU may have changed a resource's memory: a lock
    // or a destroy (both reach D3D_BlockOnResource), or a CopyRects. A
    // render target's memory is compared again only after one of these,
    // or once a frame (as textures are).
    uint32_t memory_epoch = 0;
    std::chrono::steady_clock::time_point frame_began{};  // for the long-frame log
    mutable std::chrono::steady_clock::time_point epoch;  // vblank 0
    uint32_t sleeps_seen = 0;                            // how often the computer slept, as Swap last saw it (the menu's pause)
    mutable std::chrono::nanoseconds slept{0};            // of the computer's sleep, what epoch has left out (vblanks_elapsed)
    uint8_t gamma[3][256];
    uint32_t heap = 0, heap_used = 0, heap_size = 0;  // guest memory for resource headers
    uint32_t push_sink = 0;  // where D3D's own code (lifted helpers) writes GPU methods; never read
    // The vertex program constants as the GPU holds them (D3D's registers
    // -96..95, biased by 96): what the push buffer would have loaded.
    uint32_t vs_constants[192][4] = {};
    uint32_t vs_program[136][4] = {};  // the GPU's vertex program memory, as Load(Vertex)Shader fills it
    uint32_t vs_program_writes = 0;     // counts the loads that changed it
    // A program's words hashed, by its start slot, as of vs_program_writes
    // (issue_draw: every draw gathered and hashed up to 136 instructions).
    struct ProgramHash {
        uint64_t hash = 0;
        uint32_t writes = UINT32_MAX;
    } vs_program_hash[136];
    // Pixel shader constant 0 as given (the GPU's fog/specular factor input
    // the original also loads from it).
    uint32_t ps_constant0[3] = {};
    // The game's own push-buffer writes (BeginPush/EndPush): a guest buffer.
    uint32_t push = 0, push_dwords = 0, push_begun = 0;
    // Immediate mode (Begin, SetVertexData*, End): the GPU's attribute
    // registers, which ones were ever written, and the vertices since Begin.
    uint32_t immediate = 0;  // the primitive between Begin and End, 0 outside
    float attribute_values[16][4] = {};
    uint32_t attributes_written = 0;
    // The transforms SetModelView gives the GPU (D3D's matrix layout, row
    // vectors), which the fixed-function pipeline uses in place of
    // World × View × Projection while D3D's dirty flag 0x80000000 is set.
    float model_view[16] = {}, inverse_model_view[12] = {}, composite[16] = {};
    std::vector<float> immediate_vertices;  // 16 vec4s a vertex
    // Draws decoded since the last Swap, until the renderer draws them.
    // Shaders made so far, by key, and textures uploaded, by their header and address.
    std::unordered_map<uint64_t, std::vector<uint32_t>> shaders;
    // What each was made from, for the renderer's pipeline library (gfx::DrawCmd::vs_program).
    std::unordered_map<uint64_t, gfx::vsh::Program> vs_programs;
    std::unordered_map<uint64_t, gfx::nv2a::CombinerSetup> fs_setups;
    // Programs that place vertices by one matrix, oPos = (v0·c[n], …, v0·c[n+3])
    // as the first four instructions: n (0-191), or -1 (flat_overlay).
    std::unordered_map<uint64_t, int> position_matrix;
    // Programs that take the eye position to clip space by four constants
    // in a row (the projection: camera_matrix_of): the first, or -1.
    std::unordered_map<uint64_t, int> camera_matrix;
    // Each stage's palette as last read, and its hash (stage_texture).
    struct StagePalette {
        std::array<uint8_t, 256 * 4> bytes{};
        uint32_t entries = 0;
        uint64_t hash = 0;
    };
    std::array<StagePalette, 4> stage_palettes;
    // The fixed-function program's composite matrices and the transforms
    // they were made from (composite_constants).
    struct CompositeConstants {
        std::array<float, 16> world{}, view{}, projection{};
        std::array<float, 32> uniforms{};
        bool valid = false;
    } composite_cache;
    struct CachedTexture {
        uint32_t id = 0;
        std::vector<uint8_t> texels;  // the guest's texels when uploaded, compared byte for byte
        uint32_t checked = ~0u;  // the frame the texels were last compared
        uint32_t checked_epoch = ~0u;  // and the memory_epoch then (a lock within the frame compares again)
        uint32_t seen = 0;       // track.gen when they were last found the same (0: compare)
        uint32_t used = 0;       // the swap it was last drawn in (sweep_textures)
        uint32_t data = 0;       // where its texels are
        bool palettized = false; // decoded through a palette: one of these for each palette it was drawn with
        uint32_t dims = 2;
        bool linear = false;
        uint32_t width = 0, height = 0, depth = 1;
        // How many levels more than the game's texture its pack replacement
        // has above the same size (stage_sampler ends its levels where the
        // game's own end).
        int32_t level_shift = 0;
        // Texture packs (texture_packs.hpp): the packs' generation it was last
        // decoded at, its name while its replacement is being read, and
        // whether a replacement is what the GPU has.
        uint64_t pack_generation = 0;
        std::string pack_waiting;
        bool pack_replaced = false;
        // Its texels' changes within half a second of the one before, in a
        // row (a movie's frames): from three, not dumped until it rests
        // (Billy Hatcher's rule).
        uint32_t pack_churn = 0, pack_changed = 0;
    };
    std::unordered_map<uint64_t, CachedTexture> textures;  // (sweep_textures erases)
    uint64_t textures_dropped = 0;  // by sweep_textures: a pointer to one kept from before may be to nothing
    // A vertex buffer as the write tracking (Tracking, below) knows it.
    struct TrackedBuffer {
        uint32_t gen = 0;  // its last lock
        bool freed = false, foreign = false;
    };
    // Vertex streams converted once and kept in the renderer's vertex arena
    // (vertex_arrays): one stream's attributes for one run of vertices, with
    // the guest bytes they came from, compared at every draw that uses them.
    struct VertexRun {
        uint32_t at = 0, stride = 0, count = 0;
        uint64_t layout = 0;
        std::vector<uint8_t> src;
        uint32_t first = 0, vertices = 0;  // in the arena (each attribute in its plane); vertices 0 for none
        uint32_t used = 0;               // the swap it was last drawn in
        uint32_t changes = 0;            // its bytes changed this many draws in a row
        uint32_t unstable_until = 0;     // a stream that keeps changing goes the old way until this swap
        uint32_t changed = 0;            // the swap its bytes last changed in
        uint32_t checked_swap = UINT32_MAX, checked_epoch = 0;  // when they were last found the same
        uint32_t base = 0;               // the vertex buffer's data: its locks are what can change the bytes
        const TrackedBuffer* buffer = nullptr;  // its tracking
        uint32_t seen = 0;               // track.gen when they were last found the same (0: compare)
    };
    // (Keys already mixed: hashed as they are, not byte by byte as std::hash does.)
    struct MixedKey {
        size_t operator()(uint64_t k) const noexcept { return size_t(k ^ k >> 29); }
    };
    std::unordered_map<uint64_t, VertexRun, MixedKey> vertex_runs;
    // The runs by key in one flat table (open addressing, linear probing,
    // half full at most): a look-up is a cache line or so, found or not,
    // where the map's was a cache miss or two (its buckets, its nodes). The
    // map's entries stay where they are, so the table points at them; made
    // again after a sweep erases any. (GBTGhoulies': a twelfth of its
    // runtime's time went to the map.)
    struct RunIndex {
        struct Entry {
            uint64_t key = 0;
            VertexRun* run = nullptr;  // null: empty
        };
        std::vector<Entry> table;
        size_t used = 0;
        VertexRun* find(uint64_t key) const {
            if (table.empty()) return nullptr;
            const size_t mask = table.size() - 1;
            for (size_t i = size_t(key ^ key >> 29) & mask;; i = (i + 1) & mask) {
                const Entry& e = table[i];
                if (!e.run) return nullptr;
                if (e.key == key) return e.run;
            }
        }
        void add(uint64_t key, VertexRun* run) {
            if ((used + 1) * 2 > table.size()) grow(std::max<size_t>(1024, table.size() * 2));
            put(key, run);
        }
        template <class Map> void rebuild(Map& runs) {
            size_t size = 1024;
            while (runs.size() * 2 >= size) size *= 2;
            table.assign(size, Entry{});
            used = 0;
            for (auto& [key, run] : runs) put(key, &run);
        }

    private:
        void put(uint64_t key, VertexRun* run) {
            const size_t mask = table.size() - 1;
            size_t i = size_t(key ^ key >> 29) & mask;
            while (table[i].run) i = (i + 1) & mask;
            table[i] = {key, run}, ++used;
        }
        void grow(size_t size) {
            std::vector<Entry> old = std::move(table);
            table.assign(size, Entry{});
            used = 0;
            for (const Entry& e : old)
                if (e.run) put(e.key, e.run);
        }
    } run_index;
    // Runs seen in one frame only so far, by key: the swap they were first
    // drawn in. A run takes room in the vertex arena once it's drawn again
    // in a later frame (stream_from_arena; GBTGhoulies').
    std::unordered_map<uint64_t, uint32_t, MixedKey> run_candidates;
    uint64_t runs_admitted = 0, runs_turned_away = 0;
    gfx::LossWatch losses;  // of the graphics device (graphics_anew)
    enum class CardBack : uint8_t { No, Same, Another } card_back = CardBack::No;  // to be said by the menu, once it can
    uint64_t card_back_from = 0;  // frames_shown then
    bool muted = false;  // the sound off while the window lacks the focus (apply_volume)
    uint32_t arena_full = 0;  // runs converted for their draw only, for want of room in the arena
    uint32_t vertex_pressure_sweep = UINT32_MAX;  // the last swap swept for lack of arena space
    uint64_t vertex_pressure_sweeps = 0;
    // Textures the game renders into: the renderer's image for each, by the
    // guest address of its texels. Their texels live on the GPU; guest
    // memory keeps what the CPU last put there, hashed, so a CPU write (the
    // memory reused for another resource) takes over from the GPU's image.
    struct TargetTexture {
        CachedTexture texture;  // the renderer's id, the shape
        uint32_t format = 0;
        uint64_t guest = 0;     // hash of the guest bytes when last rendered
        uint32_t pitch = 0;     // bytes a row, for a linear one
        uint32_t checked_swap = ~0u, checked_epoch = ~0u;  // when guest was last compared with the memory
        bool guest_current = false;  // the GPU image has no unmirrored writes
        uint32_t seen = 0;  // the write-tracking generation that comparison vouches for (texture_since; 0 for none)
    };
    std::map<uint32_t, TargetTexture> targets;
    uint32_t scale_x = 0, scale_y = 0;  // the render resolution the targets' copies were last made at (update_aspect)
    // Depth surfaces other than the device's, as the renderer's depth
    // targets, by the guest address of their data.
    struct DepthTarget {
        uint32_t id = 0, width = 0, height = 0;
        uint32_t pitch = 0;  // bytes a row, for a linear one
        bool linear = false;
        uint64_t drawn = 0;   // bumped each time it's bound: what it holds may have changed
        uint64_t guest = 0;   // hash of its guest memory, which the GPU never writes
        uint32_t checked_swap = ~0u, checked_epoch = ~0u;
        uint32_t seen = 0;    // the write-tracking generation that comparison vouches for (texture_since)
        // Its depth and stencil as the console's memory holds them, for draws
        // that read the surface as an A8R8G8B8 texture (depth_texture).
        CachedTexture packed;
        uint64_t packed_drawn = ~0ull;
    };
    std::map<uint32_t, DepthTarget> depth_targets;
    std::vector<std::string> said;  // notices given once
    // Which resources' memory the CPU may have written, from the game's own
    // use of Direct3D (track_*, "What the CPU writes" below).
    struct Tracking {
        uint32_t gen = 1;                   // bumped by each write event
        std::vector<uint32_t> page_gen;     // each 4 KB page's last write event
        uint32_t paged = 0;                 // the last event over pages (or everything)
        uint32_t everything = 0;            // a write event whose extent isn't known: everything before it is stale
        std::map<uint32_t, uint32_t> freed;    // [lo, hi): a destroyed resource's memory, anyone's until locked again
        std::map<uint32_t, uint32_t> foreign;  // [lo, hi): locked by a thread that doesn't draw
        std::unordered_map<uint32_t, TrackedBuffer> buffers;  // vertex buffers, by their data's address (never erased: runs point into it)
        uint32_t draw_thread = 0;           // the guest thread (its TIB) that made the device and draws
        bool exact = true;                  // false once another thread draws: every resource compared each frame
    } track;
    TexturePacks packs;  // replacements and dumps (texture_packs.hpp; the settings' texture_packs and dump_textures)
};
Device* g_device = nullptr;
std::atomic<float> g_game_step{0.0f};
std::atomic<float> g_game_frame_limit{60.0f};
void apply_settings(Device& d, const platform::Settings& s);
void graphics_anew(Device& d);  // (before swap)
void menu_anew(Device& d);
// A trace of what the game draws, for finding rendering bugs (docs/graphics.md):
// QILIN_TRACE_DRAWS=N[,M] logs every clear, draw and copy of frames N to M
// (default N) on stderr, with the state that matters; QILIN_TRACE_MATCH=a|b
// keeps only the lines with one of them in; QILIN_TRACE_DUMP=dir also writes
// those frames there (frame_NNNNN.png) and what each render target a logged
// draw samples holds (swap_n_address.pam).
bool trace_draws(const Device& d);
bool trace_wanted(const std::string& line);
bool g_trace_matched = false;  // a line was logged this frame: QILIN_TRACE_DUMP keeps it
void update_aspect(rt::Context& c, Device& d, bool settings_changed);

Device& device(const char* fn) {
    if (!g_device) unmodelled(fn, "a call before Direct3D_CreateDevice");
    return *g_device;
}

// Guest memory for the runtime's resource headers: a contiguous block, bump-allocated.
uint32_t guest_alloc(Device& d, uint32_t bytes) {
    bytes = (bytes + 15) & ~15u;
    if (!d.heap || d.heap_used + bytes > d.heap_size) {
        d.heap_size = 0x10000;
        d.heap = contiguous(d.heap_size, 0, kPhysicalLimit - 1, 0x1000, 4);
        d.heap_used = 0;
        if (!d.heap) rt::trap(0, "D3D: out of guest memory for resource headers");
    }
    const uint32_t at = d.heap + d.heap_used;
    d.heap_used += bytes;
    return at;
}

// A D3DSurface header: Common, Data, Lock, Format, Size, Parent (24 bytes).
// Frame buffers are linear, so the size goes in Size: width - 1, height - 1
// and the pitch in 64-byte units, less one.
uint32_t make_surface(rt::Context& c, Device& d, uint32_t format, uint32_t width, uint32_t height, uint32_t bytes_per_pixel) {
    const uint32_t s = guest_alloc(d, 24), pitch = width * bytes_per_pixel;
    // The pixels: contiguous memory, as the original allocates frame
    // buffers, so a CPU lock (the disc-error screen draws into the front
    // buffer) writes guest memory. The renderer's image is what's drawn and shown.
    const uint32_t data = contiguous(pitch * height, 0, kPhysicalLimit - 1, 0x10000, 4);
    if (!data) rt::trap(0, "D3D: out of contiguous memory for a frame buffer");
    st(c, s, kTypeSurface | kIntRef1 | kD3DCreated);  // held by the device; no outside reference yet
    st(c, s + 4, data);                                // Data: the physical address
    st(c, s + 8, 0);
    st(c, s + 12, (format << 8) | (2u << 4) | 1u);     // 2 dimensions, DMA context A
    st(c, s + 16, (width - 1) | ((height - 1) << 12) | ((pitch / 64 - 1) << 24));
    st(c, s + 20, 0);
    return s;
}

// The device fields the lifted resource code reads: the frame buffers (the
// one being drawn, the front buffer, the next), the render target, the
// depth buffer and the multisample type.
void mirror_device(rt::Context& c, const Device& d) {
    const uint32_t n = uint32_t(d.frame_buffers.size()), back = d.renderer->back_index();
    st(c, g_device_storage + kDevFrameBuffers, d.frame_buffers[back]);
    st(c, g_device_storage + kDevFrameBuffers + 4, d.frame_buffers[d.renderer->front_index()]);
    st(c, g_device_storage + kDevFrameBuffers + 8, n > 2 ? d.frame_buffers[(back + 1) % n] : 0);
    st(c, g_device_storage + kDevMultisample, kMultisampleNone);
    // The automatic depth-stencil surface (0 without one), where this
    // build's device set-up keeps it (+0x1A10, 0x16CC83): its default state
    // (0x16C5D0) sets D3DRS_ZENABLE to whether there is one, so without this
    // every title that never sets ZENABLE itself draws without depth.
    st(c, g_device_storage + 0x1A10, d.depth);
    // The multisample type's horizontal and vertical sample factors as
    // floats (+0x968, +0x96C), as the original's frame-buffer set-up keeps
    // them: D3D_CommonSetMultiSampleModeAndScale derives the scale from them.
    st(c, g_device_storage + 0x968, std::bit_cast<uint32_t>(float(kMultisampleNone >> 4 & 0xF)));
    st(c, g_device_storage + 0x96C, std::bit_cast<uint32_t>(float(kMultisampleNone & 0xF)));
}

uint32_t add_ref(rt::Context& c, uint32_t r) {  // D3DResource_AddRef, as the original
    const uint32_t common = ld(c, r);
    if ((common & kRefMask) == 0 && (common & kTypeMask) == kTypeSurface && ld(c, r + 20)) add_ref(c, ld(c, r + 20));
    st(c, r, common + 1);
    return (common + 1) & kRefMask;
}

// ---------------------------------------------------------------- vblanks
// The display's vertical blank: 60/1.001 Hz for NTSC, which the console's
// settings select (ExQueryNonVolatileSetting). Swap waits for the vblank
// after the presentation interval, then the game's vblank callback runs for
// each vblank that went by, the last one flagged D3DVBLANK_SWAPDONE: the game
// takes its time step from that count.
constexpr double kVblankHz = 60000.0 / 1001.0;

uint32_t vblanks_elapsed(const Device& d) {
    const auto now = host::clock::now();
    // The PC slept: its hours held no refreshes, as the game's other clocks
    // have it (tsc.cpp). The game's vblank callback was run for every one on
    // waking, 216,000 an hour, and its timers counted them all.
    if (const auto slept = host::game_clock_slept(now); slept != d.slept) {
        d.epoch += std::chrono::duration_cast<std::chrono::steady_clock::duration>(slept - d.slept);
        d.slept = slept;
    }
    const double s = std::chrono::duration<double>(now - d.epoch).count();
    return uint32_t(s * kVblankHz);
}

void run_vblanks(rt::Context& c, Device& d, uint32_t until, bool swap_done) {
    while (d.vblanks < until) {
        ++d.vblanks;
        if (!d.vblank_callback) continue;
        // D3DVBLANKDATA: VBlank (the count), Swap (swaps so far), Flags.
        st(c, d.vblank_data, d.vblanks);
        st(c, d.vblank_data + 4, d.swaps);
        st(c, d.vblank_data + 8, swap_done && d.vblanks == until ? 1u : 0u);
        call_guest(c, d.vblank_callback, {d.vblank_data});
    }
}

// The game times its frames itself: its main loop's frame (0x33720) reads
// the time-stamp counter (0xF60F0) and turns the ticks since the last frame
// into frames a second (0xF6120, by the clock rate it measured against
// QueryPerformanceCounter at start-up, 0xF6010); its updates scale by the
// step, 60 over that rate. But the loop first waits, sleeping, while that
// rate is over its limit at +0x6C, 60: above 60 Hz the game still made only
// 60 frames a second. game_hooks.cpp sets the limit by the frame rate
// setting at each frame (game_frame_limit).
// Debugging aids for exploring the game in scripted runs (docs/runtime.md):
// QILIN_DUMP_RAM=frame,file writes guest memory to a file at that frame
// (to find where the game keeps something by comparing two dumps), and
// QILIN_POKE=frame:addr=value[,addr=value...] (hexadecimal, 32-bit words)
// writes guest memory once at that frame (to unlock a place the script
// can't reach yet); QILIN_POKE=ms:T:addr=value[,...] at T ms of the
// script's clock instead (from the first controller poll, as an ms: press
// script counts), the same moment at any frame rate. Several moments, one
// after the other, are separated by semicolons. Neither is set in
// normal use.
void debug_memory(rt::Context& c, const Device& d) {
    static const char* dump = std::getenv("QILIN_DUMP_RAM");
    static const char* poke = std::getenv("QILIN_POKE");
    // Set but empty (a script's `QILIN_POKE=` for "none") is no poke, as an
    // empty QILIN_DUMP_RAM or QILIN_WATCH is nothing: it stopped the run.
    if (poke && !*poke) poke = nullptr;
    // QILIN_WATCH=[ms:]AT:ADDR[,ADDR...] (hexadecimal addresses): from then
    // on, the game's functions that write each word are logged (what writes
    // a value a RAM dump found; guest_ram.cpp's watch_guest_word).
    static const char* watch = std::getenv("QILIN_WATCH");
    if (watch && *watch) {
        const bool by_ms = std::strncmp(watch, "ms:", 3) == 0;
        const char* entry = watch + (by_ms ? 3 : 0);
        const uint64_t at = std::strtoull(entry, nullptr, 10);
        const int64_t script_ms = by_ms ? host::script_elapsed_ms() : -1;
        if (by_ms ? script_ms >= 0 && uint64_t(script_ms) >= at : d.frames_shown >= at) {
            const char* colon = std::strchr(entry, ':');
            if (!colon) unmodelled("QILIN_WATCH", "a value without :address");
            for (const char* p = colon + 1; *p;) {
                char* end = nullptr;
                std::string why;
                if (!host::watch_guest_word(uint32_t(std::strtoul(p, &end, 16)), &why)) unmodelled("QILIN_WATCH", why);
                p = *end == ',' ? end + 1 : end;
                if (*end && *end != ',') unmodelled("QILIN_WATCH", "addresses not separated by commas");
            }
            watch = nullptr;
        }
    }
    // QILIN_DUMP_RAM=[ms:]AT,FILE[;AT,FILE...]: several dumps (two at the same
    // moments of runs at two frame rates find what moves by the frame).
    if (dump && *dump) {
        const bool by_ms = std::strncmp(dump, "ms:", 3) == 0;
        const char* entry = dump + (by_ms ? 3 : 0);
        const uint64_t at = std::strtoull(entry, nullptr, 10);
        const int64_t script_ms = by_ms ? host::script_elapsed_ms() : -1;
        if (by_ms ? script_ms >= 0 && uint64_t(script_ms) >= at : d.frames_shown >= at) {
            const char* comma = std::strchr(entry, ',');
            if (!comma) unmodelled("QILIN_DUMP_RAM", "a value without ,file");
            const char* semi = std::strchr(comma, ';');
            const std::string file(comma + 1, semi ? size_t(semi - comma - 1) : std::strlen(comma + 1));
            FILE* f = std::fopen(file.c_str(), "wb");
            // RAM: the guest's view is 4 GB, mostly unmapped (a write of it
            // all failed at the first hole and stopped the run).
            const size_t bytes = std::min<size_t>(c.mem_size, host::memory_map().ram_size);
            const bool written = f && std::fwrite(c.mem, 1, bytes, f) == bytes;
            if (f) std::fclose(f);
            if (!written) unmodelled("QILIN_DUMP_RAM", strf("writing %s", file.c_str()));
            // The next entry, keeping the ms: form.
            static std::string rest;
            rest = semi ? (by_ms ? "ms:" : "") + std::string(semi + 1) : std::string();
            dump = rest.c_str();
        }
    }
    const bool poke_ms = poke && std::strncmp(poke, "ms:", 3) == 0;
    const uint64_t poke_at = poke ? std::strtoull(poke + (poke_ms ? 3 : 0), nullptr, 10) : 0;
    const int64_t script_ms = poke_ms ? host::script_elapsed_ms() : -1;
    if (poke && (poke_ms ? script_ms >= 0 && uint64_t(script_ms) >= poke_at : d.frames_shown >= poke_at)) {
        const char* p = std::strchr(poke + (poke_ms ? 3 : 0), ':');
        if (!p) unmodelled("QILIN_POKE", "a value without frame:");
        for (++p; *p && *p != ';';) {
            char* end = nullptr;
            // *PTR+OFF=value: the word at PTR (a static pointer) plus OFF,
            // for heap data whose address moves with the frame rate (the
            // heap is laid out by the frames run before).
            const bool through = *p == '*';
            uint32_t addr = uint32_t(std::strtoul(p + (through ? 1 : 0), &end, 16));
            if (through) {
                if (*end != '+') unmodelled("QILIN_POKE", "*pointer without +offset");
                addr = rt::ld32(mem(c), addr, 0) + uint32_t(std::strtoul(end + 1, &end, 16));
            }
            if (*end != '=') unmodelled("QILIN_POKE", "an entry without addr=value");
            const uint32_t value = uint32_t(std::strtoul(end + 1, &end, 16));
            rt::st32(mem(c), addr, value, 0);
            p = *end == ',' ? end + 1 : end;
            if (*end == ';') break;
            if (*end && *end != ',') unmodelled("QILIN_POKE", "entries not separated by commas");
        }
        // The next moment's, keeping the ms: form.
        const char* const semi = std::strchr(poke, ';');
        static std::string rest;
        rest = semi ? (poke_ms ? "ms:" : "") + std::string(semi + 1) : std::string();
        poke = semi ? rest.c_str() : nullptr;
    }
}

// Waiting for the next frame, at the end of Swap. Original: the console's
// vblank after the game's presentation interval, by the clock, as the
// console's Swap waits. 60: sixty frames a second by the clock (fewer on a
// slower display). Display and unlimited, with vsync and a window: the
// window's next image is taken here
// (acquire_early), which waits for the display's refresh when it has no
// free one, so the game reads its input for the next frame just after the
// refresh. Without vsync, the display's refresh rate is kept by the clock
// (display), or there's no wait (unlimited). The vblank callback then runs
// for each vblank that went by.
//
// The guest's other threads run only while this one waits (one processor:
// the game's loader has a lower priority than its main thread, and on the
// console ran in Swap's wait for the vblank), so a frame always gives up the
// processor for kYield at least, and the wait for the display is a sleep
// until just before the refresh (from when the last acquire returned), then
// the acquire: the processor is held a millisecond or so at most.
constexpr auto kYield = std::chrono::milliseconds(2);
// A frame's wait ends at its time (from GBTGhoulies' 0.49 to 0.51): asleep
// until kFinish before it (the guest's other threads running), then
// precisely (a high-resolution timer and a short spin, holding the
// processor: the others have the rest of the frame). The scheduler's sleep
// wakes on the clock thread's next look, a millisecond or two late, which
// made frames at 60 fps 16.7 ms and 17.7 ms by turns. In virtual time the
// wait is the scheduler's sleep, as it was: the clock moves only as the
// guest does, and a run goes the same way every time.
constexpr auto kFinish = std::chrono::microseconds(2500);
void pace_to(std::chrono::steady_clock::time_point t) {
    using Clock = std::chrono::steady_clock;
    if (host::clock::is_virtual()) return host::sched::sleep_until(t);
    auto ms = [](Clock::duration x) { return std::chrono::duration<double, std::milli>(x).count(); };
    double sched_late = 0;
    if (t - Clock::now() > kFinish) {
        host::sched::pace_until(t - kFinish);
        sched_late = std::max(0.0, ms(Clock::now() - (t - kFinish)));
    }
    host::sched::precise_wait_until(t);
    profiler::wait_ended(sched_late, std::max(0.0, ms(Clock::now() - t)));
}
void frame_pacing(rt::Context& c, Device& d) {
    debug_memory(c, d);
    using Rate = platform::Settings::FrameRate;
    using Clock = std::chrono::steady_clock;
    host::sched::spare_processor(d.frame_rate != Rate::Original);
    if (d.loading) {
        // A millisecond a step, so the game's clock moves in each, and the
        // threads that read the disc and mix the sound have their turns.
        const auto next = Clock::now() + std::chrono::milliseconds(1);
        host::sched::yield_until(next);
        host::sched::precise_wait_until(next);
        d.next_frame = Clock::now();
        mirror_device(c, d);
        run_vblanks(c, d, std::max(d.vblanks, vblanks_elapsed(d)), true);
        return;
    }
    if (d.frame_rate == Rate::Original) {
        const uint32_t target = std::max(d.vblanks + d.interval, vblanks_elapsed(d) + 1);
        host::report_game_work(int64_t(1e9 * std::max(d.interval, 1u) / kVblankHz));
        // The thread blocks until then, as on the console: other guest threads run.
        pace_to(d.epoch + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(target) / kVblankHz)));
        mirror_device(c, d);
        run_vblanks(c, d, target, true);
        return;
    }
    float hz = d.config.refresh_hz > 0 ? d.config.refresh_hz : d.config.window ? d.config.window->refresh_rate() : 0.0f;
    if (hz < 24.0f || hz > 1000.0f) hz = float(kVblankHz);
    if (d.frame_rate == Rate::Sixty) hz = std::min(hz, float(kVblankHz));
    // The player's own limit, where it is under what would come: the frames
    // then come by the clock, as at 60, not at the display's refresh.
    const bool limited = d.frame_limit && d.frame_rate != Rate::Sixty && (float(d.frame_limit) < hz || (d.frame_rate == Rate::Unlimited && !d.picture.vsync));
    if (limited) hz = float(d.frame_limit);
    const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz));
    host::report_game_work(std::chrono::nanoseconds(period).count());  // (Android: what this frame took of its time)
    // The runtime's clock: in virtual time the host's would put the frame's
    // time in another clock than the wait's (the frames came as fast as the
    // host made them, 2 ms of virtual time apart).
    const auto now = host::clock::now();
    bool by_display = false;
    // A frame with time to spare waits for its time, the guest's other
    // threads running meanwhile. One that's late gives way for up to kYield
    // only while they have something to do (GBTGhoulies: a frame of 15 ms
    // of work made 18 with an idle processor and missed its time). In
    // virtual time, a sleep for kYield at least, as before.
    auto give_way = [&](Clock::time_point wake) {
        if (host::clock::is_virtual()) return host::sched::sleep_until(std::max(now + kYield, wake));
        if (wake >= now + kYield) return pace_to(wake);
        if (wake > now) pace_to(wake);
        host::sched::yield_until(now + kYield);
    };
    if (d.picture.vsync && d.config.window && d.frame_rate != Rate::Sixty && !limited) {
        const auto before_refresh = d.last_refresh + period - std::chrono::microseconds(1500);
        give_way(before_refresh);
        by_display = d.renderer->acquire_early();
        if (by_display) d.last_refresh = Clock::now();
    }
    if (!by_display) {
        auto wake = now + kYield;
        if (d.frame_rate == Rate::Display || d.frame_rate == Rate::Sixty || limited) {
            d.next_frame += period;
            if (d.next_frame < now - period || d.next_frame > now + 2 * period) d.next_frame = now;  // fell behind, or a new start
            wake = std::max(wake, d.next_frame);
            if (!host::clock::is_virtual()) give_way(d.next_frame);
            else if (wake > host::clock::now()) host::sched::sleep_until(wake);
        } else if (host::clock::is_virtual()) {
            if (wake > host::clock::now()) host::sched::sleep_until(wake);
        } else {
            // Unlimited: the others have up to kYield, but only while one of
            // them is ready (GBTGhoulies: a sleep of kYield, ending on the
            // clock thread's next look, was three quarters of a frame).
            host::sched::yield_until(wake);
        }
    }
    mirror_device(c, d);
    run_vblanks(c, d, std::max(d.vblanks, vblanks_elapsed(d)), true);
}

// A run's own end (--frames, a test run's quit), asked for from the game's
// thread. With a window it ends on the host's first thread, which owns the
// window (pump_window): torn down from the game's thread, the swapchain's
// and the window's destruction wait for that thread, parked for the guest's
// processor, and the run hung there (with vsync, not responding).
std::atomic<bool> g_stop_asked{false};
void stop_run(const Device& d) {
    if (d.config.window && !host::sched::on_main_thread()) {
        g_stop_asked = true;
        return;
    }
    host::shutdown_player();
    std::exit(0);
}

// ---------------------------------------------------------------- frames out
void deliver_frame(Device& d) {
    const uint64_t n = ++d.frames_shown;
    if (qilin::start_steps()) {  // (each picture read back until one isn't black: this start is that much slower)
        static bool seen = false, presented = false;
        if (!std::exchange(presented, true)) qilin::start_step("the first picture handed over");
        if (!seen) {
            const gfx::Image im = d.renderer->read_front_buffer();
            for (size_t k = 0; !seen && k + 4 <= im.rgba.size(); k += 4) seen = im.rgba[k] > 16 || im.rgba[k + 1] > 16 || im.rgba[k + 2] > 16;
            if (seen) qilin::start_step(strf("the first picture that isn't black, picture %llu", (unsigned long long)n).c_str());
        }
    }
    frame_shown();
    start_done();
    if (!d.config.window && quit_asked()) {  // (with one, pump_window looks)
        std::printf("qilin_run: the system asked the game to end, after %llu frames\n", (unsigned long long)n);
        stop_run(d);
    }
    static const char* trace_dir = std::getenv("QILIN_TRACE_DUMP");
    if ((!d.config.dump_dir.empty() && !d.config.dump_ms && n % d.config.dump_every == 0) || (trace_dir && trace_draws(d) && std::exchange(g_trace_matched, false))) {
        gfx::Image im = d.renderer->read_front_buffer();
        for (size_t i = 0; i < im.rgba.size(); i += 4) {  // as the TV gets it: through the gamma ramp, alpha unused
            for (int k = 0; k < 3; ++k) im.rgba[i + k] = d.gamma[k][im.rgba[i + k]];
            im.rgba[i + 3] = 255;
        }
        const std::string path = (d.config.dump_dir.empty() ? std::string(trace_dir) : d.config.dump_dir) + strf("/frame_%05llu.png", (unsigned long long)n);
        gfx::write_png_later(path, std::move(im));  // compressing takes longer than a frame at high resolutions (finished at shutdown)
    }
    // A capture (F9): every frame it spans, as the TV gets it, at the game's
    // size, and the first four at the render resolution too (full_NNNNN.png):
    // what the reduction to the game's size averages away (thin stripes,
    // edges) shows there. Written on the PNG thread: compressing takes longer
    // than a frame at high resolutions.
    if (gfx::capture::active()) {
        const std::string dir = qilin::utf8_path(gfx::capture::dir());
        const bool full = gfx::capture::until() - d.swaps > gfx::capture::kFrames - 4;
        for (int pass = 0; pass < (full ? 2 : 1); ++pass) {
            gfx::Image im = pass ? d.renderer->read_front_buffer_full() : d.renderer->read_front_buffer();
            for (size_t i = 0; i < im.rgba.size(); i += 4) {
                for (int k = 0; k < 3; ++k) im.rgba[i + k] = d.gamma[k][im.rgba[i + k]];
                im.rgba[i + 3] = 255;
            }
            gfx::write_png_later(dir + strf(pass ? "/full_%05llu.png" : "/frame_%05llu.png", (unsigned long long)n), std::move(im));
        }
    }
    // --dump-ms and --until-ms: by the run's clock from the first frame.
    if (d.config.dump_ms || d.config.until_ms) {
        static const auto first = host::clock::now();
        static uint64_t next_dump = 0;
        const uint64_t ms = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(host::clock::now() - first).count());
        if (d.config.dump_ms && !d.config.dump_dir.empty() && ms >= next_dump) {
            const uint64_t slot = ms / d.config.dump_ms * d.config.dump_ms;
            next_dump = slot + d.config.dump_ms;
            // At the render resolution and the picture's shape, as the
            // player sees it (the HUD's placement on a wide one shows).
            gfx::Image im = d.renderer->read_front_buffer_full();
            for (size_t i = 0; i < im.rgba.size(); i += 4) {
                for (int k = 0; k < 3; ++k) im.rgba[i + k] = d.gamma[k][im.rgba[i + k]];
                im.rgba[i + 3] = 255;
            }
            gfx::write_png_later(d.config.dump_dir + strf("/frame_t%07llums.png", (unsigned long long)slot), std::move(im));
        }
        if (d.config.until_ms && ms >= d.config.until_ms && !g_stop_asked) {
            std::fflush(stderr);
            std::printf("qilin_run: %llu frames presented in %llu ms; stopping as asked (--until-ms)\n", (unsigned long long)n,
                        (unsigned long long)ms);
            std::fflush(stdout);
            stop_run(d);
            return;
        }
    }
    if (d.config.max_frames && n >= d.config.max_frames && !g_stop_asked) {
        std::fflush(stderr);
        std::printf("qilin_run: %llu frames presented; stopping as asked (--frames)\n", (unsigned long long)n);
        std::fflush(stdout);
        stop_run(d);
    }
}

// ---------------------------------------------------------------- the API
// VOID Direct3D_SetPushBufferSize(DWORD PushBufferSize, DWORD KickOffSize):
// sizes of the GPU command buffer, which the original keeps for CreateDevice.
// The runtime has no push buffer; the values are kept where the original keeps them.
void set_push_buffer_size(rt::Context& c) {
    st(c, kPushBufferSize, arg(c, 0));
    st(c, kKickOffSize, arg(c, 1));
    ret(c, c.eax, 8);
}

// HRESULT Direct3D_CreateDevice(UINT Adapter, D3DDEVTYPE, HWND, DWORD BehaviorFlags,
//     D3DPRESENT_PARAMETERS*, IDirect3DDevice8** ppReturnedDeviceInterface)
void init_push_sink(rt::Context& c, Device& d);
void absent_colour_registers(rt::Context& c, uint32_t vs);

// The guest-visible part of the original's device initialisation, after the
// frame buffers (0x17AB79 on): the fixed-function vertex shader for
// XYZRHW and then XYZ, the passthrough shader object at 0x184360 cleared
// (flags 0x10), then the default state (the lifted 0x179FE0: identity
// transforms, the render and texture-stage state defaults, no textures).
// The render target the original sets here is mirror_device's.
void init_device_state(rt::Context& c) {
    st(c, g_device_storage + 0x790, 0x17A3B8);
    host::call_guest(c, 0x16B0B0, {4});  // D3DFVF_XYZRHW
    host::call_guest(c, 0x16B0B0, {2});  // D3DFVF_XYZ
    absent_colour_registers(c, 0x17A3B8);  // what that call pushed of them
    for (uint32_t k = 0; k < 0x46; ++k) st(c, 0x17A2A0 + 4 * k, 0);
    st(c, 0x17A2A4, 0x10);
    // SetRenderTarget(back buffer, depth buffer), which also sets the
    // multisample scale and the viewport the vertex programs depend on.
    st(c, g_device_storage + kDevRenderTarget, 0);
    st(c, g_device_storage + kDevDepth, 0);
    host::call_guest(c, 0x167530, {ld(c, g_device_storage + kDevFrameBuffers), g_device->depth});
    host::call_guest(c, 0x16C5D0, {});
}

void guest_pause(std::chrono::milliseconds t);
#if !defined(QILIN_IOS)
void app_away(bool away);
#endif

void create_device(rt::Context& c) {
    const uint32_t pp = arg(c, 4), out = arg(c, 5);
    if (g_device) unmodelled("Direct3D_CreateDevice", "creating a second device");
    // D3DPRESENT_PARAMETERS: BackBufferWidth, BackBufferHeight, BackBufferFormat,
    // BackBufferCount, MultiSampleType, SwapEffect, hDeviceWindow, Windowed,
    // EnableAutoDepthStencil, AutoDepthStencilFormat, Flags,
    // FullScreen_RefreshRateInHz, FullScreen_PresentationInterval, BufferSurfaces[3],
    // DepthStencilSurface.
    const uint32_t width = ld(c, pp), height = ld(c, pp + 4), format = ld(c, pp + 8), count = std::max<uint32_t>(ld(c, pp + 12), 1);
    const uint32_t multisample = ld(c, pp + 16), auto_depth = ld(c, pp + 32), depth_format = ld(c, pp + 36);
    const uint32_t interval = ld(c, pp + 48);
    if (ld(c, pp + 52) || ld(c, pp + 56) || ld(c, pp + 60) || ld(c, pp + 64))
        unmodelled("Direct3D_CreateDevice", "frame buffers the title allocates itself (BufferSurfaces)");
    if (format != kFmtA8R8G8B8 && format != kFmtX8R8G8B8 && format != kFmtLinA8R8G8B8 && format != kFmtLinX8R8G8B8)
        unmodelled("Direct3D_CreateDevice", strf("back buffer format %#x", format));
    if (auto_depth && depth_format != kFmtD24S8 && depth_format != kFmtLinD24S8)
        unmodelled("Direct3D_CreateDevice", strf("depth buffer format %#x", depth_format));
    if (count > 2) unmodelled("Direct3D_CreateDevice", strf("%u back buffers", count));
    // SwapEffect (+20): with D3DSWAPEFFECT_COPY (3), or an anti-aliased
    // multisample type, the library keeps one back buffer and copies it to a
    // separate front buffer (its device flag 0x4000); this layer only flips.
    if (ld(c, pp + 20) == 3) unmodelled("Direct3D_CreateDevice", "D3DSWAPEFFECT_COPY");
    if (interval & 0x80000000u) unmodelled("Direct3D_CreateDevice", "D3DPRESENT_INTERVAL_IMMEDIATE");

    auto d = std::make_unique<Device>();
    d->config = d3d_config();
    d->width = width;
    d->height = height;
    d->interval = interval == 0 ? 1 : interval == 4 ? 3 : interval == 8 ? 4 : interval;  // ONE, TWO, THREE (4), FOUR (8)
    gfx::Config gc;
    gc.width = width;
    gc.height = height;
    gc.back_buffers = count;
    gc.depth_stencil = auto_depth != 0;
    gc.gpu = d->config.gpu;
    if (d->config.settings) gc.card = d->config.settings->graphics_card;
    gc.pipeline_cache = d->config.pipeline_cache;
    gc.background_thread = host::sched::run_behind;
    gc.vertex_planes = 0x23F;  // 0 to 5 and 9: what the menus, the stables and the yard are drawn with
    if (platform::Window* w = d->config.window) {
        gc.surface.instance_extensions = w->vulkan_instance_extensions();
        gc.surface.loader = w->vulkan_loader();
        gc.surface.create = [w](void* instance, std::string* error) { return w->create_surface(instance, error); };
        gc.surface.size = [w](uint32_t* pw, uint32_t* ph) {
            if (w->minimized()) *pw = *ph = 0;
            else w->pixel_size(pw, ph);
        };
#if !defined(QILIN_IOS)
        (void)w->take_new_surface();  // (the one it is made on)
        gc.surface.renewed = [w] { return w->take_new_surface(); };
#endif
    }
    std::string error;
    qilin::start_step("the game asks for its picture");
    d->renderer = gfx::Renderer::create(gc, &error);
    qilin::start_step("the graphics card");
    if (!d->renderer) {
        std::fflush(stdout);
        qilin::say_build_line(stderr);
        std::fprintf(stderr, "qilin: can't start the renderer: %s\n", error.c_str());
        host::shutdown_player();  // the sound and controllers, which are up already
#if defined(QILIN_IOS)
        platform::ios::show_fatal(("The game can't draw: " + error).c_str());
#endif
        qilin::notify_stop(("The game can't draw: " + error).c_str());
        std::exit(3);
    }
    // Its work on a thread of its own (gfx::make_threaded): this thread
    // translates the game's calls and goes on with the game. Off on Apple's
    // systems for now (the window's calls belong on the main thread there),
    // and with QILIN_RENDER_THREAD=0; QILIN_RENDER_THREAD=1 turns it on.
    {
        const char* e = std::getenv("QILIN_RENDER_THREAD");
#if defined(__APPLE__)
        const bool threaded = e && *e == '1';
#else
        const bool threaded = !e || *e != '0';
#endif
        if (threaded) d->renderer = gfx::make_threaded(std::move(d->renderer));
    }
#if defined(QILIN_IOS)
    // From here the app's going to the background waits for the game to
    // park (window.hpp), giving it the processor to get there.
    if (platform::Window* w = d->config.window) w->set_park_pause([] { guest_pause(std::chrono::milliseconds(5)); });
#else
    if (platform::Window* w = d->config.window) w->set_away(app_away);
#endif
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < 256; ++i) d->gamma[k][i] = uint8_t(i);
    if (d->config.settings) apply_settings(*d, *d->config.settings);
    update_aspect(c, *d, true);

    // The frame buffers as guest surfaces (linear A8R8G8B8 / X8R8G8B8, as the
    // original makes them), and the depth buffer (linear D24S8).
    const uint32_t linear = format == kFmtX8R8G8B8 || format == kFmtLinX8R8G8B8 ? kFmtLinX8R8G8B8 : kFmtLinA8R8G8B8;
    for (uint32_t i = 0; i < count + 1; ++i) d->frame_buffers.push_back(make_surface(c, *d, linear, width, height, 4));
    if (auto_depth) d->depth = make_surface(c, *d, kFmtLinD24S8, width, height, 4);
    d->vblank_data = guest_alloc(*d, 12);
    d->epoch = host::clock::now();
    d->slept = host::game_clock_slept(d->epoch);  // (a sleep before the device has no vblanks to take back)

    std::printf("qilin_run: D3D device %ux%u, %u back buffer%s, %s, presentation interval %u, multisample type %#x, swap effect %u; Vulkan on %s\n",
                width, height, count, count == 1 ? "" : "s", auto_depth ? "D24S8 depth" : "no depth buffer", d->interval,
                multisample, ld(c, pp + 20), d->renderer->device_name().c_str());
    if (multisample != kMultisampleNone && multisample != 0)
        unmodelled("Direct3D_CreateDevice", strf("multisample type %#x", multisample));
    st(c, g_device_storage + kDevRefs, 1);  // the device's reference count, which Release reads
    g_device = d.release();
    g_device->track.page_gen.assign(size_t(c.mem_size >> kTrackPageBits), 0);
    g_device->track.draw_thread = c.fs_base;
    st(c, g_device_pointer, g_device_storage);
    mirror_device(c, *g_device);
    init_push_sink(c, *g_device);
    init_device_state(c);
    if (out) st(c, out, g_device_storage);
    ret(c, 0, 24);  // D3D_OK
}

// VOID D3DDevice_GetDisplayMode(D3DDISPLAYMODE*): Width, Height,
// RefreshRate, Flags, Format, as the original (0x167460) reads them: the
// front buffer's size and format, and the display's rate and flags. The
// display here is the console's standard 480-line NTSC one: 60 Hz,
// interlaced (D3DPRESENTFLAG_INTERLACED), 4:3 (the widescreen flag follows
// the picture shape the game is given, which is 4:3 for now: aspect.cpp).
void get_display_mode(rt::Context& c) {
    const Device& d = device("D3DDevice_GetDisplayMode");
    const uint32_t out = arg(c, 0), front = d.frame_buffers[d.renderer->front_index()];
    st(c, out, d.width);
    st(c, out + 4, d.height);
    st(c, out + 8, 60);
    st(c, out + 12, 0x20);
    st(c, out + 16, (ld(c, front + 12) >> 8) & 0xFF);
    ret(c, c.eax, 4);
}

// ---------------------------------------------------------------- the video overlay
// The NV2A's overlay: a YUY2 surface the display scales into a rectangle of
// the screen as it scans out, over the frame buffer, where the frame
// buffer's pixel is the colour key if one is enabled. The game plays its
// movies (XMV) through it, without Swap. Here each update is composed into
// the frame buffer being shown (over the frame the game last presented) and
// shown again at once; the update counts as taken at the next vblank, as
// GetOverlayUpdateStatus reports it.

void pump_window(const Device& d);
std::pair<uint32_t, uint32_t> surface_size(const rt::Context& c, uint32_t surf);
void long_frames(Device& d, std::chrono::steady_clock::time_point present_from, bool movie = false);

// A movie keeps its own shape. The game plays its movies at the 4:3 of the
// console's screen (a letterboxed one with its bars in the picture), and only
// its 3D is widened (aspect.cpp): shown at a wider picture's shape, a movie
// was stretched across the window (a letterboxed intro at about 3.6:1 on a
// 21:9 screen). So the frames an overlay update shows are shown at 4:3, with
// bars at the sides, and the game's next Swap (or EnableOverlay taking the
// overlay off) goes back to the game's shape. Stretch scaling still stretches.
// A loading page is one picture with its words on it, and is shown the same way (swap).
// show_picture: the settings' picture to the renderer, at the movie's shape
// while one is showing (settings changed in the menu over a paused movie).
void show_picture(Device& d) {
    gfx::Picture p = d.picture;
    if (d.movie_shape) p.aspect = 4.0f / 3.0f;
    d.renderer->set_picture(p);
}
void show_movie_shape(Device& d, bool movie) {
    if (movie == d.movie_shape) return;
    d.movie_shape = movie;
    if (std::fabs(d.picture.aspect - 4.0f / 3.0f) > 1e-4f) show_picture(d);  // (a 4:3 game's shape is the movie's already)
}
#if defined(QILIN_IOS)
bool parked_now(Device& d);
void park_in_background(Device& d);
#endif

// VOID D3DDevice_KickPushBuffer(): the original (0x167260) has the GPU start
// on the commands queued so far (CDevice_KickOff). Draws reach the renderer
// as they are made here; nothing waits to be kicked.
void kick_push_buffer(rt::Context& c) { ret(c, c.eax, 0); }

// HRESULT D3DDevice_PersistDisplay(): keeps the frame on screen through a
// reboot into another program (the original, 0x1688B0, hands a copy of the
// front buffer to the kernel, AvSetSavedDataAddress). The game calls it on
// a disc error before it gives up; the runtime doesn't reboot, so there is
// nothing to keep. S_OK, as the original returns with a front buffer.
void persist_display(rt::Context& c) { ret(c, 0, 0); }

// VOID D3DDevice_GetDisplayFieldStatus(D3DFIELD_STATUS*): Field, VBlankCount.
// The display is interlaced (GetDisplayMode), so the field is odd (1) or
// even (2), alternating every vblank, as the original reads the display's
// field register (0x168410); a progressive display would give 3.
void get_display_field_status(rt::Context& c) {
    const Device& d = device("D3DDevice_GetDisplayFieldStatus");
    const uint32_t out = arg(c, 0), n = vblanks_elapsed(d);
    st(c, out, 1u + (n & 1u));
    st(c, out + 4, n);
    ret(c, c.eax, 4);
}

// VOID D3DDevice_EnableOverlay(BOOL): this build's (0x174C20) resets the
// overlay whatever the argument, and nothing shows until the next update.
void enable_overlay(rt::Context& c) {
    Device& d = device("D3DDevice_EnableOverlay");
    show_movie_shape(d, false);
    if (d.overlay_base_swaps == d.swaps && !d.overlay_base.rgba.empty()) {  // take the overlay off the screen
        d.renderer->write_frame_buffer(d.renderer->front_index(), d.overlay_base);
        d.renderer->show_front();
    }
    d.overlay_base_swaps = ~0u;
    ret(c, c.eax, 4);
}

// BOOL D3DDevice_GetOverlayUpdateStatus(): whether the last update has been
// taken (a vblank has begun since it), as the original compares the
// device's vblank count with the one UpdateOverlay noted.
void get_overlay_update_status(rt::Context& c) {
    const Device& d = device("D3DDevice_GetOverlayUpdateStatus");
    ret(c, vblanks_elapsed(d) != d.overlay_vblank ? 1u : 0u, 0);
}

// VOID D3DDevice_UpdateOverlay(D3DSurface*, CONST RECT* SrcRect, CONST RECT*
//     DstRect, BOOL EnableColorKey, D3DCOLOR ColorKey)
void update_overlay(rt::Context& c) {
    const char* fn = "D3DDevice_UpdateOverlay";
    Device& d = device(fn);
#if defined(QILIN_IOS)
    park_in_background(d);
#endif
    graphics_anew(d);  // (a movie shows its frames here, without a Swap)
    menu_anew(d);
    const uint32_t surf = arg(c, 0), src = arg(c, 1), dst = arg(c, 2), keyed = arg(c, 3), key = arg(c, 4) & 0xFFFFFFu;
    d.overlay_vblank = vblanks_elapsed(d);
    if (!surf || !src || !dst) unmodelled(fn, "a null surface or rectangle");
    const uint32_t format = (ld(c, surf + 12) >> 8) & 0xFF, size = ld(c, surf + 16);
    if (format != 0x24 || !size) unmodelled(fn, strf("an overlay surface of format %#x (only linear YUY2, 0x24, is)", format));
    const auto [sw, sh] = surface_size(c, surf);
    const uint32_t pitch = ((size >> 24) + 1) * 64, data = ld(c, surf + 4);
    const int32_t sx0 = int32_t(ld(c, src)), sy0 = int32_t(ld(c, src + 4)), sx1 = int32_t(ld(c, src + 8)), sy1 = int32_t(ld(c, src + 12));
    const int32_t dx0 = int32_t(ld(c, dst)), dy0 = int32_t(ld(c, dst + 4)), dx1 = int32_t(ld(c, dst + 8)), dy1 = int32_t(ld(c, dst + 12));
    if (sx0 < 0 || sy0 < 0 || sx1 > int32_t(sw) || sy1 > int32_t(sh) || sx1 <= sx0 || sy1 <= sy0 || dx1 <= dx0 || dy1 <= dy0)
        unmodelled(fn, strf("source (%d, %d)-(%d, %d) of a %ux%u surface to (%d, %d)-(%d, %d)", sx0, sy0, sx1, sy1, sw, sh, dx0, dy0, dx1, dy1));
    if (uint64_t(data) + uint64_t(pitch) * sh > c.mem_size) unmodelled(fn, "a surface outside guest memory");
    if (d.overlay_base_swaps != d.swaps) {
        d.overlay_base = d.renderer->read_front_buffer();
        d.overlay_base_swaps = d.swaps;
    }
    gfx::Image im = d.overlay_base;
    const uint8_t* p = c.mem + data;
    // BT.601, video range, as the overlay's colour conversion; each
    // destination pixel from the nearest source one.
    auto clamp8 = [](int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); };
    for (int32_t y = std::max(dy0, 0); y < std::min<int32_t>(dy1, int32_t(im.height)); ++y) {
        const int32_t sy = sy0 + int32_t((int64_t(y - dy0) * (sy1 - sy0)) / (dy1 - dy0));
        for (int32_t x = std::max(dx0, 0); x < std::min<int32_t>(dx1, int32_t(im.width)); ++x) {
            uint8_t* o = &im.rgba[(size_t(y) * im.width + size_t(x)) * 4];
            if (keyed && (uint32_t(o[0]) << 16 | uint32_t(o[1]) << 8 | o[2]) != key) continue;
            const int32_t sx = sx0 + int32_t((int64_t(x - dx0) * (sx1 - sx0)) / (dx1 - dx0));
            const uint8_t* pair = p + size_t(sy) * pitch + size_t(sx & ~1) * 2;  // Y0 U Y1 V
            const int yy = 298 * (int(pair[(sx & 1) * 2]) - 16), u = int(pair[1]) - 128, v = int(pair[3]) - 128;
            o[0] = clamp8((yy + 409 * v + 128) >> 8);
            o[1] = clamp8((yy - 100 * u - 208 * v + 128) >> 8);
            o[2] = clamp8((yy + 516 * u + 128) >> 8);
            o[3] = 255;
        }
    }
    d.renderer->write_frame_buffer(d.renderer->front_index(), im);
    show_movie_shape(d, true);
    // A movie's frame is a frame shown (the long-frame log and QILIN_PROFILE):
    // counted only from Swap to Swap, a whole movie was logged as one frame
    // the game took seconds over (the intro's "frame 1241 took 9229 ms"),
    // though its pictures came at their own rate all along.
    const auto present_from = std::chrono::steady_clock::now();
    d.renderer->show_front();
    long_frames(d, present_from, true);
    deliver_frame(d);
    pump_window(d);
    ret(c, c.eax, 20);
}

// D3DSurface* D3DDevice_GetBackBuffer2(INT BackBuffer): -1 is the front
// buffer, 0 the buffer being drawn, 1 the next one. Adds a reference.
void get_back_buffer2(rt::Context& c) {
    Device& d = device("D3DDevice_GetBackBuffer2");
    const int32_t i = int32_t(arg(c, 0));
    const uint32_t n = uint32_t(d.frame_buffers.size());
    uint32_t index = 0;
    if (i == -1) index = d.renderer->front_index();
    else if (i >= 0 && uint32_t(i) < n - 1) index = (d.renderer->back_index() + uint32_t(i)) % n;
    else unmodelled("D3DDevice_GetBackBuffer2", strf("back buffer %d", i));
    const uint32_t s = d.frame_buffers[index];
    add_ref(c, s);
    ret(c, s, 4);
}

// D3DSurface* D3DDevice_GetDepthStencilSurface2(): adds a reference; null without one.
void get_depth_stencil_surface2(rt::Context& c) {
    Device& d = device("D3DDevice_GetDepthStencilSurface2");
    if (d.depth) add_ref(c, d.depth);
    ret(c, d.depth, 0);
}

// D3DSurface* D3DDevice_GetRenderTarget2(): the back buffer until SetRenderTarget exists.
void get_render_target2(rt::Context& c) {
    Device& d = device("D3DDevice_GetRenderTarget2");
    const uint32_t s = d.frame_buffers[d.renderer->back_index()];
    add_ref(c, s);
    ret(c, s, 0);
}

// ---------------------------------------------------------------- what the CPU writes
// Textures and vertex streams are uploaded once and used again while their
// guest memory is unchanged. Rather than comparing that memory every frame,
// the game's own Direct3D calls say when it can change (docs/graphics.md,
// "What the CPU writes", has the reading of this game's code behind it):
// - every lock of a texture, surface or vertex buffer is seen here (the
//   texture and surface locks reach D3D_BlockOnResource: no lock site in the
//   game passes the flag that skips it, 0x20; vertex buffer locks are
//   native), as are destroys (D3D_BlockOnResource again), the game's own
//   waits before it writes a resource (D3DResource_BlockUntilNotBusy, a jump
//   to it), resources registered over memory (D3DResource_Register: an XPR
//   bundle read into it) and CopyRects' CPU copies;
// - every CPU write into a live resource's memory happens between a lock of
//   it and the next draw that uses it, on the thread that draws.
// A write event stamps the memory it covers with a new generation; a
// texture or vertex run is compared again only when its memory carries a
// stamp newer than its last comparison. Where that can't be relied on, it
// is compared once a frame, as it always was: memory a destroyed resource
// had (anything may write it until a resource there is locked again),
// memory locked by a thread that doesn't draw, and everything once a
// second thread draws. QILIN_CHECK_TRACKING=1 compares everything as well
// and stops at the first change the tracking missed; QILIN_TRACE_LOCKS=1
// logs each write event with the game's return addresses on the stack.
// (The Simpsons: Road Rage's, with this build's addresses.)
// D3D_BlockOnResource's callers in this build: D3D_DestroyResource and
// Lock2DSurface, by the return address their call leaves, and
// D3DResource_BlockUntilNotBusy's jump (the game's own calls).
constexpr uint32_t kReturnFromDestroy = 0x16D462, kReturnFromLock2D = 0x16E016;
// D3DCOMMON_TYPE (Common bits 16-18) in this XDK (kTypeMask and kTypeSurface above).
constexpr uint32_t kTypeVertexBuffer = 0, kTypeTexture = 0x40000;

bool check_tracking() {
    static const bool on = [] { const char* e = std::getenv("QILIN_CHECK_TRACKING"); return e && *e == '1'; }();
    return on;
}
bool trace_locks() {
    static const bool on = [] { const char* e = std::getenv("QILIN_TRACE_LOCKS"); return e && *e == '1'; }();
    return on;
}

// Interval sets of guest memory, [lo, hi) by lo, kept disjoint.
void ranges_add(std::map<uint32_t, uint32_t>& set, uint32_t lo, uint32_t hi) {
    auto it = set.upper_bound(lo);
    if (it != set.begin() && std::prev(it)->second >= lo) --it;
    while (it != set.end() && it->first <= hi) {
        lo = std::min(lo, it->first), hi = std::max(hi, it->second);
        it = set.erase(it);
    }
    set.emplace(lo, hi);
}
void ranges_remove(std::map<uint32_t, uint32_t>& set, uint32_t lo, uint32_t hi) {
    auto it = set.upper_bound(lo);
    if (it != set.begin()) --it;
    while (it != set.end() && it->first < hi) {
        const uint32_t a = it->first, b = it->second;
        if (b <= lo) {
            ++it;
            continue;
        }
        it = set.erase(it);
        if (a < lo) set.emplace(a, lo);
        if (b > hi) it = std::next(set.emplace(hi, b).first);
    }
}
bool ranges_overlap(const std::map<uint32_t, uint32_t>& set, uint32_t lo, uint32_t hi) {
    if (set.empty()) return false;
    auto it = set.upper_bound(lo);
    if (it != set.end() && it->first < hi) return true;
    return it != set.begin() && std::prev(it)->second > lo;
}

uint64_t track_changed_pages(Device::Tracking& t, uint32_t lo, uint64_t bytes) {
    const uint32_t gen = t.paged = ++t.gen;
    const uint64_t hi = std::min<uint64_t>(uint64_t(lo) + bytes, uint64_t(t.page_gen.size()) << kTrackPageBits);
    if (lo < hi)
        for (uint64_t p = lo >> kTrackPageBits; p <= (hi - 1) >> kTrackPageBits; ++p) t.page_gen[size_t(p)] = gen;
    return hi;
}

// Guest memory [lo, lo + bytes) written, or about to be, by the CPU.
// `freed`: a destroy, after which anything may write it; `foreign`: by a
// thread that doesn't draw, whose writes may come at any time.
void track_write(Device& d, uint32_t lo, uint64_t bytes, bool freed, bool foreign) {
    Device::Tracking& t = d.track;
    lo &= 0x0FFFFFFFu;  // contiguous aliases (0x8…, 0xF…) share the same physical pages
    const uint64_t hi = track_changed_pages(t, lo, bytes);
    if (lo >= hi) return;
    // (A destroy ends another thread's writes too: they were to the resource
    // that's gone. Without that, memory a loading thread once locked was
    // compared every frame for the rest of the session.)
    if (freed) ranges_remove(t.foreign, lo, uint32_t(hi)), ranges_add(t.freed, lo, uint32_t(hi));
    else if (foreign) ranges_add(t.foreign, lo, uint32_t(hi));
    else ranges_remove(t.freed, lo, uint32_t(hi));  // a resource there again, locked
}
void track_everything(Device& d) { d.track.everything = d.track.paged = ++d.track.gen; }

// How a resource's memory stands against its last comparison (`seen`, a
// generation; 0 for none): unchanged, to compare, or to compare once a
// frame (the old way, where the tracking can't vouch for it).
enum class Since { Same, Compare, EachFrame };
Since texture_since(const Device& d, uint32_t lo, uint64_t bytes, uint32_t seen) {
    const Device::Tracking& t = d.track;
    if (!t.exact) return Since::EachFrame;
    // Nothing paged since (the open ranges change only with pages): as it was.
    if (seen && seen >= t.paged) return Since::Same;
    lo &= 0x0FFFFFFFu;
    const uint64_t hi = std::min<uint64_t>(uint64_t(lo) + bytes, uint64_t(t.page_gen.size()) << kTrackPageBits);
    if (lo >= hi || ranges_overlap(t.freed, lo, uint32_t(hi)) || ranges_overlap(t.foreign, lo, uint32_t(hi))) return Since::EachFrame;
    if (!seen || t.everything > seen) return Since::Compare;
    for (uint64_t p = lo >> kTrackPageBits; p <= (hi - 1) >> kTrackPageBits; ++p)
        if (t.page_gen[size_t(p)] > seen) return Since::Compare;
    return Since::Same;
}
Since buffer_since(const Device& d, const Device::TrackedBuffer& b, uint32_t seen) {
    const Device::Tracking& t = d.track;
    if (!t.exact || b.freed || b.foreign) return Since::EachFrame;
    if (!seen || t.everything > seen) return Since::Compare;
    return b.gen > seen ? Since::Compare : Since::Same;
}
// Whether a surface's memory is hashed again: not while the tracking vouches
// for it, whatever else was locked since (every lock of anything had each
// drawn surface hashed again at its next use: a scene drawn into a texture
// between the locks of its moving meshes was hashed whole after each); where
// it can't, once a frame and after every lock.
bool surface_compared(const Device& d, Since s, uint32_t checked_swap, uint32_t checked_epoch) {
    return s == Since::Compare || (s == Since::EachFrame && (checked_swap != d.swaps || checked_epoch != d.memory_epoch));
}
// The generation a comparison made now vouches for (0 where the tracking doesn't).
uint32_t seen_now(const Device& d, Since s) { return s == Since::EachFrame ? 0 : d.track.gen; }

[[noreturn]] void tracking_missed(const Device& d, const char* what, uint32_t at) {
    unmodelled("QILIN_CHECK_TRACKING",
               strf("%s at %08X changed by swap %u with no lock, destroy or copy seen since it was last compared", what, at, d.swaps));
}

// The game's return addresses on the guest stack (its code section's), for QILIN_TRACE_LOCKS.
std::string stack_trail(const rt::Context& c) {
    std::string out;
    int n = 0;
    for (uint32_t a = c.esp; a < c.esp + 0x600 && n < 8; a += 4) {
        const uint32_t v = ld(c, a);
        if (v >= 0x11000 && v < 0x166F98) out += strf(" %X", v), ++n;
    }
    return out;
}

// A lock or destroy of a resource (D3D_BlockOnResource, the vertex buffer
// lock, D3DResource_Register) as a write event over its memory.
void track_resource(rt::Context& c, Device& d, uint32_t resource, bool destroy, const char* what = nullptr) {
    Device::Tracking& t = d.track;
    const bool foreign = c.fs_base != t.draw_thread;
    const uint32_t common = ld(c, resource), type = common & kTypeMask, data = ld(c, resource + 4);
    uint64_t bytes = 0;
    if (type == kTypeVertexBuffer) {
        Device::TrackedBuffer& b = t.buffers[data];
        b.gen = ++t.gen;
        if (destroy) b.freed = true, b.foreign = false;
        else if (foreign) b.foreign = true;
        else b.freed = false;
    } else if (type == kTypeTexture || type == kTypeSurface) {
        gfx::TextureShape shape;
        std::string why;
        if (gfx::texture_shape(ld(c, resource + 12), ld(c, resource + 16), &shape, &why)) {
            bytes = shape.bytes;
            track_write(d, data, bytes, destroy, foreign);
        } else {
            track_everything(d);
        }
    }
    // Index buffers and push buffers aren't kept (indices are read at each
    // draw), nor palettes (a palettized texture's key has its entries).
    if (trace_locks())
        std::fprintf(stderr, "qilin: lock %u %s thread=%08X res=%08X common=%08X data=%08X bytes=%llu%s\n", d.swaps,
                     what ? what : destroy ? "destroy" : "lock", c.fs_base, resource, common, data, static_cast<unsigned long long>(bytes),
                     stack_trail(c).c_str());
}

// VOID D3D_BlockOnResource(D3DResource*): waits until the GPU is done with
// the resource, before the CPU writes it. The renderer copies what it draws
// from guest memory when it draws, so the GPU never holds guest memory.
// A frame buffer is the exception: the CPU locks it to read or write
// pixels (the disc-error screen draws its message into the front buffer),
// so its image is copied into guest memory first (cpu_frame_to_guest).
void cpu_frame_to_guest(rt::Context& c, Device& d, uint32_t index);
void sweep_vertex_runs(Device& d, uint32_t idle);
void sweep_textures(Device& d);
void give_memory_back(Device& d);
void flush_cpu_frames(rt::Context& c, Device& d);
void hand_back_target(rt::Context& c, Device& d, uint32_t data);
Device::TargetTexture& texture_target(rt::Context& c, Device& d, uint32_t data, uint32_t w, uint32_t h, uint32_t fmt, uint32_t pitch);

// D3D_DestroyResource calls it before freeing the memory; any other caller
// is a lock, or the game about to write the resource.
void block_on_resource(rt::Context& c) {
    if (g_device) ++g_device->memory_epoch;
    // A texture the GPU drew or copied into: its texels come back to guest
    // memory before the CPU touches them (a lock or a destroy reaches here).
    if (g_device) hand_back_target(c, *g_device, ld(c, arg(c, 0) + 4));
    if (g_device)
        for (uint32_t i = 0; i < g_device->frame_buffers.size(); ++i)
            if (g_device->frame_buffers[i] == arg(c, 0)) {
                // Locked again with no draw between: what the CPU wrote since
                // the last lock is newer than the image, and goes into it
                // first (the image from before the writes was copied over them).
                if (!g_device->cpu_frames.empty()) flush_cpu_frames(c, *g_device);
                cpu_frame_to_guest(c, *g_device, i);
            }
    if (g_device) {
        const uint32_t from = ld(c, c.esp);
        if (from != kReturnFromDestroy && from != kReturnFromLock2D && trace_locks())
            std::fprintf(stderr, "qilin: D3D_BlockOnResource from %08X\n", from);
        track_resource(c, *g_device, arg(c, 0), from == kReturnFromDestroy);
    }
    ret(c, c.eax, 4);
}

// BYTE* D3DVertexBuffer_Lock2(D3DVertexBuffer*, DWORD Flags): the data's
// address in the contiguous-memory window, as the original returns it. (The
// original also puts a wait for the GPU in the command buffer; see BlockOnResource.)
void vertex_buffer_lock2(rt::Context& c) {
    if (g_device) ++g_device->memory_epoch, track_resource(c, *g_device, arg(c, 0), false);  // its vertices may change
    ret(c, ld(c, arg(c, 0) + 4) | rt::kRamCachedAlias, 8);
}

// BYTE* D3DPalette_Lock2(D3DPalette*, DWORD Flags): the entries' address in
// the contiguous-memory window, as the original (0x16D810) returns it; it
// waits for the GPU first unless the flags say not to (0xA0), which the
// runtime has no need of: draws read the palette as they're recorded.
void palette_lock2(rt::Context& c) {
    if (g_device) ++g_device->memory_epoch;
    ret(c, ld(c, arg(c, 0) + 4) | rt::kRamCachedAlias, 8);
}

// VOID D3DDevice_SetPalette(DWORD Stage, D3DPalette*): as the original
// (0x168350): the stage's palette at the device's +0xF88, the old one
// given the device's fence as its last use and its internal reference
// dropped (destroyed by D3D_DestroyResource, lifted, when nothing holds
// it), the new one given one. The GPU's palette method is the draws'.
void set_palette(rt::Context& c) {
    const uint32_t stage = arg(c, 0), pal = arg(c, 1), slot = g_device_storage + 0xF88 + 4 * stage;
    if (stage > 3) unmodelled("D3DDevice_SetPalette", strf("stage %u", stage));
    if (const uint32_t old = ld(c, slot)) {
        st(c, old + 8, ld(c, g_device_storage + kDevFence));
        const uint32_t common = ld(c, old) - kIntRef1;
        st(c, old, common);
        if (!(common & 0x78FFFFu)) host::call_guest(c, 0x16D440, {old});
    }
    st(c, slot, pal);
    if (pal) st(c, pal, ld(c, pal) + kIntRef1);
    ret(c, c.eax, 8);
}

// ULONG D3DResource_Release(D3DResource*): as the original. A surface's
// parent texture is released with it, and a resource the device still holds
// (internal references) stays. One with neither is destroyed by D3D's own
// D3D_DestroyResource (lifted), which frees it to the game's allocator.
uint32_t release(rt::Context& c, uint32_t r) {
    const uint32_t common = ld(c, r);
    if ((common & kRefMask) == 0) unmodelled("D3DResource_Release", strf("releasing %08X, which has no references", r));
    if ((common & kRefMask) == 1) {
        // The last reference: a surface of a texture releases its texture,
        // and a resource the device no longer holds either is destroyed.
        if ((common & kTypeMask) == kTypeSurface && ld(c, r + 20)) release(c, ld(c, r + 20));
        if (!(ld(c, r) & kIntRefMask)) {
            host::call_guest(c, 0x16D440, {r});  // D3D_DestroyResource, lifted
            return 0;
        }
    }
    const uint32_t now = ld(c, r) - 1;
    st(c, r, now);
    return now & kRefMask;
}

void resource_release(rt::Context& c) {
    const uint32_t refs = release(c, arg(c, 0));
    ret(c, refs, 4);
}

// VOID D3DResource_Register(D3DResource*, PVOID pBase): a resource loaded
// from a file (an XPR bundle) has its data offset made an address. As the
// original: Data += pBase, masked to a physical address except for push buffers.
void resource_register(rt::Context& c) {
    const uint32_t r = arg(c, 0);
    uint32_t data = ld(c, r + 4) + arg(c, 1);
    if ((ld(c, r) & kTypeMask) != kTypePushBuffer) data &= 0x0FFFFFFF;
    st(c, r + 4, data);
    // New contents there (the bundle was read into the memory first): a write event.
    if (g_device) ++g_device->memory_epoch, track_resource(c, *g_device, r, false, "register");
    ret(c, c.eax, 8);
}

// ULONG D3DDevice_Release(): as the original (0x173EF0), the device's count
// down by one, returning it; the last reference tears the device down
// (frees its resources, zeroes it), which the game does only when it
// shuts down, and stops the runtime here.
void device_release(rt::Context& c) {
    device("D3DDevice_Release");
    const uint32_t refs = ld(c, g_device_storage + kDevRefs);
    if (refs <= 1) unmodelled("D3DDevice_Release", "releasing the device's last reference (tearing it down)");
    st(c, g_device_storage + kDevRefs, refs - 1);
    ret(c, refs - 1, 0);
}

// BOOL D3DResource_IsBusy(D3DResource*): as the original (0x175AD0), busy
// while the device holds it (an internal reference on it, or for a surface
// on its texture); else the GPU is done with it (draws copy what they
// read, so it never runs behind the CPU here), and its lock fence is cleared.
void resource_is_busy(rt::Context& c) {
    uint32_t r = arg(c, 0);
    auto held = [&](uint32_t x) { return (ld(c, x) & kIntRefMask) != 0; };
    if ((ld(c, r) & kTypeMask) == kTypeSurface && ld(c, r + 20)) {
        if (held(r) || held(ld(c, r + 20))) return ret(c, 1, 4);
        r = ld(c, r + 20);
    }
    if (held(r)) return ret(c, 1, 4);
    st(c, r + 8, 0);
    ret(c, 0, 4);
}

// VOID D3DDevice_SetVerticalBlankCallback(D3DVBLANKCALLBACK)
void set_vertical_blank_callback(rt::Context& c) {
    device("D3DDevice_SetVerticalBlankCallback").vblank_callback = arg(c, 0);
    ret(c, c.eax, 4);
}

// VOID D3DDevice_SetGammaRamp(DWORD Flags, CONST D3DGAMMARAMP*): the
// display's ramp, 256 entries per channel (red, green, blue, a byte each).
// It applies to what's shown from the next frame (or at once with
// D3DSGR_IMMEDIATE, the same thing here): frames written with --dump-frames
// go through it.
void set_gamma_ramp(rt::Context& c) {
    Device& d = device("D3DDevice_SetGammaRamp");
    const uint32_t ramp = arg(c, 1);
    for (uint32_t k = 0; k < 3; ++k)
        for (uint32_t i = 0; i < 256; ++i) d.gamma[k][i] = rt::ld8(mem(c), ramp + k * 256 + i, 0);
    d.renderer->set_gamma_ramp(d.gamma);  // the window shows frames through it too
    ret(c, c.eax, 8);
}

// VOID D3DDevice_BlockUntilIdle(): waits for the GPU.
void block_until_idle(rt::Context& c) {
    device("D3DDevice_BlockUntilIdle").renderer->flush();
    ret(c, c.eax, 0);
}

// HRESULT D3DDevice_Clear(DWORD Count, CONST D3DRECT*, DWORD Flags, D3DCOLOR,
//     float Z, DWORD Stencil): the render target and depth buffer within the
//     viewport, as the original (0x16E5E0) clears them: each rectangle given
//     (D3DRECT: x1, y1, x2, y2) clipped to the viewport, or with none, the
//     viewport itself; with no depth buffer (+0x19F8 null), only the colour,
//     and nothing at all if that leaves no flags. The game packs its characters' shadows into tiles of
//     one 256×256 texture and clears each tile through its viewport.
std::pair<uint32_t, uint32_t> apply_target(rt::Context& c, Device& d, const char* fn);
void hand_back_target(rt::Context& c, Device& d, uint32_t data);
bool trace_draws(const Device& d) {
    static const std::pair<uint32_t, uint32_t> range = [] {
        const char* e = std::getenv("QILIN_TRACE_DRAWS");
        if (!e || !*e) return std::pair<uint32_t, uint32_t>{1, 0};
        char* end = nullptr;
        const uint32_t a = uint32_t(std::strtoul(e, &end, 10));
        return std::pair<uint32_t, uint32_t>{a, *end == ',' ? uint32_t(std::strtoul(end + 1, nullptr, 10)) : a};
    }();
    return gfx::capture::active() || (d.swaps >= range.first && d.swaps <= range.second);
}

// QILIN_TRACE_MATCH=a|b: only the lines with one of them in.
bool trace_wanted(const std::string& line) {
    static const char* match = std::getenv("QILIN_TRACE_MATCH");
    if (!match) return true;
    for (std::string_view m = match; !m.empty();) {
        const size_t bar = m.find('|');
        if (line.find(m.substr(0, bar)) != std::string::npos) return true;
        m = bar == std::string_view::npos ? std::string_view() : m.substr(bar + 1);
    }
    return false;
}
void trace_line(const std::string& line) {
    if (gfx::capture::line(line)) return;  // a capture's (F9), into its trace
    if (trace_wanted(line)) std::fputs(line.c_str(), stderr), g_trace_matched = true;
}

bool g_capture_wanted = false;  // a test run asks for a capture

// A test run (GBTGhoulies' 0.44, as The Simpsons: Road Rage has it): if the
// data folder has selftest.txt when the game starts, its lines are played,
// each "SECONDS what": `key NAME [held SECONDS]` holds a key (SDL's name, as
// in the settings file; a quarter of a second unless said), `capture` is
// F9, `quit` ends the run. Seconds count from the first frame, on the
// runtime's clock (with --virtual-time the same steps every run), leaving
// out the frames a capture spans (each takes far longer than the game's
// step). The file is renamed selftest.ran first, so it runs once. It lets a
// build be tried on a player's machine, on their GPU, without them playing
// it: the log and the captures say what happened; and with QILIN_PROFILE it
// is the benchmark the sister projects measure with.
struct TestStep {
    double at = 0;
    enum What : uint8_t { Down, Up, Capture, Quit } what = Down;
    std::string key;
};
void test_run(Device& d) {
    static std::vector<TestStep> steps;
    static size_t next = 0;
    static const auto began = host::clock::now();
    static const bool loaded = [&] {
        if (d.config.settings_folder.empty()) return false;  // no data folder (a test program): not the working directory's
        const std::filesystem::path file = qilin::native_path(d.config.settings_folder) / "selftest.txt";
        std::ifstream in(file);
        if (!in) return false;
        for (std::string line; std::getline(in, line);) {
            std::istringstream words(line);
            TestStep s;
            std::string what;
            if (!(words >> s.at >> what)) continue;
            if (what == "key") {
                double held = 0.25;
                std::string name, more;
                if (!(words >> name)) continue;
                // A name of two words ("Keypad 4", "Left Shift"), then perhaps the time held.
                while (words >> more) {
                    if (more == "held") words >> held;
                    else name += " " + more;
                }
                steps.push_back({s.at, TestStep::Down, name});
                steps.push_back({s.at + held, TestStep::Up, name});
            } else if (what == "capture") {
                steps.push_back({s.at, TestStep::Capture, {}});
            } else if (what == "quit") {
                steps.push_back({s.at, TestStep::Quit, {}});
            }
        }
        in.close();
        std::ranges::stable_sort(steps, {}, &TestStep::at);
        std::error_code ec;
        std::filesystem::rename(file, std::filesystem::path(file).replace_extension(".ran"), ec);
        std::printf("qilin_run: a test run from %s: %zu steps\n", qilin::utf8_path(file).c_str(), steps.size());
        std::fflush(stdout);
        return true;
    }();
    if (!loaded) return;
    // The script's clock stands still through a capture: a captured frame
    // takes from hundreds of milliseconds to seconds, and on the wall clock
    // the steps after it would land while the game had barely moved.
    static auto last = began;
    static double now = 0;
    const auto tick = host::clock::now();
    if (!gfx::capture::active()) now += std::chrono::duration<double>(tick - last).count();
    last = tick;
    for (; next < steps.size() && steps[next].at <= now; ++next) {
        const TestStep& s = steps[next];
        switch (s.what) {
            case TestStep::Down:
            case TestStep::Up:
                if (!platform::hold_key(s.key, s.what == TestStep::Down))
                    std::printf("qilin_run: the test run names a key SDL doesn't know: %s\n", s.key.c_str());
                break;
            case TestStep::Capture: g_capture_wanted = true; break;
            case TestStep::Quit:
                std::fflush(stderr);
                std::printf("qilin_run: the test run ended after %u frames\n", d.swaps);
                std::fflush(stdout);
                stop_run(d);
                break;
        }
    }
}

// F9 (the settings menu takes it): a capture of the next frames, begun at
// the Swap after it and ended kFrames later (gfx/capture.hpp), the menu
// showing where it went. As The Simpsons: Road Rage has it (from
// GBTGhoulies); here the capture also takes the settings file as it is at
// F9 and the program's output so far (run.log, run-errors.log).
void capture_step(Device& d) {
    if (std::optional<std::string> done = gfx::capture::end_if_done(d.swaps)) {
        if (d.menu) d.menu->banner(*done);
        d.frame_began = {};  // its frames aren't long frames
        return;
    }
    // QILIN_CAPTURE=N: a capture as F9 makes one, from swap N (headless test runs, which have no menu).
    static const uint32_t scripted = [] {
        const char* e = std::getenv("QILIN_CAPTURE");
        return e && *e ? uint32_t(std::strtoul(e, nullptr, 10)) : 0u;
    }();
    const bool test_asked = std::exchange(g_capture_wanted, false) && !gfx::capture::active();
    const bool asked = (d.menu && d.menu->take_capture()) || (scripted && d.swaps == scripted) || test_asked;
    if (gfx::capture::active() || !asked) return;
    const platform::Settings* s = d.config.settings;
    const std::string header =
        strf("BarbieWildHorseRescue--QilinRecomp on %s; render scale %ux%u, aspect %u:%u, frame rate setting %d, vsync %d, smaa %d, fsr %d; "
             "draws numbered %u to %u, each shown in the frame numbered one more\n",
             d.renderer->device_name().c_str(), d.renderer->resolution_scale_x(), d.renderer->resolution_scale_y(), s ? s->aspect_w : 0u,
             s ? s->aspect_h : 0u, s ? int(s->frame_rate) : -1, s ? int(s->vsync) : -1, s ? int(s->smaa) : -1, s ? int(s->fsr) : -1, d.swaps,
             d.swaps + gfx::capture::kFrames - 1);
    const std::filesystem::path folder = qilin::native_path(d.config.settings_folder);
    if (gfx::capture::begin(folder, d.swaps, header, true)) {
        const std::filesystem::path ini = platform::settings_file(folder);
        std::error_code ec;
        std::filesystem::copy_file(ini, gfx::capture::dir() / ini.filename(), ec);  // the settings as they are (none yet: nothing)
    }
}

// Vulkan's attachment clears write all four channels: a partial clear is a
// triangle drawn over each rectangle through the channels' write mask (The
// Simpsons: Road Rage's).
void clear_color_channels(gfx::Renderer& renderer, std::span<const gfx::Rect> rects, uint8_t mask, const float rgba[4]) {
    static const auto vertex = [] {
        gfx::spv::Builder shader(gfx::spv::Stage::Vertex);
        const auto vec4 = shader.t_vec(4);
        const auto position = shader.input(vec4, 0), color = shader.input(vec4, 1);
        const auto dst = shader.builtin_var(gfx::spv::Storage::Output, vec4, gfx::spv::builtin::Position);
        const auto varying = shader.output(vec4, 0);
        shader.store(dst, shader.load(vec4, position));
        shader.store(varying, shader.load(vec4, color));
        return shader.finish({position, color, dst, varying});
    }();
    static const auto fragment = [] {
        gfx::spv::Builder shader(gfx::spv::Stage::Fragment);
        const auto vec4 = shader.t_vec(4);
        const auto color = shader.input(vec4, 0), dst = shader.output(vec4, 0);
        shader.store(dst, shader.load(vec4, color));
        return shader.finish({color, dst});
    }();
    static constexpr float triangle[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    static constexpr float vs_uniforms[gfx::nv2a::kVsUniformVec4s * 4]{};
    static constexpr float fs_uniforms[gfx::nv2a::kFsUniformVec4s * 4]{};
    gfx::DrawCmd cmd;
    cmd.vs_key = 0x436C6561725F5653ull;  // "Clear_VS"
    cmd.fs_key = 0x436C6561725F4653ull;  // "Clear_FS"
    cmd.vs_code = &vertex;
    cmd.fs_code = &fragment;
    cmd.vs_uniforms = vs_uniforms;
    cmd.fs_uniforms = fs_uniforms;
    cmd.inputs = 3;
    cmd.constant_inputs = 2;
    cmd.attributes[0] = triangle;
    cmd.attributes[1] = rgba;
    cmd.vertex_count = 3;
    cmd.write_mask = mask;
    for (const gfx::Rect& rect : rects) {
        cmd.scissor = rect;
        renderer.draw(cmd);
    }
}

void clear(rt::Context& c) {
    Device& d = device("D3DDevice_Clear");
    const uint32_t count = arg(c, 0), rects = arg(c, 1), color = arg(c, 3), stencil = arg(c, 5);
    uint32_t flags = arg(c, 2);
    const uint32_t zbits = arg(c, 4);
    float z;
    std::memcpy(&z, &zbits, 4);
    if (flags & ~(kClearTarget | kClearZBuffer | kClearStencil)) unmodelled("D3DDevice_Clear", strf("flags %#x", flags));
    if (!ld(c, g_device_storage + kDevDepth)) flags &= ~(kClearZBuffer | kClearStencil);
    if (!flags) {
        ret(c, 0, 24);
        return;
    }
    const int32_t vx1 = int32_t(ld(c, g_device_storage + kDevViewport)), vy1 = int32_t(ld(c, g_device_storage + kDevViewport + 4));
    const int32_t vx2 = vx1 + int32_t(ld(c, g_device_storage + kDevViewport + 8)), vy2 = vy1 + int32_t(ld(c, g_device_storage + kDevViewport + 12));
    std::vector<gfx::Rect> list;
    const uint32_t n = rects && count ? count : 1;
    for (uint32_t i = 0; i < n; ++i) {
        int32_t x1 = vx1, y1 = vy1, x2 = vx2, y2 = vy2;
        if (rects && count) {
            x1 = std::max(vx1, int32_t(ld(c, rects + 16 * i))), y1 = std::max(vy1, int32_t(ld(c, rects + 16 * i + 4)));
            x2 = std::min(vx2, int32_t(ld(c, rects + 16 * i + 8))), y2 = std::min(vy2, int32_t(ld(c, rects + 16 * i + 12)));
        }
        if (x2 > x1 && y2 > y1) list.push_back({x1, y1, uint32_t(x2 - x1), uint32_t(y2 - y1)});
    }
    if (list.empty()) {  // nothing inside the viewport: nothing to do
        ret(c, 0, 24);
        return;
    }
    uint32_t f = 0;
    // D3DCLEAR_TARGET's bits are the channels, R (0x10), G, B, A (0x80): the write mask's order.
    const uint8_t mask = uint8_t((flags & kClearTarget) >> 4);
    if (mask == 0xF) f |= gfx::kClearColor;
    if (flags & kClearZBuffer) f |= gfx::kClearDepth;
    if (flags & kClearStencil) f |= gfx::kClearStencil;
    const float rgba[4] = {float((color >> 16) & 0xFF) / 255.0f, float((color >> 8) & 0xFF) / 255.0f, float(color & 0xFF) / 255.0f,
                           float(color >> 24) / 255.0f};
    apply_target(c, d, "D3DDevice_Clear");
    if (trace_draws(d))
        trace_line(strf("clear %u rt=%08X flags=%x color=%08X z=%g s=%u rects=%zu first=%d,%d %ux%u\n", d.swaps,
                     ld(c, ld(c, g_device_storage + kDevRenderTarget) + 4), flags, color, double(z), stencil & 0xFF, list.size(), list[0].x, list[0].y,
                     list[0].w, list[0].h));
    if (f) d.renderer->clear(list.data(), uint32_t(list.size()), f, rgba, z, stencil & 0xFF);
    if (mask && mask != 0xF) clear_color_channels(*d.renderer, list, mask, rgba);
    if ((flags & kClearTarget) && !d.targets.empty()) {
        const uint32_t surface = ld(c, g_device_storage + kDevRenderTarget);
        if (auto target = d.targets.find(ld(c, surface + 4)); target != d.targets.end()) target->second.guest_current = false;
    }
    ret(c, 0, 24);
}

// The volume as set, or none while another window has the focus with
// mute_unfocused on (followed at each Swap: mute_follows_focus).
void apply_volume(Device& d, const platform::Settings& s) {
    d.muted = s.mute_unfocused && d.config.window && d.config.input && !d.config.input->focused();
    set_output_volume(d.muted || s.muted ? 0.0f : float(s.volume) / 100.0f);
}
void mute_follows_focus(Device& d) {
    const platform::Settings* s = d.config.settings;
    if (s && d.config.window && d.config.input && (s->mute_unfocused || d.muted) && d.muted == d.config.input->focused()) apply_volume(d, *s);
}

// The settings in effect: the picture and texture filtering, the volume,
// the keyboard's keys, the controller's buttons and rumble (the settings menu calls it as they change).
void apply_settings(Device& d, const platform::Settings& s) {
    gfx::Picture& p = d.picture;
    p.scaling = gfx::Picture::Scaling(uint8_t(s.scaling));
    p.smooth = s.smooth;
    p.fsr = s.fsr;
    p.sharpness = float(s.sharpness) / 100.0f;
    p.smaa = s.smaa;
    p.fsr3 = s.fsr3 != platform::Settings::Fsr3::Off;
    p.fsr3_ratio = platform::fsr3_ratio(s.fsr3);
    p.fsr3_fg = p.fsr3 && s.fsr3_fg;
    p.look = gfx::Picture::Look(uint8_t(s.look));
    p.scanlines = float(s.scanlines) / 100.0f;
    p.mask = float(s.mask) / 100.0f;
    p.brightness = float(s.brightness) / 100.0f, p.contrast = float(s.contrast) / 100.0f, p.gamma = float(s.gamma) / 100.0f;
    p.saturation = float(s.saturation) / 100.0f;
    p.colour_aid = gfx::Picture::ColourAid(uint8_t(s.colour_aid));
    p.vsync = s.vsync;
    p.low_latency = s.low_latency;
    // Virtual time paces frames by the console's vblanks, unless the run
    // gives a display rate (--refresh): then by the setting at that rate.
    d.frame_rate = host::clock::is_virtual() && !(d.config.refresh_hz > 0) ? platform::Settings::FrameRate::Original : s.frame_rate;
    if (d.saves_power) d.frame_rate = platform::Settings::saving_rate(d.frame_rate, s.frame_limit), p.fsr3_fg = false;
    platform::ask_picture_rate(platform::Settings::picture_rate(d.frame_rate, s.frame_limit, p.fsr3_fg));
    {
        using Rate = platform::Settings::FrameRate;
        g_game_frame_limit.store(d.frame_rate == Rate::Original || d.frame_rate == Rate::Sixty ? 60.0f : 1000.0f, std::memory_order_relaxed);
    }
    d.frame_limit = s.frame_limit;
    if (d.config.window)
        d.config.window->request_even_refresh(s.match_refresh && s.vsync && !host::clock::is_virtual() &&
                                              (d.frame_rate == platform::Settings::FrameRate::Original || d.frame_rate == platform::Settings::FrameRate::Sixty));
    p.aspect = d.aspect ? d.aspect : 16.0f / 9.0f;  // a new shape comes with the game's next frame (update_aspect)
    show_picture(d);
    d.renderer->set_anisotropy(s.anisotropy);
    // Texture packs: textures/load and textures/dump in the data folder (none
    // without one: a test program), taken up at the next frame's end.
    if (!d.config.settings_folder.empty()) {
        const std::filesystem::path textures = qilin::native_path(d.config.settings_folder) / "textures";
        d.packs.configure(s.texture_packs ? textures / "load" : std::filesystem::path{}, s.dump_textures ? textures / "dump" : std::filesystem::path{});
    }
    apply_volume(d, s);
    set_night_mode(s.night_mode);
    set_output_sides(s.mono, (float(s.balance) - 50.0f) / 50.0f);
    set_audio_latency(s.sound_latency);
    // The sound's device and layout as the menu changes them: they took
    // effect only at the next start. The first call only notes them: the
    // runtime has opened the sound by then, with --audio-channels where it
    // was given.
    if (const auto was = std::exchange(d.sound, Device::Sound{s.channels, s.sound_device})) {
        if (was->channels != s.channels) host::set_audio_channels(s.channels);
        if (was->device != s.sound_device) host::set_audio_device(s.sound_device);
    }
    if (platform::Input* in = d.config.input) {
        in->set_keys(s.keys);
        in->set_pad(s.pad);
        in->set_rumble(s.rumble);
        in->set_phone_rumble(s.phone_rumble);
        in->set_rumble_strength(s.rumble_strength);
        in->set_stick_deadzone(s.stick_deadzone);
        in->set_stick_sensitivity(s.stick_sensitivity);
        in->set_trigger_deadzone(s.trigger_deadzone);
        in->set_keyboard_steering(s.keyboard_steering);
        in->set_tilt_steering(s.tilt_steering);
        in->set_second_keys(s.second_keys);
        in->set_face_letters(s.face_letters);
        in->set_latch(s.stays_down);
        in->set_keyboard_port(s.keyboard_player - 1);
    }
}

// The shape the settings ask for (auto: the screen the window is on, looked
// at every 64 frames, so moving the window to another screen follows it),
// given to the game between frames: the frame it draws next is the first
// at the new shape, and is shown at it.
//
// The render resolution with it (auto: the size the picture is shown at,
// looked at as often), the renderer's images made again at it when it changes.
void update_aspect(rt::Context& c, Device& d, bool settings_changed) {
    const platform::Settings* s = d.config.settings;
    const bool rescaled = d.renderer->resolution_scale_x() != d.scale_x || d.renderer->resolution_scale_y() != d.scale_y;
    if (!s || (!settings_changed && !rescaled && !d.scale_wanted && d.aspect && d.swaps % 64)) return;
    const float screen = d.config.window ? d.config.window->screen_aspect() : 0.0f;
    if (settings_changed) set_game_draw_distance(mem(c), s->draw_distance, true), set_field_of_view(mem(c), s->field_of_view, true);
    const float aspect = game_aspect_ratio(platform::aspect_ratio(*s, screen));
    if (aspect != d.aspect) {
        set_game_aspect(mem(c), aspect, true);
        d.aspect = aspect;
        d.picture.aspect = aspect;
        show_picture(d);
    }
    uint32_t shown = 480;
    if (d.config.window) {
        uint32_t ww = 0, wh = 0;
        d.config.window->pixel_size(&ww, &wh);
        // (Stretched, the picture fills the window's height whatever its
        // width: auto resolution took it for a letterboxed one, and drew it
        // at fewer lines than it's shown at.)
        if (ww && wh) shown = s->scaling == platform::Settings::Scaling::Stretch ? wh : std::min(wh, uint32_t(float(ww) / aspect));
    }
    uint32_t sx = 1, sy = 1;
    platform::resolution_scale(*s, aspect, shown, &sx, &sy);
    const uint32_t from = !s->resolution && s->ease_resolution ? sy : 0;
    if (from != std::exchange(d.eased_from, from)) d.ease.restart();
    if (const uint32_t steps = std::min(d.ease.steps(), sy - 1); from && steps) {
        platform::Settings lower = *s;
        lower.resolution = sy - steps;
        platform::resolution_scale(lower, aspect, shown, &sx, &sy);
    }
    if (std::exchange(d.scale_wanted, false))
        qilin::log_out(d.ease.steps() && sy < d.scale_y ? "qilin_run: the graphics card was the limit for three seconds: the automatic resolution is now %ux%u\n"
                                                        : "qilin_run: a lower resolution didn't help: back to %ux%u\n", 640 * sx, 480 * sy);
    const auto& current = d.renderer->config();
    // More than the graphics card's images or memory hold: refused, or less
    // in use. Not asked for again (each time stopped the render thread) until
    // another is.
    const gfx::Renderer::Refusals refused = d.renderer->refusals();
    const bool settled = refused.scale_x ? sx == refused.scale_x && sy == refused.scale_y : sx == current.scale_x && sy == current.scale_y;
    if (!settled) d.renderer->set_resolution_scale(sx, sy);
    // Changed here, or by the renderer itself since the last look.
    if (current.scale_x == d.scale_x && current.scale_y == d.scale_y) return;
    d.scale_x = current.scale_x, d.scale_y = current.scale_y;
    for (auto& [data, target] : d.targets) target.guest_current = false;
}

// The window's events (the settings menu's first); closing the window, or
// the menu's Quit, stops the runtime.
// Joins the last frame's flat draws that touch or overlap (within a pixel)
// into panels, kept where there are several pieces (see the HUD placement).
void join_flat_panels(Device& d) {
    const auto& f = d.flat_before;
    d.flat_panels.clear();
    if (f.size() < 2 || f.size() > 4096) return;
    std::vector<uint32_t> up(f.size());
    for (uint32_t i = 0; i < up.size(); ++i) up[i] = i;
    auto root = [&](uint32_t i) {
        while (up[i] != i) i = up[i] = up[up[i]];
        return i;
    };
    for (uint32_t i = 0; i < f.size(); ++i)
        for (uint32_t j = i + 1; j < f.size(); ++j)
            if (hud::one_panel(f[i], f[j]))
                up[root(i)] = root(j);
    std::vector<std::array<float, 4>> box(f.size(), {INFINITY, -INFINITY, INFINITY, -INFINITY});
    std::vector<uint32_t> count(f.size());
    for (uint32_t i = 0; i < f.size(); ++i) {
        auto& b = box[root(i)];
        b = {std::min(b[0], f[i][0]), std::max(b[1], f[i][1]), std::min(b[2], f[i][2]), std::max(b[3], f[i][3])};
        ++count[root(i)];
    }
    for (uint32_t i = 0; i < f.size(); ++i)
        if (count[i] >= 4) d.flat_panels.push_back(box[i]);
}

void pump_window(const Device& d) {
    platform::Window* w = d.config.window;
    if (!w || !host::sched::on_main_thread()) return;  // SDL's events belong to the first thread (macOS)
    if (ui::Menu* m = d.menu.get()) w->pump(d.config.input, [m](const SDL_Event& e) { return m->handle(e); });
    else w->pump(d.config.input);
    const bool asked = quit_asked();
    if (g_stop_asked || asked || w->quit_requested() || (d.menu && d.menu->quit_requested())) {
        // The window closed with the menu open: its changes are saved as
        // its own close saves them (they were lost).
        if (d.menu && d.menu->open()) d.menu->close_and_save();
        w->hide();  // (gone at once: what is still to be saved or written follows)
        std::fflush(stderr);
        if (!g_stop_asked)
            std::printf(asked ? "qilin_run: the system asked the game to end, after %u frames\n" : "qilin_run: the window was closed after %u frames\n", d.swaps);
        std::fflush(stdout);
        host::shutdown_player();
        std::exit(0);
    }
}

// A pause in a loop that holds the game still (under the settings menu, or
// on iPadOS parked in the background). The window's events (the menu's keys,
// the window's closing, the app's coming and going) are read by the host's
// first thread (run.cpp's last loop), which needs the guest's processor to do
// it; this game draws from another thread (the title's main thread, which
// XAPI's start-up creates). So the pause is the guest's kind, which hands the
// processor on: a host sleep here would keep it, and the events would never
// be read again (the menu could not be closed, nor the window).
void guest_pause(std::chrono::milliseconds t) { host::sched::sleep_until(host::clock::now() + t); }

#if defined(QILIN_IOS)

// iPadOS allows no GPU work in the background (platform::Window's
// in_background, from SDL's "will enter background" to "did enter
// foreground"). parked_now: whether the app is there, having let what was
// submitted finish the first time it's asked (the renderer's park), and said
// so to the window (whose "did enter background" waits for it).
bool parked_now(Device& d) {
    platform::Window* w = d.config.window;
    if (!w) return false;
    static bool parked = false;
    if (w->in_background()) {
        if (!parked) {
            d.renderer->park(true);
            if (d.menu) d.menu->keep();
            parked = true;
            w->set_parked(true);
        }
        return true;
    }
    if (parked) {
        parked = false;
        d.renderer->park(false);
        w->set_parked(false);
    }
    return false;
}

// At a frame's end (Swap, a movie's frame): in the background the game
// stands still here until the app is in front again, its sound paused and
// the time it was away taken off its clocks (its vblanks, its frame timer,
// the sound's), as the settings menu does. The window's images are made
// again at the next present (the renderer's park).
void park_in_background(Device& d) {
    if (!parked_now(d)) return;
    if (d.config.input) d.config.input->pause_rumble(true);
    const auto paused = host::clock::now();
    pause_audio(true);
    host::game_clock_pause(true);  // the time-stamp counter and KeTickCount
    while (parked_now(d)) {
        pump_window(d);  // (where the drawing thread is the events' own)
        guest_pause(std::chrono::milliseconds(20));
    }
    host::game_clock_pause(false);
    pause_audio(false);
    if (d.config.input) d.config.input->pause_rumble(false);  // what the game had the motors doing
    d.epoch += host::clock::now() - paused;
    d.last_shown = {};
    d.frame_began = {};
    if (d.menu) d.menu->restart_frame_times();
}
#else
// Android (Window::set_away): SDL holds the pumping thread, and so the whole
// game, while the app is in the background, and pauses the sound device; but
// the clocks went on. A game back after a call found the time gone from its
// clocks at once, its sounds played out, and the controller had gone on
// rumbling meanwhile (the window's loss of focus is only read after the
// return). So the time away is taken off, as for the settings menu, which
// may be open: then its own pause covers this one.
void app_away(bool away) {
    if (!g_device) return;
    Device& d = *g_device;
    static bool gone = false, clocks = false;
    static host::clock::Clock::time_point since;
    if (away == std::exchange(gone, away)) return;
    if (away) {
        if (d.menu) d.menu->keep();
        clocks = !host::game_clock_paused();
        if (!clocks) return;
        if (d.config.input) d.config.input->pause_rumble(true);
        since = host::clock::now();
        host::game_clock_pause(true);
        pause_audio(true);
    } else if (clocks) {
        pause_audio(false);
        host::game_clock_pause(false);
        if (d.config.input) d.config.input->pause_rumble(false);
        d.epoch += host::clock::now() - since;
        d.last_shown = {};
        d.frame_began = {};
        if (d.menu) d.menu->restart_frame_times();
    }
}
#endif

// Each frame over 50 ms is logged (stderr, which the player kit keeps in
// run.log), with where its time went: the game's own work up to Swap
// (and, within it, pipelines the GPU's compiler made for its draws and
// textures made or written), and presenting and pacing. A stutter report
// then says which it was. A movie's pictures (the overlay's, a movie's own
// rate of 15 to 30 a second) are logged over 150 ms.
void long_frames(Device& d, std::chrono::steady_clock::time_point present_from, bool movie) {
    const auto now = std::chrono::steady_clock::now();
    const gfx::Renderer::Costs costs = d.renderer->take_costs();
    const double read_ms = double(take_file_read_ns()) / 1e6;
    // The file calls' waits (sched::Contention): for the I/O lock, held by
    // another thread's host read, and for the processor after a host call.
    const sched::Contention waits = sched::take_contention();
    if (d.frame_began != std::chrono::steady_clock::time_point{}) {
        auto ms = [](auto t) { return std::chrono::duration<double, std::milli>(t).count(); };
        const double total = ms(now - d.frame_began);
        // What held the frames back, for the frame rate counter.
        if (d.config.window) {
            using Rate = platform::Settings::FrameRate;
            const double hz = double(d.config.window->refresh_rate());
            double target = d.frame_rate == Rate::Original ? double(kVblankHz) / std::max(d.interval, 1u) : d.frame_rate == Rate::Sixty ? 60.0 : d.picture.vsync || d.frame_rate == Rate::Display ? hz : 0.0;
            if (d.frame_limit && d.frame_rate != Rate::Original && d.frame_rate != Rate::Sixty) target = target > 0 ? std::min(target, double(d.frame_limit)) : double(d.frame_limit);
            const platform::Settings* const s = d.config.settings;
            if (movie || !s || s->resolution || !s->ease_resolution || host::clock::is_virtual()) {
                d.ease.interrupted();
            } else if (d.ease.frame(total, costs.card_wait_ms, d.paced_ms, target, d.scale_y)) {
                d.scale_wanted = true;
            }
            if (movie) d.held_back.restart();
            else d.held_back.frame(total, costs.card_wait_ms, d.paced_ms, target);
        }
        if (total > (movie ? 150 : 50))
            std::fprintf(stderr,
                         "qilin: %sframe %u took %.0f ms: the game %.0f ms (reading and writing files %.1f ms; %u pipelines made for draws, %.0f ms; "
                         "%u textures made or written, %.0f ms), presenting %.0f ms; %llu host calls without the processor, the I/O lock waited for "
                         "%llu times (%.1f ms), the processor %llu times (%.1f ms)\n",
                         movie ? "a movie's picture after " : "", d.swaps, total, ms(present_from - d.frame_began), read_ms, costs.pipelines, costs.pipeline_ms, costs.textures,
                         costs.texture_ms, ms(now - present_from), static_cast<unsigned long long>(waits.released),
                         static_cast<unsigned long long>(waits.lock_waits), double(waits.lock_wait_ns) / 1e6,
                         static_cast<unsigned long long>(waits.processor_waits), double(waits.processor_wait_ns) / 1e6);
        // A capture's frames (the one that opened it too) are the capture's
        // cost, not the game's: the profile (QILIN_PROFILE) keeps them apart.
        static bool capture_was_open = false;
        profiler::frame(total, ms(present_from - d.frame_began), capture_was_open || gfx::capture::active());
        capture_was_open = gfx::capture::active();
    }
    d.frame_began = now;
}

// ------------------------------------------------- the graphics device lost
// Its driver updated or reset under the game, or the card pulled out
// (docs/graphics.md, "A lost device"): the game stands still, here between two
// frames, until there is a renderer again. What the lost one had of the
// game's is made from the console's memory as it's drawn next: its textures
// and vertices (with the copies of those in the graphics card's own memory)
// are forgotten here. What the game drew into textures is gone; those keep
// their places, black, until it draws them again. (GBTGhoulies'.)
void forget_vertex_run(Device& d, Device::VertexRun& r);  // (with stream_from_arena)
void forget_graphics(Device& d) {
    for (auto& [key, r] : d.vertex_runs) forget_vertex_run(d, r);
    d.vertex_runs.clear();
    d.run_index.rebuild(d.vertex_runs);
    for (auto& [key, t] : d.textures)
        if (t.id) d.renderer->destroy_texture(t.id);
    d.textures.clear();
    ++d.textures_dropped;  // (the draws translated with their ids)
    for (auto it = d.targets.begin(); it != d.targets.end();) {
        // One whose texels the memory has too starts from those.
        if (it->second.guest_current) d.renderer->destroy_texture(it->second.texture.id), it = d.targets.erase(it);
        else ++it;
    }
    for (auto& [data, t] : d.depth_targets) t.packed_drawn = ~0ull;
    d.scene.had = false;  // (FSR 3 begins without a frame before)
}
void graphics_anew(Device& d) {
    if (!d.renderer->lost()) return;
    const std::string why = d.renderer->lost_why(), card = d.renderer->device_name();
    std::fprintf(stderr, "qilin: %s\n", why.c_str());
    if (!d.losses.goes_on(std::chrono::steady_clock::now())) {
        std::fprintf(stderr, "qilin: the third time in two minutes: the run ends\n");
        gfx::stop_run(why);
    }
    std::fprintf(stderr, "qilin: the graphics device was lost: the game stands still until there is one again\n");
    // As under the settings menu: the time is taken off the game's clock and the sound's.
    const bool under_menu = d.menu && d.menu->open();  // (they stand still already)
    const auto paused = host::clock::now();
    if (!under_menu) {
        if (d.config.input) d.config.input->pause_rumble(true);
        pause_audio(true);
        host::game_clock_pause(true);
    }
    const auto from = std::chrono::steady_clock::now();
    if (d.menu) d.menu->let_go();
    forget_graphics(d);
    // A driver being installed takes its card away for up to a minute, and
    // another one is there meanwhile: the same one is waited for first.
    constexpr int kSameCard = 10, kTries = 90;
    std::string error;
    int tries = 1;
    while (!d.renderer->renew(tries > kSameCard, &error)) {
        if (tries == 1 || tries == kSameCard) std::fprintf(stderr, "qilin: not yet: %s\n", error.c_str());
        if (++tries > kTries) {
            std::fprintf(stderr, "qilin: no graphics device for %d tries: %s\n", kTries, error.c_str());
            gfx::stop_run(why);
        }
        for (int k = 0; k < 20; ++k) {  // (the window answers meanwhile, and can be closed)
            pump_window(d);
            guest_pause(std::chrono::milliseconds(50));
        }
    }
    const bool another = d.renderer->device_name() != card;
    std::fprintf(stderr, "qilin: drawing goes on with %s after %.1f s (tries: %d)\n", d.renderer->device_name().c_str(),
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(), tries);
    // What another card takes may differ, and what was set meanwhile.
    if (d.config.settings) apply_settings(d, *d.config.settings);
    // Told once a whole frame is there again to show it over.
    d.card_back = another ? Device::CardBack::Another : Device::CardBack::Same, d.card_back_from = d.frames_shown + 2;
    if (!under_menu) {
        host::game_clock_pause(false);
        pause_audio(false);
        if (d.config.input) d.config.input->pause_rumble(false);
        d.epoch += host::clock::now() - paused;
        d.last_shown = {}, d.frame_began = {};
    }
}
// The menu's own part, once the window has images again.
void menu_anew(Device& d) {
    if (d.menu && d.menu->let_go_of()) (void)d.menu->take_up();
    if (d.card_back == Device::CardBack::No || !d.menu || d.menu->let_go_of() || (d.frames_shown < d.card_back_from && !d.menu->open())) return;
    d.menu->card_back(std::exchange(d.card_back, Device::CardBack::No) == Device::CardBack::Another);
}

// DWORD D3DDevice_Swap(DWORD Flags): shows the frame at the vblank the
// presentation interval asks for and returns the swap count. In this XDK
// (5558) flags 0 is D3DSWAP_COPY | D3DSWAP_FINISH (5); with a flipping
// device (the only kind CreateDevice makes here) COPY and BYPASSCOPY do
// nothing and FINISH flips (0x174750: the copy is for a copy-swap device's
// separate front buffer). The game ends each frame with Swap(1), then Swap(4).
void next_fsr3_frame(Device& d);  // FSR 3's scene, at a Swap (with issue_draw)

// The loading pages (game_hooks.cpp). The game looks once a frame whether the
// next piece has come and asks for the one after it, so a page kept to 60
// frames a second kept the disc waiting; what it took goes to the log.
bool loading_page(Device& d) {
    const bool loading = take_game_loading();
    if (loading) {
        if (!d.loading_frames++) d.loading_from = std::chrono::steady_clock::now();
    } else if (const uint32_t frames = std::exchange(d.loading_frames, 0)) {
        qilin::log_out("qilin_run: loading took %.2f s (%u frames)\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - d.loading_from).count(), frames);
    }
    return loading;
}

void swap(rt::Context& c) {
    Device& d = device("D3DDevice_Swap");
    const uint32_t flags = arg(c, 0) ? arg(c, 0) : 5u;
    if (flags & ~7u) unmodelled("D3DDevice_Swap", strf("flags %#x", flags));
    if (!(flags & 4u)) {
        ret(c, d.swaps, 4);
        return;
    }
#if defined(QILIN_IOS)
    park_in_background(d);
#endif
    graphics_anew(d);
    menu_anew(d);
    // The surface objects by role, as the device's array holds them: the
    // back buffer, the front buffer, the next (with two back buffers).
    const uint32_t n_fb = uint32_t(d.frame_buffers.size()), was_back = d.renderer->back_index();
    std::vector<uint32_t> roles = {d.frame_buffers[was_back], d.frame_buffers[d.renderer->front_index()]};
    if (n_fb > 2) roles.push_back(d.frame_buffers[(was_back + 1) % n_fb]);
    if (!d.cpu_frames.empty()) flush_cpu_frames(c, d);
    d.cpu_frames.clear();  // a lock lasts until the next Swap
    if (std::string note = saves::unread_saves().take_note(); !note.empty()) {  // a save another program holds
        std::fprintf(stderr, "qilin: %s\n", note.c_str());
        if (d.menu) d.menu->banner(std::move(note));
    }
    if (d.menu && !d.config.first_notice.empty()) d.menu->banner(std::exchange(d.config.first_notice, {}));
    if (d.menu) d.menu->tick();  // what's drawn over this frame (the hint, the frame rate counter)
    const auto present_from = std::chrono::steady_clock::now();
    next_fsr3_frame(d);
    // The game's own frame again: its shape. A loading page keeps the one it was painted for, as a movie does:
    // across a 21:9 picture its people were 1.75 times too wide. (Not with the HUD "as the game draws it".)
    const bool page = loading_page(d);
    show_movie_shape(d, page && (!d.config.settings || d.config.settings->hud != platform::Settings::Hud::Stretched));
    // A loading page's steps come faster than a display shows them: the
    // picture is shown sixty times a second at most, never waited for.
    const bool riding = take_game_riding();
    d.no_hud = d.riding_hud(std::chrono::duration<double>(host::clock::now().time_since_epoch()).count(), page, riding);
    if (d.config.input) d.config.input->steering_wanted(riding);
    // (QILIN_LOADING_PACED=0: pages kept to the frame rate, to compare.)
    static const bool paced = [] { const char* v = std::getenv("QILIN_LOADING_PACED"); return !v || *v != '0'; }();
    d.loading = page && paced && d.frame_rate != platform::Settings::FrameRate::Original && !host::clock::is_virtual();
    loading_fast(d.loading);
    const bool shown = !d.loading || present_from - d.loading_shown >= std::chrono::milliseconds(17);
    if (shown) d.loading_shown = present_from;
    d.renderer->present(shown);
    // The flip as this build's Swap does it (0x174600): the surface objects
    // keep their roles and the memory moves, each object's Data and the
    // field after it (+4, +8) going one place along the array, the back
    // buffer's to the front buffer, the last's to the back buffer. A title
    // that keeps the back buffer's surface (as this one does, setting it as
    // the render target each frame) keeps drawing into the back buffer. The
    // objects follow the renderer's images: frame_buffers[i] stays the
    // object over image i's memory.
    {
        const rt::Mem m = mem(c);
        const uint32_t last4 = rt::ld32(m, roles.back() + 4, 0), last8 = rt::ld32(m, roles.back() + 8, 0);
        for (size_t k = roles.size() - 1; k > 0; --k) {
            rt::st32(m, roles[k] + 4, rt::ld32(m, roles[k - 1] + 4, 0), 0);
            rt::st32(m, roles[k] + 8, rt::ld32(m, roles[k - 1] + 8, 0), 0);
        }
        rt::st32(m, roles[0] + 4, last4, 0);
        rt::st32(m, roles[0] + 8, last8, 0);
        const uint32_t back = d.renderer->back_index();
        d.frame_buffers[back] = roles[0];
        d.frame_buffers[d.renderer->front_index()] = roles[1];
        if (n_fb > 2) d.frame_buffers[(back + 1) % n_fb] = roles[2];
    }
    if (d.menu && d.config.settings && d.config.settings->performance_overlay) {
        const auto now = std::chrono::steady_clock::now();
        if (d.last_shown.time_since_epoch().count()) {
            using Rate = platform::Settings::FrameRate;
            const char* rate = d.frame_rate == Rate::Original ? "the game's own (vsync, 60 at most)"
                               : d.frame_rate == Rate::Sixty  ? "60"
                               : d.frame_rate == Rate::Display ? "the display's"
                                                               : "unlimited";
            const float hz = d.config.refresh_hz > 0 ? d.config.refresh_hz : d.config.window ? d.config.window->refresh_rate() : 0.0f;
            std::vector<std::string> details;
            if (const auto held = d.held_back.answer(); held != ui::HeldBack::Nothing) details.push_back(ui::held_back_text(held));
            details.push_back(hz > 0 ? strf("target: %s  (display %.0f Hz)", rate, double(hz)) : strf("target: %s", rate));
            if (d.frame_limit && (d.frame_rate == Rate::Display || d.frame_rate == Rate::Unlimited)) details.push_back(strf("at most %u a second", d.frame_limit));
            details.push_back(ui::drawn_text(d.renderer->resolution_scale_x(), d.renderer->resolution_scale_y(), d.eased_from && d.renderer->resolution_scale_y() < d.eased_from));
            details.push_back(strf("vsync %s%s", d.picture.vsync ? "on" : "off", d.picture.vsync && d.picture.low_latency ? ", low latency" : ""));
            // The game's time step (game_hooks.cpp), 1 a frame at 60 frames a second.
            if (const float step = host::game_step(); step > 0) details.push_back(strf("game step %.3f (%.0f a second)", double(step), 60.0 / double(step)));
            d.menu->frame_shown(std::chrono::duration<double, std::milli>(now - d.last_shown).count(), std::move(details));
        }
        d.last_shown = now;
    } else {
        d.last_shown = {};
    }
    ++d.swaps;
    test_run(d);
    capture_step(d);
    if (d.menu && d.menu->take_reload_textures()) d.packs.reload();
    d.packs.update();  // (texture packs: the settings' changes, and the replacements read since)
    if (d.config.window && d.config.window->take_low_memory()) give_memory_back(d);
    mute_follows_focus(d);
    // The settings menu, once the window has shown a frame (it draws with the window's images).
    if (!d.menu && d.config.window && d.config.settings) {
        auto m = std::make_unique<ui::Menu>(*d.config.window, *d.renderer, *d.config.settings, qilin::native_path(d.config.settings_folder),
                                            [&d](const platform::Settings& s) {
                                                apply_settings(d, s);
                                                d.settings_changed = true;
                                            }, d.config.input);
        if (m->ok()) d.menu = std::move(m);
        if (d.menu) d.menu->back_up_saves = [&d] { return save_box::back_up_at_start(qilin::native_path(d.config.settings_folder)); };
    }
    if (const uint32_t sleeps = host::times_slept(host::clock::now()); std::exchange(d.sleeps_seen, sleeps) != sleeps && d.menu) d.menu->computer_slept();
    if (const bool saves = d.config.window && platform::spares_power(d.config.window->saves_power() || d.config.window->hot(), d.config.window->on_battery(), d.config.settings && d.config.settings->battery_sixty); d.config.settings && std::exchange(d.saves_power, saves) != saves)
        apply_settings(d, *d.config.settings);
    // The menu open: the game stands still under it. Its frame is shown again
    // with the menu over it until it closes; the time it was open is taken off
    // the game's clock (its vblanks) and the sound's, so nothing jumps.
    if (d.menu && d.menu->open()) {
        if (d.config.input) d.config.input->pause_rumble(true);  // the game paused: its motors stop with it
        const auto paused = host::clock::now();
        pause_audio(true);
        host::game_clock_pause(true);  // the time-stamp counter and KeTickCount: the game's frame timer
        if (d.config.window) d.config.window->set_waiting(true);
        while (d.menu->open()) {
            pump_window(d);  // (where the drawing thread is the events' own)
#if defined(QILIN_IOS)
            if (parked_now(d)) {
                guest_pause(std::chrono::milliseconds(20));
                continue;
            }
#endif
            graphics_anew(d);
            menu_anew(d);
            if (d.menu->wants_frame()) {
                d.menu->tick();
                d.renderer->present_again();
            }
            guest_pause(std::chrono::milliseconds(15));  // the events' thread takes its turn (guest_pause)
        }
        if (d.config.window) d.config.window->set_waiting(false);
        host::game_clock_pause(false);
        pause_audio(false);
        if (d.config.input) d.config.input->pause_rumble(false);  // the game's motors as it left them (XInputSetState holds)
        d.epoch += host::clock::now() - paused;  // (in virtual time, the pauses' time)
        d.last_shown = {};
        d.menu->restart_frame_times();
        d.held_back.restart();
        d.ease.interrupted();
        d.frame_began = {};
    }
    update_aspect(c, d, std::exchange(d.settings_changed, false));
    d.flat_before.swap(d.flat_now);
    d.flat_now.clear();
    d.portraits_before.swap(d.portraits_now);
    d.portraits_now.clear();
    join_flat_panels(d);
    if (d.swaps % 64 == 0) sweep_vertex_runs(d, 120);  // runs not drawn for 4 seconds leave the vertex arena
    if (d.swaps % 128 == 0) sweep_textures(d);
    if (d.swaps % 16 == 0)  // a run not drawn again within 16 frames starts over as new
        std::erase_if(d.run_candidates, [&](const auto& kv) { return d.swaps - kv.second > 16; });
    // (The render target stays: the back buffer's object is still the back buffer.)
    const auto pacing_from = std::chrono::steady_clock::now();
    frame_pacing(c, d);
    d.paced_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pacing_from).count();
    long_frames(d, present_from, d.loading);
    // QILIN_FPS=1: frames per second, and the game's time step, once a second.
    static const bool fps = std::getenv("QILIN_FPS") != nullptr;
    if (fps) {
        static auto since = std::chrono::steady_clock::now();
        static uint32_t from = d.swaps;
        const auto now = std::chrono::steady_clock::now();
        if (now - since >= std::chrono::seconds(1)) {
            const double s = std::chrono::duration<double>(now - since).count();
            std::fprintf(stderr, "qilin: %.1f frames a second\n", (d.swaps - from) / s);
            since = now, from = d.swaps;
        }
    }
    // QILIN_DRAW_STATS=1: what the draws have bound so far, every 300 frames
    // (gfx::Renderer::Counts; docs/graphics.md, "The renderer").
    static const bool draw_stats = std::getenv("QILIN_DRAW_STATS") != nullptr;
    if (draw_stats && d.swaps % 300 == 0) {
        static double cpu_from = 0;  // the game thread's CPU time per frame, its waits left out
        const double cpu = host::thread_cpu_ms();
        std::fprintf(stderr, "qilin: the game thread worked %.2f ms a frame over the last 300\n", (cpu - cpu_from) / 300);
        cpu_from = cpu;
        const gfx::Renderer::Counts k = d.renderer->counts();
        const double per = k.draws ? 100.0 / double(k.draws) : 0.0;
        std::fprintf(stderr,
                     "qilin: frame %u: %llu draws; pipeline binds %.1f%%, descriptor-set binds %.1f%%, vertex-buffer binds in %.1f%% (%llu calls); "
                     "arena at most %u vertices (full %u times, %llu pressure sweeps), %u attribute planes; draws' own vertices in the arena %u times; "
                     "submissions for room %u; runs admitted to the arena %llu, drawn in one frame only %llu (%zu waiting)\n",
                     d.swaps, static_cast<unsigned long long>(k.draws), double(k.pipeline_binds) * per, double(k.set_binds) * per,
                     double(k.vertex_bind_draws) * per, static_cast<unsigned long long>(k.vertex_binds), k.arena_peak, d.arena_full,
                     static_cast<unsigned long long>(d.vertex_pressure_sweeps), k.planes,
                     k.own_in_arena, k.room_submissions, static_cast<unsigned long long>(d.runs_admitted),
                     static_cast<unsigned long long>(d.runs_turned_away), d.run_candidates.size());
    }
    deliver_frame(d);
    pump_audio(c);
    pump_window(d);
    ret(c, d.swaps, 4);
}

// ------------------------------------------------- copies between surfaces
std::pair<uint32_t, uint32_t> surface_size(const rt::Context& c, uint32_t surf);

// A 32-bit surface's pixels as A8R8G8B8 words, row by row, with its shape.
// Frame buffers are the renderer's images (read back from the GPU); any
// other surface is read from guest memory, swizzled or linear as its format says.
struct SurfacePixels {
    uint32_t width = 0, height = 0;
    bool linear = false;
    uint32_t pitch = 0;  // bytes per row, linear surfaces
    uint32_t data = 0;   // guest address of the pixels
    int frame_buffer = -1;
};
bool is_32bit(uint32_t fmt) { return fmt == kFmtA8R8G8B8 || fmt == kFmtX8R8G8B8 || fmt == kFmtLinA8R8G8B8 || fmt == kFmtLinX8R8G8B8; }

SurfacePixels surface_pixels(const rt::Context& c, const Device& d, const char* fn, uint32_t surf) {
    SurfacePixels p;
    const uint32_t format = ld(c, surf + 12), fmt = (format >> 8) & 0xFF, size = ld(c, surf + 16);
    if (!is_32bit(fmt)) unmodelled(fn, strf("a surface of format %#x (only 32-bit A8R8G8B8 and X8R8G8B8 are)", fmt));
    std::tie(p.width, p.height) = surface_size(c, surf);
    p.linear = fmt == kFmtLinA8R8G8B8 || fmt == kFmtLinX8R8G8B8;
    if (p.linear != (size != 0)) unmodelled(fn, "a surface whose Size word doesn't match its format");
    p.pitch = p.linear ? ((size >> 24) + 1) * 64 : p.width * 4;
    p.data = ld(c, surf + 4);
    for (size_t i = 0; i < d.frame_buffers.size(); ++i)
        if (d.frame_buffers[i] == surf) p.frame_buffer = int(i);
    return p;
}

uint32_t pixel_offset(const SurfacePixels& p, uint32_t x, uint32_t y) {
    return p.linear ? y * p.pitch + x * 4 : gfx::swizzle_offset(x, y, 0, p.width, p.height, 1) * 4;
}

// HRESULT D3DDevice_CopyRects(IDirect3DSurface8* pSourceSurface, CONST RECT*
//     pSourceRectsArray, UINT cRects, IDirect3DSurface8* pDestinationSurface,
//     CONST POINT* pDestPointsArray): copies rectangles of pixels, unscaled,
// between surfaces of one format (no rectangles: the whole source at 0, 0;
// no points: each rectangle to the same place). The game copies the frame
// it has drawn into textures this way (the book's pages show the screen
// they turn from). A frame buffer as the source is read back from the GPU,
// and a texture the GPU drew into is handed back to guest memory first;
// the destination is written in guest memory, where the texture is decoded
// from when it's next drawn (or a render target's image starts from when
// it's next drawn into). A frame buffer as the destination stops the runtime.
void copy_rects(rt::Context& c) {
    static constexpr const char* fn = "D3DDevice_CopyRects";
    Device& d = device(fn);
    // (No rectangles said is one, list or none: the original, 0x16785C.)
    const uint32_t src = arg(c, 0), rects = arg(c, 1), count = std::max(arg(c, 2), 1u), dst = arg(c, 3), points = arg(c, 4);
    const SurfacePixels from = surface_pixels(c, d, fn, src), to = surface_pixels(c, d, fn, dst);
    if (trace_draws(d))
        trace_line(strf("copy %u from=%08X %ux%u fb=%d to=%08X %ux%u count=%u\n", d.swaps, from.data, from.width, from.height, from.frame_buffer, to.data,
                        to.width, to.height, count));
    if (to.frame_buffer >= 0) unmodelled(fn, "a copy into a frame buffer");
    // (Before the list is sized by it: more than guest memory holds would be a bad_alloc, naming nothing.)
    if (rects && uint64_t(count) * 16 > c.mem_size) unmodelled(fn, strf("%u rectangles", count));
    // The rectangles: source (left, top, right, bottom) and where each goes.
    struct Move {
        int32_t l, t, r, b, x, y;
    };
    // (One rectangle, the usual call, without an allocation.)
    const uint32_t move_count = rects ? count : 1;
    std::array<Move, 1> single;
    std::vector<Move> multiple;
    if (move_count > 1) multiple.resize(move_count);
    const std::span<Move> moves = move_count == 1 ? std::span<Move>{single} : std::span<Move>{multiple};
    for (uint32_t k = 0; k < move_count; ++k) {
        Move mv{0, 0, int32_t(from.width), int32_t(from.height), 0, 0};
        if (rects) {
            mv.l = int32_t(ld(c, rects + 16 * k)), mv.t = int32_t(ld(c, rects + 16 * k + 4));
            mv.r = int32_t(ld(c, rects + 16 * k + 8)), mv.b = int32_t(ld(c, rects + 16 * k + 12));
        }
        mv.x = mv.l, mv.y = mv.t;
        if (points) mv.x = int32_t(ld(c, points + 8 * k)), mv.y = int32_t(ld(c, points + 8 * k + 4));
        if (mv.l < 0 || mv.t < 0 || mv.r > int32_t(from.width) || mv.b > int32_t(from.height) || mv.l > mv.r || mv.t > mv.b || mv.x < 0 ||
            mv.y < 0 || mv.x + (mv.r - mv.l) > int32_t(to.width) || mv.y + (mv.b - mv.t) > int32_t(to.height))
            unmodelled(fn, strf("a rectangle (%d,%d)-(%d,%d) to (%d,%d) outside a surface (%ux%u to %ux%u)", mv.l, mv.t, mv.r, mv.b, mv.x, mv.y,
                                from.width, from.height, to.width, to.height));
        moves[k] = mv;
    }
    // The frame into a texture (the page turns and the pause screen, every
    // frame they run): on the GPU, from the frame buffer's image into the
    // texture's, which is then sampled as a texture the GPU drew into. No
    // waiting for the GPU and nothing through guest memory; a CPU lock of
    // the texture hands it back (block_on_resource). A texture of more than
    // one level goes the CPU's way: only its first level would be the image.
    const uint32_t parent = ld(c, dst + 0x14);
    const uint32_t parent_levels = parent ? std::max(1u, ld(c, parent + 12) >> 16 & 0xF) : 1;
    const uint32_t frame = uint32_t(from.frame_buffer);
    // Frames the CPU wrote (cpu_frame_to_guest's) reach the renderer's image
    // before it's read, on the GPU's way or the CPU's.
    if (from.frame_buffer >= 0 && !d.cpu_frames.empty()) flush_cpu_frames(c, d);
    if (from.frame_buffer >= 0 && parent_levels == 1 && (frame == d.renderer->back_index() || frame == d.renderer->front_index())) {
        const uint32_t dst_fmt = (ld(c, dst + 12) >> 8) & 0xFF;
        Device::TargetTexture& t = texture_target(c, d, to.data, to.width, to.height, dst_fmt, to.pitch);
        std::vector<gfx::Renderer::CopyRegion> regions;
        regions.reserve(moves.size());
        for (const Move& mv : moves)
            regions.push_back({uint32_t(mv.l), uint32_t(mv.t), uint32_t(mv.r - mv.l), uint32_t(mv.b - mv.t), uint32_t(mv.x), uint32_t(mv.y)});
        d.renderer->copy_frame_to_target(frame, t.texture.id, regions);
        t.guest_current = false;
        ret(c, 0, 20);
        return;
    }
    ++d.memory_epoch;  // the destination's memory changes
    track_write(d, to.data, to.linear ? uint64_t(to.pitch) * to.height : uint64_t(to.width) * to.height * 4, false, false);
    // Textures the GPU drew into come back to guest memory first, so the
    // copy reads and writes what the console's memory would hold.
    hand_back_target(c, d, from.data);
    hand_back_target(c, d, to.data);

    const rt::Mem m = mem(c);
    // Linear surfaces to linear ones copy whole rows (The Simpsons: Road
    // Rage's); swizzled layouts and overlapping memory pixel by pixel.
    if (from.frame_buffer < 0 && from.linear && to.linear) {
        const uint64_t from_end = uint64_t(from.data) + uint64_t(from.pitch) * from.height;
        const uint64_t to_end = uint64_t(to.data) + uint64_t(to.pitch) * to.height;
        const bool disjoint = from_end <= to.data || to_end <= from.data;
        if (disjoint && from_end <= c.mem_size && to_end <= c.mem_size && from.pitch >= from.width * 4 && to.pitch >= to.width * 4) {
            for (const Move& mv : moves) {
                const uint32_t bytes = uint32_t(mv.r - mv.l) * 4;
                if (!bytes) continue;
                uint32_t src_row = from.data + pixel_offset(from, uint32_t(mv.l), uint32_t(mv.t));
                uint32_t dst_row = to.data + pixel_offset(to, uint32_t(mv.x), uint32_t(mv.y));
                for (int32_t y = mv.t; y < mv.b; ++y) {
                    rt::traced(dst_row, bytes);
                    std::memcpy(m.base + dst_row, m.base + src_row, bytes);
                    src_row += from.pitch;
                    dst_row += to.pitch;
                }
            }
            ret(c, 0, 20);
            return;
        }
    }
    std::vector<uint32_t> source;  // only for a frame buffer
    if (from.frame_buffer >= 0) {
        const uint32_t i = uint32_t(from.frame_buffer);
        gfx::Image im;
        if (i == d.renderer->back_index()) im = d.renderer->read_back_buffer();
        else if (i == d.renderer->front_index()) im = d.renderer->read_front_buffer();
        else unmodelled(fn, "a copy from a frame buffer that's neither the front nor the back buffer");
        source.resize(size_t(im.width) * im.height);
        for (size_t k = 0; k < source.size(); ++k)
            source[k] = uint32_t(im.rgba[4 * k + 2]) | uint32_t(im.rgba[4 * k + 1]) << 8 | uint32_t(im.rgba[4 * k]) << 16 |
                        uint32_t(im.rgba[4 * k + 3]) << 24;
    }
    auto read = [&](uint32_t x, uint32_t y) {
        return from.frame_buffer >= 0 ? source[size_t(y) * from.width + x] : rt::ld32(m, from.data + pixel_offset(from, x, y), 0);
    };
    for (const Move& mv : moves)
        for (int32_t y = mv.t; y < mv.b; ++y)
            for (int32_t x = mv.l; x < mv.r; ++x)
                rt::st32(m, to.data + pixel_offset(to, uint32_t(mv.x + x - mv.l), uint32_t(mv.y + y - mv.t)), read(uint32_t(x), uint32_t(y)), 0);
    ret(c, 0, 20);
}

// ------------------------------------------------- the push-buffer sink
// D3D's internal helpers the runtime runs lifted write GPU methods through
// the device's push pointer (+0) and limit (+4) as they go. Nothing reads
// them: the renderer takes its state from D3D's when it draws. So the
// device's push buffer is a sink, and MakeSpace and BeginStateBig (where
// the original waits for the GPU to make room) rewind it.
constexpr uint32_t kPushSinkBytes = 0x100000, kPushSinkLimit = 0x40000;
void init_push_sink(rt::Context& c, Device& d) {
    d.push_sink = contiguous(kPushSinkBytes, 0, kPhysicalLimit - 1, 0x1000, 4);
    if (!d.push_sink) rt::trap(0, "D3D: out of guest memory for the push-buffer sink");
    st(c, g_device_storage, d.push_sink);
    st(c, g_device_storage + 4, d.push_sink + kPushSinkLimit);
}
void make_space(rt::Context& c) {
    const Device& d = device("D3DDevice_MakeSpace");
    st(c, g_device_storage, d.push_sink);
    ret(c, d.push_sink, 0);
}
void begin_state_big(rt::Context& c) {
    const Device& d = device("D3DDevice_BeginStateBig");
    const uint32_t dwords = arg(c, 0);
    if (4 * dwords > kPushSinkBytes - kPushSinkLimit - 0x200) unmodelled("D3DDevice_BeginStateBig", strf("%u dwords", dwords));
    uint32_t at = ld(c, g_device_storage);
    if (at + 4 * dwords >= ld(c, g_device_storage + 4) + 0x200) st(c, g_device_storage, at = d.push_sink);
    ret(c, at, 4);
}

// VOID D3DDevice_SetRenderTarget(D3DSurface* pRenderTarget, D3DSurface* pNewZStencil):
// as the original: a null target keeps the current one; the device holds
// internal references on both (the ones it drops get its fence as their
// last use, their texture's when they are a level of one); the depth
// buffer's largest depth (+0x944) and format bits (+0x948), the device's
// "drawing to the frame buffer" flag (0x100 at +8, cleared when the target
// is the back buffer), the anti-aliasing mode (+0x19FC), the multisample
// scale and viewport (D3D_CommonSetMultiSampleModeAndScale, which resets
// the viewport to the whole target), and the DXT1 noise state re-applied,
// all with D3D's own helpers. The renderer draws to whatever +0x19F4 and
// +0x19F8 name when it draws.
void set_render_target(rt::Context& c) {
    const uint32_t dev = g_device_storage;
    uint32_t target = arg(c, 0);
    const uint32_t depth = arg(c, 1);
    if (!target) target = ld(c, dev + kDevRenderTarget);
    host::call_guest(c, 0x16D520, {target});
    auto drop = [&](uint32_t surface) {
        const uint32_t parent = ld(c, surface + 0x14);
        st(c, (parent ? parent : surface) + 8, ld(c, dev + kDevFence));
        host::call_guest(c, 0x16D750, {surface});
    };
    if (const uint32_t old = ld(c, dev + kDevRenderTarget)) drop(old);
    const uint32_t old_depth = ld(c, dev + kDevDepth);
    st(c, dev + kDevRenderTarget, target);
    if (old_depth) drop(old_depth);
    st(c, dev + kDevDepth, depth);
    if (depth) {
        host::call_guest(c, 0x16D520, {depth});
        host::call_guest(c, 0x16DB50, {depth, dev + 0x944});
        host::call_guest(c, 0x167370, {depth});
        st(c, dev + 0x948, c.eax);
    }
    const uint32_t flags = ld(c, dev + 8);
    if ((flags & 0x100u) && target == ld(c, dev + kDevFrameBuffers)) st(c, dev + 8, flags & ~0x100u);
    host::call_guest(c, 0x16DA30, {target, depth});
    st(c, dev + 0x19FC, c.eax);
    c.ecx = dev;
    c.edx = 0x175878;  // D3D's "whole target" viewport
    host::call_guest(c, 0x169BA0, {});
    host::call_guest(c, 0x169240, {ld(c, g_render_state + 4 * 159)});  // D3DRS_DXT1NOISEENABLE
    ret(c, c.eax, 8);
}

// ------------------------------------------------- fences

// The device's fence counter (+0x2C) steps by 2 for each fence, as the
// original's D3D_SetFence (which also clears +0x3C). The renderer finishes
// a frame's work before Swap returns and copies what a draw reads when it is
// recorded, so every fence the game can name has passed: blocking on one
// returns at once.
void insert_fence(rt::Context& c) {
    const uint32_t fence = ld(c, g_device_storage + kDevFence);
    st(c, g_device_storage + 0x3C, 0);
    st(c, g_device_storage + kDevFence, fence + 2);
    ret(c, fence, 0);
}
void block_on_fence(rt::Context& c) {
    const uint32_t fence = arg(c, 0);
    if (fence > ld(c, g_device_storage + kDevFence))
        unmodelled("D3DDevice_BlockOnFence", strf("fence %u not yet inserted", fence));
    ret(c, c.eax, 4);
}

// ------------------------------------------------- draws
// A draw does what the original's state flush (0x179A20) does to D3D's own
// bookkeeping (the dirty flags it consumes: all but 0xC0000020; the base
// vertex index it last used at +0x20; the device's has-drawn flag 0x800 at
// +8), and records the draw for the renderer with a copy of the vertices it
// reads, so the game may reuse its buffers as soon as the call returns.
// The vertex arrays come from the shader object's attribute slots ({stream,
// offset, format} at +0x14 + 16 * slot; format 2 is disabled) and D3D's
// stream table at 0x1842A0 ({stride, offset, vertex buffer} each).
uint32_t attribute_bytes(uint32_t format) {
    const uint32_t type = format & 0xF, size = (format >> 4) & 0xF;
    switch (type) {
        case 0: case 4: return size;        // UB_D3D, UB_OGL
        case 1: case 5: return 2 * size;    // S1, S32K
        case 2: return size == 7 ? 12 : 4 * size;  // F; size 7 is "3W" (D3DVSDT_FLOAT2H): three floats
        case 6: return 4 * size;            // CMP (11:11:10)
        default: return 0;
    }
}

void consume_dirty_state(rt::Context& c, uint32_t base_vertex) {
    const uint32_t dirty = ld(c, g_dirty_flags);
    st(c, g_dirty_flags, dirty & 0xC0000020u);
    if (!(dirty & 0x40000000u) && ((dirty & 0x40u) || ld(c, g_device_storage + 0x20) != base_vertex))
        st(c, g_device_storage + 0x20, base_vertex);
}

void notice_once(Device& d, const std::string& what) {
    if (std::ranges::find(d.said, what) != d.said.end()) return;
    d.said.push_back(what);
    std::printf("qilin_run: D3D: %s isn't drawn yet\n", what.c_str());
}


// ---- Vertices: each hardware attribute as vec4 floats, NV2A formats
// converted as the hardware reads them; missing components (0, 0, 0, 1).
// An allocator whose resize leaves new floats as they are: every caller
// writes them all at once (convert_attribute_run), and zeroing them first
// was a frame's worth of memset for a large mesh drawn once (GBTGhoulies').
template <class T>
struct UninitAllocator : std::allocator<T> {
    template <class U>
    struct rebind {
        using other = UninitAllocator<U>;
    };
    UninitAllocator() = default;
    template <class U>
    UninitAllocator(const UninitAllocator<U>&) {}
    template <class U, class... Args>
    void construct(U* p, Args&&... args) {
        if constexpr (sizeof...(Args) == 0) ::new (static_cast<void*>(p)) U;
        else ::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);
    }
};
using Floats = std::vector<float, UninitAllocator<float>>;

struct Vertices {
    uint32_t count = 0, mask = 0;
    // The attributes' floats, in one block of their own: a draw's Vertices
    // move several times (and back to the spare), each move then a pointer's.
    std::unique_ptr<Floats[]> store = std::make_unique<Floats[]>(16);
    Floats* attr = store.get();
    uint32_t arena[16];  // an attribute in the vertex arena instead of `attr`: its first vertex (gfx::DrawCmd::arena)
    uint32_t constant = 0;  // bit n: attr[n] is one vec4 for every vertex (gfx::DrawCmd::constant_inputs)
    // The positions' guest bytes where they're in the arena (issue_draw's
    // flat draws need where they are on screen).
    const uint8_t* positions = nullptr;
    uint32_t position_stride = 0, position_format = 0;
    Vertices() { std::fill_n(arena, 16, gfx::DrawCmd::kNoArena); }
};

// The constant the projection starts at in a program whose first four
// writes of oPos are dp4 (or dph) oPos.x … oPos.w of one temporary (the
// eye position) with four constants in a row; else -1. (The writes after
// them are D3D's screen-space step, from r12, which oPos is.)
int camera_matrix_of(const gfx::vsh::Program& p) {
    int n = -1, seen = 0, temp = -1;
    gfx::vsh::Mac mac = gfx::vsh::Mac::Nop;
    for (const gfx::vsh::Instruction& in : p.code) {
        if (in.out_is_const || in.out_address != gfx::vsh::kPos || !in.out_mask) continue;
        if (seen == 15) break;
        const int i = std::countl_zero(uint8_t(in.out_mask << 4));  // x 0 … w 3
        const gfx::vsh::Operand& a = in.a;
        if (in.out_from_ilu || (in.mac != gfx::vsh::Mac::Dp4 && in.mac != gfx::vsh::Mac::Dph) || std::popcount(in.out_mask) != 1 || in.relative ||
            a.kind != gfx::vsh::Src::Temp || a.negate || a.swizzle[0] != 0 || a.swizzle[1] != 1 || a.swizzle[2] != 2 || a.swizzle[3] != 3 ||
            in.b.kind != gfx::vsh::Src::Const || in.b.negate)
            return -1;
        if (i == 0) n = in.constant, seen = 0, temp = a.index, mac = in.mac;
        if (n < 0 || in.constant != n + i || a.index != temp || in.mac != mac || (seen & (1 << i))) return -1;
        seen |= 1 << i;
    }
    return seen == 15 && n + 4 <= 192 ? n : -1;
}

// The constant a program's position matrix starts at, if its first four
// instructions are dp4 oPos.x … oPos.w of v0 with four constants in a row;
// else -1.
int position_matrix_of(const gfx::vsh::Program& p) {
    if (p.code.size() < 4) return -1;
    const int n = p.code[0].constant;
    for (int i = 0; i < 4; ++i) {
        const gfx::vsh::Instruction& in = p.code[size_t(i)];
        const gfx::vsh::Operand& a = in.a;
        if (in.mac != gfx::vsh::Mac::Dp4 || in.out_is_const || in.out_from_ilu || in.out_address != gfx::vsh::kPos ||
            in.out_mask != (8 >> i) || in.relative || in.constant != n + i || a.kind != gfx::vsh::Src::Input || a.index != 0 ||
            a.negate || a.swizzle[0] != 0 || a.swizzle[1] != 1 || a.swizzle[2] != 2 || a.swizzle[3] != 3 || in.b.kind != gfx::vsh::Src::Const)
            return -1;
    }
    return n;
}

void convert_attribute(const uint8_t* p, uint32_t format, float* out) {
    const uint32_t type = format & 0xF, size = (format >> 4) & 0xF;
    out[0] = out[1] = out[2] = 0, out[3] = 1;
    switch (type) {
        case 0:  // UB_D3D: a D3DCOLOR (B, G, R, A in memory) reads as R, G, B, A
            if (size == 4) {
                out[0] = p[2] / 255.0f, out[1] = p[1] / 255.0f, out[2] = p[0] / 255.0f, out[3] = p[3] / 255.0f;
                break;
            }
            [[fallthrough]];
        case 4:  // UB_OGL
            for (uint32_t k = 0; k < size && k < 4; ++k) out[k] = p[k] / 255.0f;
            break;
        case 1:  // S1: signed normalized, (2s + 1) / 65535
            for (uint32_t k = 0; k < size && k < 4; ++k) {
                int16_t v;
                std::memcpy(&v, p + 2 * k, 2);
                out[k] = (2.0f * v + 1.0f) / 65535.0f;
            }
            break;
        case 5:  // S32K: signed, not normalized
            for (uint32_t k = 0; k < size && k < 4; ++k) {
                int16_t v;
                std::memcpy(&v, p + 2 * k, 2);
                out[k] = float(v);
            }
            break;
        case 2:  // F
            if (size == 7) {  // 3W, D3DVSDT_FLOAT2H: (x, y, 0, w) from three floats
                std::memcpy(&out[0], p, 8);
                std::memcpy(&out[3], p + 8, 4);
                break;
            }
            for (uint32_t k = 0; k < size && k < 4; ++k) std::memcpy(&out[k], p + 4 * k, 4);
            break;
        case 6: {  // CMP: 11, 11 and 10 signed bits, normalized
            uint32_t v;
            std::memcpy(&v, p, 4);
            auto sn = [](uint32_t bits, uint32_t n) {
                const int32_t s = int32_t(bits << (32 - n)) >> (32 - n);
                return (2.0f * float(s) + 1.0f) / float((1u << n) - 1);
            };
            out[0] = sn(v & 0x7FF, 11), out[1] = sn(v >> 11 & 0x7FF, 11), out[2] = sn(v >> 22, 10);
            break;
        }
        default: break;
    }
}

// A byte over 255 as a float, each the same quotient as the division.
const std::array<float, 256> kUnorm8 = [] {
    std::array<float, 256> t{};
    for (uint32_t k = 0; k < 256; ++k) t[k] = float(k) / 255.0f;
    return t;
}();

// The float formats' runs, a copy of a fixed size per vertex (one of a size
// known only at run time was a call into the C runtime for every vertex;
// The Simpsons: Road Rage's and GBTGhoulies').
template <uint32_t N>
void copy_float_run(const uint8_t* p, uint32_t stride, uint32_t count, float* out) {
    for (uint32_t i = 0; i < count; ++i, p += stride, out += 4) {
        if constexpr (N < 4) out[3] = 1;
        if constexpr (N < 3) out[2] = 0;
        if constexpr (N < 2) out[1] = 0;
        std::memcpy(out, p, 4 * N);
    }
}

// A run of `count` attributes `stride` bytes apart, as convert_attribute
// converts each, with the format chosen once for the run.
void convert_attribute_run(const uint8_t* p, uint32_t stride, uint32_t count, uint32_t format, float* out) {
    const uint32_t type = format & 0xF, size = (format >> 4) & 0xF;
    if (type == 2 && size >= 1 && size <= 4) {  // F: the common case, floats copied
        switch (size) {
            case 1: copy_float_run<1>(p, stride, count, out); break;
            case 2: copy_float_run<2>(p, stride, count, out); break;
            case 3: copy_float_run<3>(p, stride, count, out); break;
            default: copy_float_run<4>(p, stride, count, out); break;
        }
    } else if (type == 0 && size == 4) {  // UB_D3D colour
        for (uint32_t i = 0; i < count; ++i, p += stride, out += 4)
            out[0] = kUnorm8[p[2]], out[1] = kUnorm8[p[1]], out[2] = kUnorm8[p[0]], out[3] = kUnorm8[p[3]];
    } else {
        for (uint32_t i = 0; i < count; ++i, p += stride, out += 4) convert_attribute(p, format, out);
    }
}

// Vertices' buffers are kept for the next draw rather than freed (a draw
// is several of them, many times a frame). One spare set per host thread.
thread_local Vertices t_spare_vertices;
thread_local std::vector<uint32_t> t_spare_sequence;
Vertices take_vertices() {
    Vertices v = std::move(t_spare_vertices);
    if (!v.store) v.store = std::make_unique<Floats[]>(16), v.attr = v.store.get();  // (the spare is out: a draw within a draw)
    v.count = v.mask = v.constant = 0;
    v.positions = nullptr;
    std::fill_n(v.arena, 16, gfx::DrawCmd::kNoArena);
    return v;
}
std::vector<uint32_t> take_sequence(uint32_t n) {
    std::vector<uint32_t> s = std::move(t_spare_sequence);
    s.resize(n);
    return s;
}

// The shader object's hardware attributes in order: slot n's {stream, offset, format}.
struct Slot {
    uint32_t stream, offset, format, bytes;
};
std::array<Slot, 16> slots(rt::Context& c, const char* fn) {
    const uint32_t vs = ld(c, g_device_storage + kDevVertexShader);
    std::array<Slot, 16> out{};
    for (uint32_t n = 0; n < 16; ++n) {
        const uint32_t a = vs + 0x14 + 16 * n;
        out[n] = {ld(c, a), ld(c, a + 4), ld(c, a + 8), 0};
        if (out[n].format == 2) continue;
        out[n].bytes = attribute_bytes(out[n].format);
        if (!out[n].bytes || out[n].stream > 15)
            unmodelled(fn, strf("vertex attribute %u: format %#x, stream %u", n, out[n].format, out[n].stream));
    }
    return out;
}

// Draws of this many vertices or more keep their converted streams in the
// vertex arena; smaller ones cost less to convert than to look up.
constexpr uint32_t kArenaMinVertices = 16;
// A stream whose bytes change this many draws in a row is drawn the old
// way (converted into the ring each time, no comparison) for a while.
constexpr uint32_t kUnstableChanges = 3, kUnstableSwaps = 300;
void forget_vertex_run(Device& d, Device::VertexRun& r) {
    if (r.vertices) d.renderer->arena_free(r.first, r.vertices);
    r.vertices = 0;
}

// Runs not drawn lately leave the arena (periodically, or under pressure).
void sweep_vertex_runs(Device& d, uint32_t idle) {
    bool erased = false;
    for (auto it = d.vertex_runs.begin(); it != d.vertex_runs.end();) {
        if (d.swaps - it->second.used > idle) {
            forget_vertex_run(d, it->second);
            it = d.vertex_runs.erase(it);
            erased = true;
        } else {
            ++it;
        }
    }
    if (erased) d.run_index.rebuild(d.vertex_runs);
}

// One stream's attributes for a run of vertices from the vertex arena:
// as converted before if the guest's bytes are the same, else converted
// into it now. False to convert them for this draw only (a small draw, a
// stream that keeps changing, or no room).
constexpr uint32_t kSettledSwaps = 60;
bool stream_from_arena(rt::Context& c, Device& d, const std::array<Slot, 16>& sl, uint32_t stream, uint32_t base, uint32_t stream_at,
                       uint32_t stride, uint32_t count, Vertices& v) {
    static const bool off = [] { const char* e = std::getenv("QILIN_NO_VERTEX_CACHE"); return e && *e == '1'; }();
    if (off || count < kArenaMinVertices) return false;
    // The attributes it feeds, and the bytes they read.
    uint64_t layout = 0x9E3779B97F4A7C15ull;
    uint32_t lo = UINT32_MAX, hi = 0;
    for (uint32_t n = 0; n < 16; ++n) {
        if (!sl[n].bytes || sl[n].stream != stream) continue;
        layout = (layout ^ (uint64_t(n) << 56 | uint64_t(sl[n].offset) << 24 | sl[n].format)) * 0xFF51AFD7ED558CCDull;
        lo = std::min(lo, sl[n].offset), hi = std::max(hi, sl[n].offset + sl[n].bytes);
    }
    const uint32_t src_at = stream_at + lo;
    const uint64_t span = uint64_t(stride) * (count - 1) + (hi - lo);
    if (uint64_t(src_at) + span > 0x100000000ull) return false;
    rt::check(mem(c), src_at, span, 0);
    const uint8_t* src = mem(c).base + src_at;
    const uint64_t key = (uint64_t(stream_at) << 32 | stride) * 0x9E3779B97F4A7C15ull ^ uint64_t(count) * 0xC2B2AE3D27D4EB4Full ^ layout;
    // (The run through the flat index: Device::RunIndex.)
    // Admission: a run gets room in the arena only when it is drawn again in
    // a later frame than its first. Kept on first sight, meshes made at a
    // new address every frame filled the arena with runs never drawn again
    // (GBTGhoulies' mansion: about 3,700 a frame), and the rest of the
    // frame's draws were converted for their draw only. Its first frame a
    // run is converted for each draw, as a run without room is.
    Device::VertexRun* run = d.run_index.find(key);
    if (!run) {
        const auto [candidate, inserted] = d.run_candidates.try_emplace(key, d.swaps);
        if (inserted || candidate->second == d.swaps) return ++d.runs_turned_away, false;
        d.run_candidates.erase(candidate);
        ++d.runs_admitted;
        run = &d.vertex_runs.try_emplace(key).first->second;
        d.run_index.add(key, run);
    }
    Device::VertexRun& r = *run;
    const bool same_run = r.at == stream_at && r.stride == stride && r.count == count && r.layout == layout && r.base == base;
    if (!same_run) {  // new, or another run under the same key: start over
        forget_vertex_run(d, r);
        r = Device::VertexRun{};
        r.at = stream_at, r.stride = stride, r.count = count, r.layout = layout, r.base = base;
    }
    if (!r.buffer) r.buffer = &d.track.buffers[base];
    r.used = d.swaps;
    if (r.unstable_until > d.swaps) return false;
    // Compared again only after a lock of its vertex buffer (what the CPU
    // writes, above). Where the tracking can't say, a run that hasn't changed
    // for kSettledSwaps is compared once a frame, at its first draw, and
    // again only after a lock (memory_epoch): the game draws the same floor
    // once more for each character's shadow, and comparing every draw was
    // 30 MB a frame in a fight.
    const Since since = buffer_since(d, *r.buffer, r.vertices ? r.seen : 0);
    const bool settled = r.vertices && d.swaps - r.changed >= kSettledSwaps && r.checked_swap == d.swaps && r.checked_epoch == d.memory_epoch;
    if (since == Since::Same && check_tracking() && std::memcmp(r.src.data(), src, size_t(span)) != 0)
        tracking_missed(d, "a vertex run", stream_at);
    if (since == Since::Same || (since == Since::EachFrame && settled) ||
        (r.vertices && r.src.size() == span && std::memcmp(r.src.data(), src, size_t(span)) == 0)) {
        r.changes = 0;
        r.checked_swap = d.swaps, r.checked_epoch = d.memory_epoch;
        r.seen = seen_now(d, since);
    } else {
        r.changed = d.swaps;
        if (r.vertices && ++r.changes >= kUnstableChanges) {  // changes every time: not worth keeping
            forget_vertex_run(d, r);
            r.src.clear();
            r.src.shrink_to_fit();
            r.changes = 0;
            r.unstable_until = d.swaps + kUnstableSwaps;
            return false;
        }
        // Converted afresh into new vertices (the old may still be read by
        // draws in flight), each attribute into its plane at the same index.
        forget_vertex_run(d, r);
        if (!d.renderer->arena_alloc(count, &r.first)) {
            // Dynamic meshes can fill the arena. Scanning every cached run
            // for every failed allocation then makes a frame quadratic in its
            // draws. Runs age only at Swap, so one pressure sweep per frame
            // finds everything this frame can evict. Frees are GPU-deferred:
            // retrying immediately cannot use their space. (GBTGhoulies 0.50.2.)
            if (d.vertex_pressure_sweep != d.swaps) {
                d.vertex_pressure_sweep = d.swaps;
                ++d.vertex_pressure_sweeps;
                sweep_vertex_runs(d, 2);
            }
            return ++d.arena_full, false;
        }
        r.vertices = count;
        for (uint32_t n = 0; n < 16; ++n) {
            if (!sl[n].bytes || sl[n].stream != stream) continue;
            convert_attribute_run(mem(c).base + stream_at + sl[n].offset, stride, count, sl[n].format, d.renderer->arena_attribute(n, r.first));
        }
        r.src.assign(src, src + span);
        r.seen = seen_now(d, since);
    }
    for (uint32_t n = 0; n < 16; ++n) {
        if (!sl[n].bytes || sl[n].stream != stream) continue;
        v.mask |= 1u << n;
        v.arena[n] = r.first;
        if (n == 0) v.positions = mem(c).base + stream_at + sl[0].offset, v.position_stride = stride, v.position_format = sl[0].format;
    }
    return true;
}

Vertices vertex_arrays(rt::Context& c, const char* fn, uint32_t base, uint32_t first, uint32_t count) {
    if (ld(c, g_dirty_flags) & 0x40000000u) unmodelled(fn, "a draw from SetVertexShaderInput streams");
    Device& d = device(fn);
    if (c.fs_base != d.track.draw_thread && d.track.exact) {  // the tracking's premise: one thread draws
        d.track.exact = false;
        std::printf("qilin_run: D3D: a draw from a second thread (%08X): every texture and vertex run is compared each frame from now on\n", c.fs_base);
    }
    Vertices v = take_vertices();
    v.count = count;
    const auto sl = slots(c, fn);
    uint32_t streams_done = 0;  // streams taken from the vertex arena
    for (uint32_t n = 0; n < 16; ++n) {
        if (!sl[n].bytes) continue;
        const uint32_t entry = g_stream_table + 12 * sl[n].stream;
        const uint32_t stride = ld(c, entry), vb = ld(c, entry + 8);
        if (!vb) unmodelled(fn, strf("vertex attribute %u reads stream %u, which has no buffer", n, sl[n].stream));
        const uint32_t stream_at = ld(c, vb + 4) + ld(c, entry + 4) + stride * (base + first);
        if (streams_done & (1u << sl[n].stream)) continue;
        if (stream_from_arena(c, d, sl, sl[n].stream, ld(c, vb + 4), stream_at, stride, count, v)) {
            streams_done |= 1u << sl[n].stream;
            continue;
        }
        const uint32_t at = stream_at + sl[n].offset;
        v.mask |= 1u << n;
        v.attr[n].resize(size_t(count) * 4);
        if (!count) continue;
        // The whole run, checked once (as the byte loads it replaces were), then read in place.
        const uint64_t span = uint64_t(stride) * (count - 1) + sl[n].bytes;
        if (uint64_t(at) + span > 0x100000000ull) unmodelled(fn, strf("vertex attribute %u runs past 4 GB", n));
        rt::check(mem(c), at, span, 0);
        convert_attribute_run(mem(c).base + at, stride, count, sl[n].format, v.attr[n].data());
    }
    return v;
}

// Inline vertices (INLINE_ARRAY): whole vertices, the enabled attributes in
// hardware order, each its format's size.
Vertices inline_vertices(rt::Context& c, const char* fn, const std::vector<uint32_t>& dwords) {
    const auto sl = slots(c, fn);
    uint32_t stride = 0;
    for (const Slot& s : sl) stride += s.bytes;
    if (!stride || stride % 4) unmodelled(fn, strf("inline vertices of %u bytes", stride));
    Vertices v = take_vertices();
    v.count = uint32_t(dwords.size() * 4 / stride);
    const auto* bytes = reinterpret_cast<const uint8_t*>(dwords.data());
    for (uint32_t n = 0, off = 0; n < 16; ++n) {
        if (!sl[n].bytes) continue;
        v.mask |= 1u << n;
        v.attr[n].resize(size_t(v.count) * 4);
        convert_attribute_run(bytes + off, stride, v.count, sl[n].format, v.attr[n].data());
        off += sl[n].bytes;
    }
    return v;
}

// NV2A primitives (D3DPRIMITIVETYPE has the same numbers) as Vulkan's:
// loops, fans, quads, quad strips and polygons become indexed lists.
gfx::Primitive convert_primitive(const char* fn, uint32_t prim, std::vector<uint32_t>& seq, bool& indexed) {
    // The converted list is built in a buffer kept from the last draw, which
    // takes the old sequence's buffer in turn: no allocation per draw.
    thread_local std::vector<uint32_t> t_converted;
    std::vector<uint32_t> out = std::move(t_converted);
    out.clear();
    const size_t n = seq.size();
    auto done = [&] {
        t_converted = std::move(seq);
        seq = std::move(out);
        indexed = true;
    };
    // Kinds Vulkan draws as they are hand the buffer back unused (before,
    // it went with `out`, and the next fan or quad list allocated anew).
    auto as_is = [&](gfx::Primitive p) {
        t_converted = std::move(out);
        return p;
    };
    switch (prim) {
        case 1: return as_is(gfx::Primitive::Points);
        case 2: return as_is(gfx::Primitive::Lines);
        case 4: return as_is(gfx::Primitive::LineStrip);
        case 5: return as_is(gfx::Primitive::Triangles);
        case 6: return as_is(gfx::Primitive::TriangleStrip);
        case 3:
            for (size_t i = 0; i < n && n >= 2; ++i) out.push_back(seq[i]), out.push_back(seq[(i + 1) % n]);
            done();
            return gfx::Primitive::Lines;
        case 7: case 10:
            for (size_t i = 1; i + 1 < n; ++i) out.insert(out.end(), {seq[0], seq[i], seq[i + 1]});
            break;
        case 8:
            for (size_t i = 0; i + 3 < n; i += 4) out.insert(out.end(), {seq[i], seq[i + 1], seq[i + 2], seq[i], seq[i + 2], seq[i + 3]});
            break;
        case 9:
            for (size_t i = 0; i + 3 < n; i += 2)
                out.insert(out.end(), {seq[i], seq[i + 1], seq[i + 3], seq[i], seq[i + 3], seq[i + 2]});
            break;
        default: unmodelled(fn, strf("primitive type %u", prim));
    }
    done();
    return gfx::Primitive::Triangles;
}

// Four independent lanes over 32-byte blocks (a serial chain of multiplies
// is bound by their latency; the lanes overlap), folded into h, then the
// rest 8 bytes at a time.
uint64_t hash_bytes(const uint8_t* p, size_t n, uint64_t h = 0x9E3779B97F4A7C15ull) {
    size_t i = 0;
    if (n >= 64) {
        uint64_t lane[4] = {h, h ^ 0x632BE59BD9B4E019ull, h ^ 0x85EBCA77C2B2AE63ull, h ^ 0x27D4EB2F165667C5ull};
        for (; i + 32 <= n; i += 32)
            for (int k = 0; k < 4; ++k) {
                uint64_t w;
                std::memcpy(&w, p + i + 8 * k, 8);
                lane[k] = (lane[k] ^ w) * 0xFF51AFD7ED558CCDull;
                lane[k] ^= lane[k] >> 32;
            }
        for (int k = 0; k < 4; ++k) h = (h ^ lane[k]) * 0xC4CEB9FE1A85EC53ull, h ^= h >> 29;
    }
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 32;
    }
    for (; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h ^ n;
}

// A byte over 255 as a float, from a table (the same values: about twenty
// colours a draw, four divisions each, were 1.6% of GBTGhoulies' game thread).
const std::array<float, 256> kByteFloat = [] {
    std::array<float, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) t[i] = float(i) / 255.0f;
    return t;
}();
void color_to_float(uint32_t argb, float* out) {
    out[0] = kByteFloat[argb >> 16 & 0xFF], out[1] = kByteFloat[argb >> 8 & 0xFF], out[2] = kByteFloat[argb & 0xFF];
    out[3] = kByteFloat[argb >> 24];
}

gfx::BlendFactor blend_factor(const char* fn, uint32_t v) {
    switch (v) {
        case 0: return gfx::BlendFactor::Zero;
        case 1: return gfx::BlendFactor::One;
        case 0x300: return gfx::BlendFactor::SrcColor;
        case 0x301: return gfx::BlendFactor::OneMinusSrcColor;
        case 0x302: return gfx::BlendFactor::SrcAlpha;
        case 0x303: return gfx::BlendFactor::OneMinusSrcAlpha;
        case 0x304: return gfx::BlendFactor::DstAlpha;
        case 0x305: return gfx::BlendFactor::OneMinusDstAlpha;
        case 0x306: return gfx::BlendFactor::DstColor;
        case 0x307: return gfx::BlendFactor::OneMinusDstColor;
        case 0x308: return gfx::BlendFactor::SrcAlphaSaturate;
        case 0x8001: return gfx::BlendFactor::ConstantColor;
        case 0x8002: return gfx::BlendFactor::OneMinusConstantColor;
        case 0x8003: return gfx::BlendFactor::ConstantAlpha;
        case 0x8004: return gfx::BlendFactor::OneMinusConstantAlpha;
        default: unmodelled(fn, strf("blend factor %#x", v));
    }
}
gfx::BlendOp blend_op(const char* fn, uint32_t v) {
    switch (v) {
        case 0x8006: return gfx::BlendOp::Add;
        case 0x800A: return gfx::BlendOp::Subtract;
        case 0x800B: return gfx::BlendOp::ReverseSubtract;
        case 0x8007: return gfx::BlendOp::Min;
        case 0x8008: return gfx::BlendOp::Max;
        default: unmodelled(fn, strf("blend operation %#x", v));
    }
}
gfx::Compare compare(const char* fn, uint32_t v) {
    if (v < 0x200 || v > 0x207) unmodelled(fn, strf("compare function %#x", v));
    return gfx::Compare(v - 0x200);
}
gfx::StencilOp stencil_op(const char* fn, uint32_t v) {
    switch (v) {
        case 0x1E00: return gfx::StencilOp::Keep;
        case 0: return gfx::StencilOp::Zero;
        case 0x1E01: return gfx::StencilOp::Replace;
        case 0x1E02: return gfx::StencilOp::IncrementClamp;
        case 0x1E03: return gfx::StencilOp::DecrementClamp;
        case 0x150A: return gfx::StencilOp::Invert;
        case 0x8507: return gfx::StencilOp::IncrementWrap;
        case 0x8508: return gfx::StencilOp::DecrementWrap;
        default: unmodelled(fn, strf("stencil operation %#x", v));
    }
}

// D3D's render states this needs (XDK 5659 numbering).
enum Rs : uint32_t {
    kRsPsConstant0 = 10, kRsPsConstant1 = 18, kRsPsAlphaOutputs = 26, kRsPsRgbInputs = 34, kRsPsCompareMode = 42,
    kRsPsFinalC0 = 43, kRsPsFinalC1 = 44, kRsPsRgbOutputs = 45, kRsPsCombinerCount = 53, kRsPsDotMapping = 55, kRsPsInputTexture = 56,
    kRsZFunc = 57, kRsAlphaFunc = 58, kRsAlphaBlendEnable = 59, kRsAlphaTestEnable = 60, kRsAlphaRef = 61, kRsSrcBlend = 62,
    kRsDestBlend = 63, kRsZWriteEnable = 64, kRsColorWriteEnable = 67, kRsStencilZFail = 68, kRsStencilPass = 69, kRsStencilFunc = 70,
    kRsStencilRef = 71, kRsStencilMask = 72, kRsStencilWriteMask = 73, kRsBlendOp = 74, kRsBlendColor = 75,
    kRsPsTextureModes = 136, kRsFogColor = 138, kRsFillMode = 139, kRsBackFillMode = 140, kRsZEnable = 143, kRsStencilEnable = 144, kRsStencilFail = 145, kRsCullMode = 147,
    kRsZBias = 149, kRsLogicOp = 150, kRsMultiSampleAntiAlias = 152, kRsLineWidth = 157,
    kRsShadeMode = 66, kRsPolygonOffsetZSlopeScale = 77, kRsPolygonOffsetZOffset = 78, kRsPointOffsetEnable = 79,
    kRsWireFrameOffsetEnable = 80, kRsSolidOffsetEnable = 81, kRsWrap0 = 98,
};

// A texture stage's texture, decoded and uploaded once (and again when its
// texels change; they're compared once a frame, and again after a lock).
const Device::CachedTexture* target_texture(rt::Context& c, Device& d, uint32_t tex);
const Device::CachedTexture* depth_texture(rt::Context& c, Device& d, uint32_t tex);

// A texture's shape by its format and size words, through a small cache of
// the pairs seen last (a draw's textures are nearly always the last draw's;
// GBTGhoulies').
const gfx::TextureShape& texture_shape_of(const char* fn, uint32_t format, uint32_t size) {
    struct Entry {
        uint32_t format = 0, size = 0;
        bool valid = false;
        gfx::TextureShape shape;
    };
    thread_local std::array<Entry, 32> cache;
    Entry& e = cache[(format * 0x9E3779B1u ^ size * 0x85EBCA6Bu) >> 27];
    if (!e.valid || e.format != format || e.size != size) {
        std::string why;
        gfx::TextureShape shape;
        if (!gfx::texture_shape(format, size, &shape, &why)) unmodelled(fn, why);
        e = {format, size, true, shape};
    }
    return e.shape;
}

// d.textures[key] through a small cache of the keys looked up last: its
// references last until sweep_textures drops any (GBTGhoulies').
Device::CachedTexture& cached_texture(Device& d, uint64_t key) {
    struct Entry {
        uint64_t device = 0, key = 0, dropped = 0;
        Device::CachedTexture* texture = nullptr;
    };
    thread_local std::array<Entry, 64> cache;
    Entry& e = cache[(key ^ key >> 23 ^ key >> 41) & 63];
    if (e.device != d.serial || e.key != key || e.dropped != d.textures_dropped) e = {d.serial, key, d.textures_dropped, &d.textures[key]};
    return *e.texture;
}

// Textures not drawn lately leave the GPU, and their copies of the texels
// the host's memory: they were kept for the whole session, so every trail
// and scene visited, every frame of a movie at a new address and every step
// of an animated palette stayed in both. After 10 seconds at 60 frames a
// second, those whose memory was written or freed since they were drawn
// (mostly gone for good) and those decoded through a palette; after two
// minutes, any. One drawn again is decoded again, as at its first draw.
constexpr uint32_t kStaleTextureSwaps = 600, kIdleTextureSwaps = 7200;
// The system is short of memory: the pictures kept only to be at hand go, and
// the textures nothing has drawn for a second (at 60 frames a second), decoded
// again when something does. (The Simpsons: Road Rage's.)
void give_memory_back(Device& d) {
    const size_t given = d.packs.low_memory();
    const size_t gone = std::erase_if(d.textures, [&](const auto& entry) {
        const Device::CachedTexture& t = entry.second;
        if (d.swaps - t.used <= 60) return false;
        if (t.id) d.renderer->destroy_texture(t.id);
        return true;
    });
    if (gone) ++d.textures_dropped;
    std::printf("qilin_run: the system is short of memory: %zu MB of texture packs' pictures and %zu textures given back\n", given >> 20, gone);
    std::fflush(stdout);
}
void sweep_textures(Device& d) {
    const size_t erased = std::erase_if(d.textures, [&](const auto& entry) {
        const Device::CachedTexture& t = entry.second;
        const uint32_t idle = d.swaps - t.used;
        if (idle <= kStaleTextureSwaps) return false;
        if (idle <= kIdleTextureSwaps && !t.palettized && texture_since(d, t.data, t.texels.size(), t.seen) == Since::Same) return false;
        if (t.id) d.renderer->destroy_texture(t.id);
        return true;
    });
    if (erased) ++d.textures_dropped;
}

// A palettized (P8) texture reads the stage's palette, which the device
// keeps at +0xF88 (set_palette; inline in the sister's build): 256
// A8R8G8B8 entries at most (D3DPalette's size code: 256 >> code), part of
// what the cached texture is made from. Kept per stage with its hash, made
// again only when its bytes differ (The Simpsons: Road Rage's).
const Device::CachedTexture* stage_texture(rt::Context& c, Device& d, const char* fn, uint32_t tex, uint32_t stage) {
    if (const Device::CachedTexture* t = target_texture(c, d, tex)) return t;
    if (const Device::CachedTexture* t = depth_texture(c, d, tex)) return t;
    const uint32_t format = ld(c, tex + 12), size = ld(c, tex + 16), data = ld(c, tex + 4);
    const gfx::TextureShape& shape = texture_shape_of(fn, format, size);
    if (size_t(data) + shape.bytes > c.mem_size) unmodelled(fn, strf("a texture past the end of memory (%08X)", data));
    const uint8_t* palette = nullptr;
    uint64_t palette_hash = 0;
    if (shape.palettized) {
        const uint32_t pal = ld(c, g_device_storage + 0xF88 + 4 * stage);
        if (!pal) unmodelled(fn, strf("a palettized texture on stage %u with no palette", stage));
        const uint32_t entries = 256u >> ((ld(c, pal) >> 30) & 3), pdata = ld(c, pal + 4);
        const size_t bytes = size_t(entries) * 4;
        if (uint64_t(pdata) + bytes > c.mem_size) unmodelled(fn, "a palette outside guest memory");
        Device::StagePalette& cached = d.stage_palettes[stage & 3];
        if (cached.entries != entries || std::memcmp(cached.bytes.data(), c.mem + pdata, bytes) != 0) {
            std::memcpy(cached.bytes.data(), c.mem + pdata, bytes);
            std::memset(cached.bytes.data() + bytes, 0, cached.bytes.size() - bytes);
            cached.entries = entries;
            cached.hash = hash_bytes(cached.bytes.data(), cached.bytes.size()) | 1;
        }
        palette = cached.bytes.data();
        palette_hash = cached.hash;
    }
    constexpr size_t kPaletteBytes = 256 * 4;
    const uint64_t key = (uint64_t(data) << 32 ^ uint64_t(format) * 0x9E3779B1u ^ size) + palette_hash * 31;
    Device::CachedTexture& e = cached_texture(d, key);
    e.used = d.swaps;
    const uint8_t* texels = c.mem + data;
    const Since since = texture_since(d, data, shape.bytes, e.id ? e.seen : 0);
    // Texture packs: decoded again when the packs have changed since it was
    // last (or it is a replacement and they're off now), or its replacement
    // has been read since (texture_packs.hpp).
    const bool packs_again = e.id && ((e.pack_generation != d.packs.generation() && (d.packs.active() || e.pack_replaced)) ||
                                      (!e.pack_waiting.empty() && d.packs.ready(e.pack_waiting)));
    // (Each frame where the tracking can't say, and again within it after a
    // lock: the CPU's new texels are for the draws after the lock.)
    const bool checked_this_frame = e.id && e.checked == d.swaps && e.checked_epoch == d.memory_epoch;
    if (!packs_again && (since == Since::Same || (since == Since::EachFrame && checked_this_frame))) {
        if (since == Since::Same && check_tracking() && std::memcmp(e.texels.data(), texels, shape.bytes) != 0)
            tracking_missed(d, "a texture", data);
        return &e;
    }
    const bool same = !packs_again && e.id && e.texels.size() == shape.bytes && std::memcmp(e.texels.data(), texels, shape.bytes) == 0;
    if (!same) {
        // DXT blocks go to the GPU as they are where it samples BC1-3 (a
        // quarter or an eighth of the memory, and no decoding here).
        gfx::TextureData t = shape.compressed && shape.depth == 1 && d.renderer->takes_blocks()
                                 ? gfx::texture_blocks(shape, texels)
                                 : gfx::decode_texture(shape, texels, palette);
        // Texture packs: a 2D texture the hardware addresses by normalised
        // coordinates (not a cube, volume or linear one), by the hash of its
        // texels, header words and palette: drawn as its replacement once
        // that is ready, else dumped (once) if dumping is on.
        e.pack_generation = d.packs.generation(), e.pack_waiting.clear(), e.pack_replaced = false, e.level_shift = 0;
        if (e.id && !packs_again) e.pack_churn = d.swaps - e.pack_changed <= 30 ? e.pack_churn + 1 : 0, e.pack_changed = d.swaps;
        if (d.packs.active() && t.faces == 1 && t.depth == 1 && !t.linear) {
            const std::string name =
                pack_name(t.width, t.height, pack_key(pack_bytes_hash(texels, shape.bytes), format, size, palette ? pack_bytes_hash(palette, kPaletteBytes) : 0));
            if (d.packs.has(name)) {
                const PackImage* p = d.packs.replacement(name, t.levels > 1);
                if (p && std::max(p->width, p->height) > d.renderer->max_texture_size()) {
                    // Larger than the GPU makes: the game's own texture, said once.
                    static std::set<std::string> said;
                    if (said.insert(name).second)
                        std::printf("qilin_run: texture pack: %s is %ux%u, larger than this graphics card's %u: the game's own texture is drawn\n",
                                    name.c_str(), p->width, p->height, d.renderer->max_texture_size());
                } else if (p) {
                    // (Every level, one after the other, as TextureData lays them out.)
                    if (p->levels > 1)
                        e.level_shift = int32_t(std::bit_width(std::max(p->width, p->height))) - int32_t(std::bit_width(std::max(t.width, t.height)));
                    t = gfx::TextureData{};
                    t.width = p->width, t.height = p->height, t.levels = p->levels;
                    t.rgba.resize(p->pixels.size() * 4);
                    std::memcpy(t.rgba.data(), p->pixels.data(), t.rgba.size());
                    e.pack_replaced = true;
                } else {
                    e.pack_waiting = name;
                }
            } else if (e.pack_churn < 3 && d.packs.want_dump(name)) {
                const gfx::TextureData im = t.blocks == gfx::Blocks::None ? gfx::TextureData{} : gfx::decode_texture(shape, texels);
                const std::vector<uint8_t>& rgba = t.blocks == gfx::Blocks::None ? t.rgba : im.rgba;
                std::vector<uint32_t> first(size_t(t.width) * t.height);
                std::memcpy(first.data(), rgba.data(), first.size() * 4);
                d.packs.dump(name, t.width, t.height, std::move(first));
            }
        }
        e.dims = t.dims(), e.linear = t.linear, e.width = t.width, e.height = t.height, e.depth = t.depth;
        e.data = data, e.palettized = shape.palettized;
        // Changed texels (a video frame, say) go into the image it has, handed
        // over without another copy of them on the way to the render thread.
        e.id = d.renderer->give_texture(e.id, std::move(t));
        // QILIN_DUMP_TEXTURES=<folder>: each texture's first face and level as
        // it's uploaded, decoded here, as <texel address>_<format>.pam.
        if (static const char* dir = std::getenv("QILIN_DUMP_TEXTURES"); dir && *dir && e.texels.empty()) {
            const gfx::TextureData im = gfx::decode_texture(shape, texels, palette);
            if (FILE* f = std::fopen(strf("%s/%08X_%02X.pam", dir, data, shape.color_format).c_str(), "wb")) {
                std::fprintf(f, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", im.width, im.height);
                std::fwrite(im.rgba.data(), 1, size_t(im.width) * im.height * 4, f);
                std::fclose(f);
            }
        }
        e.texels.assign(texels, texels + shape.bytes);
    }
    e.checked = d.swaps, e.checked_epoch = d.memory_epoch;
    e.seen = seen_now(d, since);
    return &e;
}

gfx::SamplerDesc stage_sampler(rt::Context& c, const char* fn, uint32_t stage, const Device::CachedTexture& t, uint32_t levels) {
    auto ts = [&](uint32_t i) { return ld(c, g_texture_state + 4 * (32 * stage + i)); };
    auto address = [&](uint32_t v) {
        switch (v) {
            case 1: return gfx::Address::Wrap;
            case 2: return gfx::Address::Mirror;
            case 3: case 5: return gfx::Address::Clamp;
            case 4: return gfx::Address::Border;
            default: unmodelled(fn, strf("texture address mode %u", v));
        }
    };
    auto filter = [](uint32_t v) { return v >= 2 ? gfx::Filter::Linear : gfx::Filter::Nearest; };
    gfx::SamplerDesc s;
    s.u = address(ts(0)), s.v = address(ts(1)), s.w = address(ts(2));
    if (t.linear) s.u = s.v = s.w = gfx::Address::Clamp;  // the hardware only clamps linear textures
    s.mag = filter(ts(3)), s.min = filter(ts(4));
    s.mipmaps = ts(5) != 0 && levels > 1;
    s.mip = ts(5) >= 2 ? gfx::Filter::Linear : gfx::Filter::Nearest;
    s.max_level = levels ? levels - 1 : 0;
    // A texture pack's replacement, larger: down to the size the game's own
    // levels end at, not as many levels down from its own size (a 256x256
    // texture of three levels ends at 64x64; its 2048x2048 replacement ended
    // at 512x512 and shimmered in the distance). D3DTSS_MAXMIPLEVEL the same
    // size as the game's level it names.
    const int32_t shift = t.level_shift;
    if (shift) s.max_level = uint32_t(std::clamp(int32_t(s.max_level) + shift, 0, 15));
    s.min_level = s.mipmaps ? uint32_t(std::min<int64_t>(std::max<int64_t>(int64_t(ts(7)) + shift, 0), s.max_level)) : 0;  // D3DTSS_MAXMIPLEVEL: the most detailed level sampled
    s.lod_bias = std::bit_cast<float>(ts(6));
    s.border = ts(29);
    return s;
}

// The derived state the original computes for the GPU, at draw time: the
// viewport's screen-space scale and offset (0x1710E0, which the vertex
// program reads as c-38 and c-37), from the viewport, the multisample
// scale, the screen-space offset and the depth scale.
void viewport_constants(rt::Context& c, float scale[4], float offset[4]) {
    const uint32_t dev = g_device_storage;
    auto f = [&](uint32_t a) { return std::bit_cast<float>(ld(c, a)); };
    auto i2f = [&](uint32_t a) { return float(ld(c, a)); };  // fild of an unsigned field
    const float sx = f(dev + 0x958), sy = f(dev + 0x95C), zscale = f(dev + 0x944);
    float ox = i2f(dev + 0xED0) * sx + f(dev + 0xEE8);
    float oy = i2f(dev + 0xED4) * sy + f(dev + 0xEEC);
    if ((ld(c, dev + 8) & 0x8000) && ld(c, g_render_state + 4 * kRsMultiSampleAntiAlias)) ox -= 0.5f, oy -= 0.5f;
    const float hw = i2f(dev + 0xED8) * sx * 0.5f, hh = i2f(dev + 0xEDC) * sy * -0.5f;
    const float minz = f(dev + 0xEE0), maxz = f(dev + 0xEE4);
    scale[0] = hw, scale[1] = hh, scale[2] = (maxz - minz) * zscale, scale[3] = 0;
    offset[0] = hw + ox, offset[1] = -hh + oy, offset[2] = minz * zscale, offset[3] = 0;
}

// ---------------------------------------------------------------- render targets
uint64_t hash_bytes(const uint8_t* p, size_t n, uint64_t h);
std::pair<uint32_t, uint32_t> surface_size(const rt::Context& c, uint32_t surf);

// ---------------------------------------------------------------- CPU frames
// The Xbox's frame buffers are memory like any surface's: a title can lock
// one and read or write its pixels. Here the pixels are the renderer's
// images, so a lock (D3D_BlockOnResource) copies the image into guest
// memory, as the CPU would find it, and keeps a hash of it. Before the next
// draw or clear, at Swap, and while the title waits without drawing (the
// idle hook, at most every 16 ms), guest memory that changed is copied back
// into the image, and a changed front buffer is shown again. A frame buffer
// is watched until the Swap after its lock.
uint32_t surface_pitch(const rt::Context& c, uint32_t surf) { return ((ld(c, surf + 16) >> 24) + 1) * 64; }
// A frame buffer the CPU reads or writes: its memory and pitch, checked as
// the other surface paths check theirs (a pitch narrower than a row or rows
// past the end of guest memory stop, named, instead of reaching host memory).
std::pair<uint32_t, uint32_t> cpu_frame_memory(const rt::Context& c, const Device& d, uint32_t index, uint32_t width, uint32_t height) {
    const uint32_t surf = d.frame_buffers[index], data = ld(c, surf + 4), pitch = surface_pitch(c, surf);
    if (pitch < uint64_t(width) * 4 || uint64_t(data) + uint64_t(pitch) * height > c.mem_size)
        unmodelled("the frame buffer", strf("%ux%u at %08X, pitch %u, outside guest memory", width, height, data, pitch));
    return {data, pitch};
}
uint64_t cpu_frame_hash(const rt::Context& c, const Device& d, uint32_t index) {
    const auto [data, pitch] = cpu_frame_memory(c, d, index, d.width, d.height);
    return hash_bytes(c.mem + data, size_t(pitch) * d.height);
}
void cpu_frame_to_guest(rt::Context& c, Device& d, uint32_t index) {
    const gfx::Image im = d.renderer->read_frame_buffer(index);
    if (im.rgba.empty()) return;  // no memory to read it back: the game's copy stays as it was
    const auto [data, pitch] = cpu_frame_memory(c, d, index, im.width, im.height);
    for (uint32_t y = 0; y < im.height; ++y)
        for (uint32_t x = 0; x < im.width; ++x) {
            const uint8_t* p = &im.rgba[(size_t(y) * im.width + x) * 4];
            uint8_t* q = c.mem + data + size_t(y) * pitch + size_t(x) * 4;
            q[0] = p[2], q[1] = p[1], q[2] = p[0], q[3] = p[3];  // B, G, R, A in memory
        }
    track_write(d, data, uint64_t(pitch) * im.height, false, false);  // (a texture or run over it sees the frame)
    const uint64_t h = cpu_frame_hash(c, d, index);
    for (auto& f : d.cpu_frames)
        if (f.index == index) return void(f.hash = h);
    d.cpu_frames.push_back({index, h});
}
void flush_cpu_frames(rt::Context& c, Device& d) {
    for (auto& f : d.cpu_frames) {
        const uint64_t h = cpu_frame_hash(c, d, f.index);
        if (h == f.hash) continue;
        f.hash = h;
        const auto [data, pitch] = cpu_frame_memory(c, d, f.index, d.width, d.height);
        gfx::Image im{d.width, d.height, std::vector<uint8_t>(size_t(d.width) * d.height * 4)};
        for (uint32_t y = 0; y < d.height; ++y)
            for (uint32_t x = 0; x < d.width; ++x) {
                const uint8_t* q = c.mem + data + size_t(y) * pitch + size_t(x) * 4;
                uint8_t* p = &im.rgba[(size_t(y) * d.width + x) * 4];
                p[0] = q[2], p[1] = q[1], p[2] = q[0], p[3] = q[3];
            }
        d.renderer->write_frame_buffer(f.index, im);
        if (f.index == d.renderer->front_index()) d.renderer->show_front();
    }
}

// Points the renderer at the device's render target before a draw or clear,
// and returns its size: the back buffer, or a texture's surface (made a
// render target the first time). Drawing into the front buffer and other
// formats stop the runtime.
// A 32-bit texture's texels (A8R8G8B8 or X8R8G8B8, swizzled or linear)
// as an image, and back.
uint32_t texel_offset(uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool linear, uint32_t pitch) {
    return linear ? y * pitch + x * 4 : gfx::swizzle_offset(x, y, 0, w, h, 1) * 4;
}
gfx::Image guest_image(const rt::Context& c, uint32_t data, uint32_t w, uint32_t h, bool linear, uint32_t pitch) {
    if (!SurfaceMemory{w, h, pitch, linear}.fits(data, c.mem_size))
        unmodelled("D3D surface upload", "a surface layout outside guest memory");
    gfx::Image im;
    im.width = w, im.height = h;
    im.rgba.resize(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t* p = c.mem + data + texel_offset(x, y, w, h, linear, pitch);
            uint8_t* o = &im.rgba[(size_t(y) * w + x) * 4];
            o[0] = p[2], o[1] = p[1], o[2] = p[0], o[3] = p[3];
        }
    return im;
}
void image_to_guest(rt::Context& c, uint32_t data, bool linear, uint32_t pitch, const gfx::Image& im) {
    if (!SurfaceMemory{im.width, im.height, pitch, linear}.fits(data, c.mem_size))
        unmodelled("D3D surface readback", "a surface layout outside guest memory");
    for (uint32_t y = 0; y < im.height; ++y)
        for (uint32_t x = 0; x < im.width; ++x) {
            uint8_t* p = c.mem + data + texel_offset(x, y, im.width, im.height, linear, pitch);
            const uint8_t* i = &im.rgba[(size_t(y) * im.width + x) * 4];
            p[0] = i[2], p[1] = i[1], p[2] = i[0], p[3] = i[3];
        }
}

void read_target_to_guest(rt::Context& c, Device& d, uint32_t data, const Device::TargetTexture& t) {
    const gfx::Image pixels = d.renderer->read_render_target(t.texture.id);
    if (pixels.rgba.empty()) return;  // no memory to read it back: the game's copy stays as it was
    image_to_guest(c, data, t.texture.linear, t.pitch, pixels);
    // A cached sampling view may predate the render target. Record the
    // readback as a memory write without changing the resource's lock state.
    const SurfaceMemory layout{pixels.width, pixels.height, t.pitch, t.texture.linear};
    track_changed_pages(d.track, data & 0x0FFFFFFFu, layout.bytes());
    ++d.memory_epoch;
}

// A texture the GPU drew into, handed back to guest memory so the CPU can use its texels.
void hand_back_target(rt::Context& c, Device& d, uint32_t data) {
    auto it = d.targets.find(data);
    if (it == d.targets.end()) return;
    const Device::TargetTexture& t = it->second;
    if (trace_draws(d)) trace_line(strf("handback %u rt=%08X\n", d.swaps, data));
    read_target_to_guest(c, d, data, t);
    d.renderer->destroy_texture(t.texture.id);
    d.targets.erase(it);
}

// The renderer's image for a texture's texels at `data` that the GPU draws
// or copies into (by the guest address of its texels), made the first
// time, and starting from (or taking again) what the guest's memory holds
// when the CPU has written it since: on the Xbox the GPU writes over the
// texture's memory.
uint64_t surface_hash(const rt::Context& c, uint32_t data, uint32_t w, uint32_t h, bool linear, uint32_t pitch) {
    const SurfaceMemory layout{w, h, pitch, linear};
    if (!layout.fits(data, c.mem_size)) unmodelled("D3D surface tracking", "a surface layout outside guest memory");
    uint64_t hash = 0x9E3779B97F4A7C15ull;
    layout.rows(c.mem + data, [&](const uint8_t* row, size_t bytes) { hash = hash_bytes(row, bytes, hash); });
    return hash;
}

uint64_t target_guest_hash(const rt::Context& c, uint32_t data, const Device::TargetTexture& t) {
    return surface_hash(c, data, t.texture.width, t.texture.height, t.texture.linear, t.pitch);
}

Device::TargetTexture& texture_target(rt::Context& c, Device& d, uint32_t data, uint32_t w, uint32_t h, uint32_t fmt, uint32_t pitch) {
    Device::TargetTexture& t = d.targets[data];
    const bool linear = fmt == kFmtLinA8R8G8B8 || fmt == kFmtLinX8R8G8B8;
    const bool recreate = !t.texture.id || t.texture.width != w || t.texture.height != h || t.format != fmt || (linear && t.pitch != pitch);
    if (recreate && t.texture.id) {
        // A new view of the same storage must start with the previous target's
        // bytes, unless the guest has already put new pixels there.
        if (!t.guest_current && target_guest_hash(c, data, t) == t.guest) read_target_to_guest(c, d, data, t);
        d.renderer->destroy_texture(t.texture.id);
    }
    // Compared once a frame, or not even that while no write event has come
    // over its memory since (the tracking, as for textures; GBTGhoulies').
    const Since since = texture_since(d, data, SurfaceMemory{w, h, pitch, linear}.bytes(), recreate ? 0 : t.seen);
    const bool compare = recreate || surface_compared(d, since, t.checked_swap, t.checked_epoch);
    if (!compare && since == Since::Same && t.checked_swap != d.swaps && check_tracking() && surface_hash(c, data, w, h, linear, pitch) != t.guest)
        tracking_missed(d, "a drawn texture", data);
    const uint64_t guest = compare ? surface_hash(c, data, w, h, linear, pitch) : t.guest;
    if (recreate) {
        // Its memory was a depth surface: that's over (as apply_target, the other way round).
        if (auto old = d.depth_targets.find(data); old != d.depth_targets.end()) {
            if (trace_draws(d)) trace_line(strf("dropped %u depth=%08X now colour\n", d.swaps, data));
            d.renderer->destroy_texture(old->second.id);
            if (old->second.packed.id) d.renderer->destroy_texture(old->second.packed.id);
            d.depth_targets.erase(old);
        }
        t.texture = {};
        t.texture.id = d.renderer->create_render_target(w, h);
        t.texture.width = w, t.texture.height = h, t.texture.dims = 2;
        t.texture.linear = linear;
        t.format = fmt;
        t.pitch = pitch;
        t.guest = ~guest;  // so its image starts as the memory's texels (below)
    }
    // The texels the image starts from, or that the CPU wrote since the GPU
    // last drew: on the Xbox the GPU draws over the texture's memory.
    if (t.guest != guest) {
        if (trace_draws(d)) trace_line(strf("upload %u rt=%08X id=%u\n", d.swaps, data, t.texture.id));
        d.renderer->write_render_target(t.texture.id, guest_image(c, data, w, h, linear, pitch));
        t.guest_current = true;
    }
    t.guest = guest;
    if (compare) t.seen = seen_now(d, since);
    t.checked_swap = d.swaps, t.checked_epoch = d.memory_epoch;
    return t;
}

std::pair<uint32_t, uint32_t> apply_target(rt::Context& c, Device& d, const char* fn) {
    if (!d.cpu_frames.empty()) flush_cpu_frames(c, d);
    const uint32_t target = ld(c, g_device_storage + kDevRenderTarget), depth = ld(c, g_device_storage + kDevDepth);
    // The back buffer takes the depth surface asked for too (GBTGhoulies'
    // 0.49.0): none when the game set none, the device's own (whatever its
    // format), or another surface's, found below as for a texture.
    const bool back = target == d.frame_buffers[d.renderer->back_index()];
    if (back && (!depth || depth == d.depth)) {
        d.renderer->set_render_target(0, depth ? gfx::Renderer::kDeviceDepth : 0);
        return {d.width, d.height};
    }
    for (uint32_t fb : d.frame_buffers)
        if (fb == target && !back) unmodelled(fn, "drawing into the front buffer");
    const uint32_t format = ld(c, target + 12), fmt = (format >> 8) & 0xFF;
    if (!back && fmt != kFmtA8R8G8B8 && fmt != kFmtX8R8G8B8 && fmt != kFmtLinA8R8G8B8 && fmt != kFmtLinX8R8G8B8)
        unmodelled(fn, strf("rendering into a surface of format %#x", fmt));
    const auto [w, h] = back ? std::pair<uint32_t, uint32_t>{d.width, d.height} : surface_size(c, target);
    // The depth buffer with it, at least its size (as D3D requires): the
    // device's is the renderer's own; another D24S8 surface gets a depth
    // target of its own, made the first time, by the guest address of its
    // data. What a depth surface holds isn't in guest memory: a title that
    // reads or writes one with the CPU isn't modelled.
    uint32_t depth_id = 0;
    if (depth) {
        const auto [dw, dh] = surface_size(c, depth);
        const uint32_t dfmt = (ld(c, depth + 12) >> 8) & 0xFF;
        if (dw < w || dh < h || (dfmt != kFmtD24S8 && dfmt != kFmtLinD24S8))
            unmodelled(fn, strf("a depth buffer (%08X, %ux%u, format %#x) with %s as the render target (%ux%u)", depth, dw, dh, dfmt,
                                back ? "the back buffer" : "a texture", w, h));
        if (depth == d.depth) {
            depth_id = gfx::Renderer::kDeviceDepth;
        } else {
            const uint32_t ddata = ld(c, depth + 4);
            // Its memory was a texture the GPU drew into, or a frame copied
            // into one: that image isn't what it holds any more (the game
            // reuses memory a page turn's copy had for a depth surface).
            if (auto old = d.targets.find(ddata); old != d.targets.end()) {
                if (trace_draws(d)) trace_line(strf("dropped %u rt=%08X now depth\n", d.swaps, ddata));
                d.renderer->destroy_texture(old->second.texture.id);
                d.targets.erase(old);
            }
            Device::DepthTarget& dt = d.depth_targets[ddata];
            if (!dt.id || dt.width != dw || dt.height != dh) {
                if (dt.id) d.renderer->destroy_texture(dt.id);
                if (dt.packed.id) d.renderer->destroy_texture(dt.packed.id);
                dt = {};
                dt.id = d.renderer->create_depth_target(dw, dh), dt.width = dw, dt.height = dh;
                dt.checked_swap = ~0u;
            }
            // Its memory hashed as it's laid out: a linear one's rows at its
            // pitch (The Simpsons: Road Rage's).
            const bool linear_depth = dfmt == kFmtLinD24S8;
            const uint32_t depth_pitch = linear_depth ? ((ld(c, depth + 16) >> 24) + 1) * 64 : dw * 4;
            if (dt.linear != linear_depth || dt.pitch != depth_pitch) dt.checked_swap = ~0u, dt.seen = 0;
            dt.linear = linear_depth;
            dt.pitch = depth_pitch;
            ++dt.drawn;
            // Hashed again only after a write event over its own memory (as
            // drawn textures are), or once a frame where the tracking can't say.
            const SurfaceMemory layout{dw, dh, dt.pitch, dt.linear};
            if (const Since since = texture_since(d, ddata, layout.bytes(), dt.seen);
                dt.checked_swap == ~0u || surface_compared(d, since, dt.checked_swap, dt.checked_epoch)) {
                if (layout.fits(ddata, c.mem_size)) dt.guest = surface_hash(c, ddata, dw, dh, dt.linear, dt.pitch);
                dt.checked_swap = d.swaps, dt.checked_epoch = d.memory_epoch;
                dt.seen = seen_now(d, since);
            }
            depth_id = dt.id;
        }
    }
    if (back) {
        d.renderer->set_render_target(0, depth_id);
        return {w, h};
    }
    const uint32_t data = ld(c, target + 4);
    if (size_t(data) + size_t(w) * h * 4 > c.mem_size) unmodelled(fn, strf("a render target past the end of memory (%08X)", data));
    const bool linear = fmt == kFmtLinA8R8G8B8 || fmt == kFmtLinX8R8G8B8;
    const uint32_t pitch = linear ? ((ld(c, target + 16) >> 24) + 1) * 64 : w * 4;
    Device::TargetTexture& t = texture_target(c, d, data, w, h, fmt, pitch);
    d.renderer->set_render_target(t.texture.id, depth_id);
    return {w, h};
}

// A depth surface read as a 32-bit colour texture, or null. The renderer
// keeps a texture target's depth surface on the GPU (apply_target), not in
// guest memory; a draw that samples that memory as A8R8G8B8 (the game reads
// the depth of the scenes it renders into textures this way, through
// DOT_ZW, to write it into the depth and stencil buffer) gets the depth
// and stencil packed as the console's memory holds them, made again after
// the surface is drawn into. Memory the CPU wrote since (the surface freed
// and the memory reused) ends it.
const Device::CachedTexture* depth_texture(rt::Context& c, Device& d, uint32_t tex) {
    const uint32_t data = ld(c, tex + 4);
    auto it = d.depth_targets.find(data);
    if (it == d.depth_targets.end()) return nullptr;
    Device::DepthTarget& dt = it->second;
    const uint32_t format = ld(c, tex + 12), fmt = (format >> 8) & 0xFF;
    const bool linear = fmt == kFmtLinA8R8G8B8 || fmt == kFmtLinX8R8G8B8;
    if (!(linear || fmt == kFmtA8R8G8B8 || fmt == kFmtX8R8G8B8) || linear != dt.linear || ((format >> 16) & 0xF) > 1) return nullptr;
    const auto [w, h] = surface_size(c, tex);
    if (w > dt.width || h > dt.height) return nullptr;
    const SurfaceMemory layout{dt.width, dt.height, dt.pitch, dt.linear};
    const Since since = texture_since(d, data, layout.bytes(), dt.seen);
    if (surface_compared(d, since, dt.checked_swap, dt.checked_epoch)) {
        const bool cpu_wrote = !layout.fits(data, c.mem_size) || surface_hash(c, data, dt.width, dt.height, dt.linear, dt.pitch) != dt.guest;
        if (cpu_wrote) {  // the memory holds something else now
            if (trace_draws(d)) trace_line(strf("dropped %u depth=%08X\n", d.swaps, data));
            d.renderer->destroy_texture(dt.id);
            if (dt.packed.id) d.renderer->destroy_texture(dt.packed.id);
            d.depth_targets.erase(it);
            return nullptr;
        }
        dt.checked_swap = d.swaps, dt.checked_epoch = d.memory_epoch;
        dt.seen = seen_now(d, since);
    }
    if (!dt.packed.id || dt.packed.width != w || dt.packed.height != h) {
        if (dt.packed.id) d.renderer->destroy_texture(dt.packed.id);
        dt.packed = {};
        dt.packed.id = d.renderer->create_render_target(w, h);
        dt.packed.width = w, dt.packed.height = h, dt.packed.dims = 2;
        dt.packed_drawn = ~0ull;
    }
    dt.packed.linear = linear;
    if (dt.packed_drawn != dt.drawn) {
        if (!d.renderer->pack_depth(dt.id, dt.packed.id)) return nullptr;  // the device can't sample depth: the memory, as before
        if (trace_draws(d)) trace_line(strf("packed %u depth=%08X %ux%u\n", d.swaps, data, w, h));
        dt.packed_drawn = dt.drawn;
    }
    return &dt.packed;
}

// The renderer's image for a texture whose texels were last drawn by the
// GPU, or null (the guest memory is the texture).
const Device::CachedTexture* target_texture(rt::Context& c, Device& d, uint32_t tex) {
    const uint32_t data = ld(c, tex + 4);
    auto it = d.targets.find(data);
    if (it == d.targets.end()) return nullptr;
    Device::TargetTexture& t = it->second;
    const uint32_t format = ld(c, tex + 12), fmt = (format >> 8) & 0xFF;
    const auto [w, h] = surface_size(c, tex);
    const uint32_t pitch = ((ld(c, tex + 16) >> 24) + 1) * 64;
    const bool same_shape = fmt == t.format && w == t.texture.width && h == t.texture.height &&
                            (!t.texture.linear || pitch == t.pitch) && ((format >> 16) & 0xF) <= 1;
    const Since since = texture_since(d, data, SurfaceMemory{t.texture.width, t.texture.height, t.pitch, t.texture.linear}.bytes(), t.seen);
    const bool compare = !same_shape || surface_compared(d, since, t.checked_swap, t.checked_epoch);
    if (!compare && since == Since::Same && t.checked_swap != d.swaps && check_tracking() && target_guest_hash(c, data, t) != t.guest)
        tracking_missed(d, "a drawn texture", data);
    if (compare && target_guest_hash(c, data, t) != t.guest) {
        if (trace_draws(d)) trace_line(strf("dropped %u rt=%08X after guest write\n", d.swaps, data));
        d.renderer->destroy_texture(t.texture.id);
        d.targets.erase(it);
        return nullptr;
    }
    if (!same_shape && !t.guest_current) {
        // Decode the alias through guest memory, keeping the attachment alive
        // in case the draw still has it selected as its render target.
        read_target_to_guest(c, d, data, t);
        t.guest = target_guest_hash(c, data, t);
        t.guest_current = true;
    }
    if (compare) t.seen = same_shape ? seen_now(d, since) : 0;  // (read back above: written since)
    t.checked_swap = d.swaps, t.checked_epoch = d.memory_epoch;
    return same_shape ? &t.texture : nullptr;
}

// ---------------------------------------------------------------- the fixed-function vertex pipeline
// The NV2A's fixed-function transform, for what the game uses of it, as an
// NV2A vertex program the renderer translates like any other: the position
// through the composite of the world, view and projection transforms (in
// c0-c3 here, columns of World × View × Projection), then to screen space
// as D3D does for programs (c-38, c-37), and the colours and texture
// coordinates passed through. Lighting, vertex blending, fog, texture
// coordinate generation and texture transforms stop the runtime until
// they're modelled. Pre-transformed (XYZRHW) vertices take the original's
// own passthrough program instead (passthrough_constants).
constexpr uint32_t kDevTransforms = 0xC50;          // the device's matrices, 64 bytes each
constexpr uint32_t kRsFogEnable = 92, kRsFogTableMode = 93, kRsFogStart = 94, kRsFogEnd = 95, kRsFogDensity = 96, kRsRangeFogEnable = 97,
                   kRsLighting = 102, kRsVertexBlend = 137;
// The point states (D3DRS_POINTSIZE on, from 0x181D40): size, minimum,
// sprites, scaling, the attenuation's A, B and C, maximum.
constexpr uint32_t kRsPointSize = 116, kRsPointSizeMin = 117, kRsPointSpriteEnable = 118, kRsPointScaleEnable = 119,
                   kRsPointScaleA = 120, kRsPointScaleB = 121, kRsPointScaleC = 122, kRsPointSizeMax = 123;
constexpr uint32_t kTsTextureTransformFlags = 21, kTsTexCoordIndex = 28;
// The bump-environment states, in the order D3D pushes them to the GPU's
// matrix (method 0x1B28 on: entry k from state 22 + k), then the luminance
// scale and offset (0x1B38, 0x1B3C).
constexpr uint32_t kTsBumpEnvMat00 = 22, kTsBumpEnvLScale = 26, kTsBumpEnvLOffset = 27;
constexpr uint32_t kTsView = 0, kTsProjection = 1, kTsTexture0 = 2, kTsWorld = 6;

// A texture transform (D3DTSS_TEXTURETRANSFORMFLAGS) as the program does it:
// 0 none, 1 the matrix with D3DTTFF_COUNT2 or COUNT3 (the coordinates as
// they are), 2 and 3 D3DTTFF_PROJECTED with COUNT3 and COUNT4 (the last
// one divides, as the sampler divides by q). Anything else stops.
uint32_t texture_transform_mode(const char* fn, uint32_t stage, uint32_t flags, uint32_t input_size) {
    const uint32_t count = flags & 0xFF;
    if (!flags) return 0;
    if (flags & ~0x1FFu || count < 1 || count > 4) unmodelled(fn, strf("texture transform flags %#x on stage %u", flags, stage));
    if (input_size == 4 && !(flags & 0x100u)) unmodelled(fn, strf("a texture transform (flags %#x) of four-component coordinates on stage %u", flags, stage));
    if (!(flags & 0x100u)) {
        if (count == 1 || count == 4) unmodelled(fn, strf("texture transform flags %#x on stage %u", flags, stage));
        return 1;
    }
    if (count < 3) unmodelled(fn, strf("projected texture transform flags %#x on stage %u", flags, stage));
    return count == 3 ? 2 : 3;
}
// The coordinates' components (1-4) for set n of an FVF.
uint32_t fvf_tex_size(uint32_t fvf, uint32_t n) {
    constexpr uint32_t kSize[4] = {2, 3, 4, 1};
    return kSize[(fvf >> (16 + 2 * n)) & 3];
}

struct FixedFunction {
    gfx::vsh::Program program;
    uint64_t key = 0;
};

// ---------------------------------------------------------------- fixed-function lighting
// D3D 8's vertex lighting, in eye space, as the fixed-function program does
// it (fixed_function_program) with its constants (lighting_constants):
//   colour   = E + A × (Ga + Σ atten·spot·La) + D × Σ atten·spot·max(N·L, 0)·Ld
//   alpha    = D's alpha
//   specular = S × Σ atten·spot·Ls·(N·H)^P where N·L > 0 (D3DRS_SPECULARENABLE)
// E, A, D, S the emissive, ambient, diffuse and specular colour sources (the
// material's, or the vertex's diffuse or specular colour with
// D3DRS_COLORVERTEX, where the vertex has one), Ga D3DRS_AMBIENT, P the
// material's power, the sum over the enabled lights: directional, point and
// spot, attenuated by 1/(a0 + a1·d + a2·d²) and cut off beyond their range
// (not directional ones), spot lights by ((ρ − cos φ/2) / (cos θ/2 −
// cos φ/2))^falloff clamped to [0, 1]. H is the half vector between the
// direction to the light and to the viewer: with D3DRS_LOCALVIEWER the
// vertex's own (towards the eye), else (0, 0, −1), which is what this
// build's runtime writes for a directional light (0x171322: z − 1.0 before
// normalising; Microsoft's PC documentation writes +z). The GPU raises N·H
// to the power through a curve the runtime fits to P (0x16B380, method
// 0x9E0); here it is the power itself (LIT, clamped to ±128). Normals go
// through the inverse transpose of world × view, normalised with
// D3DRS_NORMALIZENORMALS; lights through the view. The results are clamped
// (the translator clamps its colour outputs).
//
// Two-sided lighting (D3DRS_TWOSIDEDLIGHTING) lights the back with the
// normal reversed, the back material (+0xF34), D3DRS_BACKAMBIENT and the
// back sources, into oB0 and oB1, which the pixel stage takes for
// triangles facing away (D3DRS_FRONTFACE's winding is the front: this
// build's SetRenderState_FrontFace writes it to the GPU as it is, 0x1690F0).
// Vertex blending stops the runtime.
//
// The device keeps the material at +0xEF0 (D3DMATERIAL8: diffuse, ambient,
// specular, emissive, power) and the back material after it at +0xF34, the
// lights in an array of 0x90-byte records at [+0x7A0] (D3DLIGHT8 first), and
// the enabled ones in eight slots at +0x7A8 (pointers to their records), as
// this build's SetMaterial (0x1671E0), SetLight (0x167D80), LightEnable
// (0x168040) and its lighting set-up (0x170D60, 0x170E50, 0x171010) keep and
// read them.
constexpr uint32_t kRsSpecularEnable = 103, kRsLocalViewer = 104, kRsColorVertex = 105, kRsBackSpecularMaterialSource = 106,
                   kRsBackDiffuseMaterialSource = 107, kRsBackAmbientMaterialSource = 108, kRsBackEmissiveMaterialSource = 109,
                   kRsSpecularMaterialSource = 110, kRsDiffuseMaterialSource = 111, kRsAmbientMaterialSource = 112,
                   kRsEmissiveMaterialSource = 113, kRsBackAmbient = 114, kRsAmbient = 115, kRsTwoSidedLighting = 141,
                   kRsNormalizeNormals = 142, kRsFrontFace = 146;
constexpr uint32_t kDevMaterial = 0xEF0, kDevBackMaterial = 0xF34, kDevLightSlots = 0x7A8;
constexpr uint32_t kLightPoint = 1, kLightSpot = 2, kLightDirectional = 3;
// The program's constants: c26-c28 the normal matrix's rows, c29 Ga, c30-c33
// the material's diffuse, ambient, emissive and specular, c34 (0, 1, 0, 0),
// c35 (front power, back power, 0, −1), c36 the back's Ga, c37-c40 the back
// material, and from c60 eight a light: position (or the direction to it),
// the direction to it for a spot, diffuse, ambient, specular, (a0, a1, a2,
// range), (cos φ/2, 1/(cos θ/2 − cos φ/2), falloff, 0), the half vector of a
// directional light without a local viewer.
constexpr uint8_t kCNormal = 26, kCAmbient = 29, kCMaterial = 30, kCZeroOne = 34, kCPower = 35, kCBackAmbient = 36, kCBackMaterial = 37,
                  kCLights = 60, kCPerLight = 8;

struct Lighting {
    bool on = false, normalize = false, specular = false, local_viewer = false, two_sided = false;
    // Sources, front then back: 0 the material, 1 the vertex's diffuse (v3), 2 its specular (v4).
    uint8_t diffuse[2] = {}, ambient[2] = {}, emissive[2] = {}, specular_source[2] = {};
    std::vector<uint32_t> lights;  // enabled lights' records, in slot order
    std::vector<uint8_t> types;
};

Lighting lighting_of(const rt::Context& c, const char* fn, uint32_t fvf) {
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    Lighting l;
    if (!rs(kRsLighting)) return l;
    l.on = true;
    l.specular = rs(kRsSpecularEnable) != 0;
    l.two_sided = rs(kRsTwoSidedLighting) != 0;
    l.normalize = rs(kRsNormalizeNormals) != 0;
    const bool colour_vertex = rs(kRsColorVertex) != 0;
    auto source = [&](uint32_t state) -> uint8_t {
        const uint32_t v = colour_vertex ? rs(state) : 0;
        if (v > 2) unmodelled(fn, strf("material source %u (render state %u)", v, state));
        if (v == 1 && !(fvf & 0x40u)) return 0;  // no diffuse colour in the vertex: the material's
        if (v == 2 && !(fvf & 0x80u)) return 0;  // no specular colour
        return uint8_t(v);
    };
    l.diffuse[0] = source(kRsDiffuseMaterialSource), l.ambient[0] = source(kRsAmbientMaterialSource);
    l.emissive[0] = source(kRsEmissiveMaterialSource), l.specular_source[0] = source(kRsSpecularMaterialSource);
    l.diffuse[1] = source(kRsBackDiffuseMaterialSource), l.ambient[1] = source(kRsBackAmbientMaterialSource);
    l.emissive[1] = source(kRsBackEmissiveMaterialSource), l.specular_source[1] = source(kRsBackSpecularMaterialSource);
    for (uint32_t k = 0; k < 8; ++k) {
        const uint32_t rec = ld(c, g_device_storage + kDevLightSlots + 4 * k);
        if (!rec) continue;
        const uint32_t type = ld(c, rec);
        if (type < kLightPoint || type > kLightDirectional) unmodelled(fn, strf("light type %u", type));
        l.lights.push_back(rec);
        l.types.push_back(uint8_t(type));
    }
    // The runtime sets the local viewer only with lights enabled (0x1711BB).
    l.local_viewer = rs(kRsLocalViewer) != 0 && !l.lights.empty();
    if (!l.lights.empty() && !(fvf & 0x10u)) unmodelled(fn, strf("lights on vertices without normals (FVF %#x)", fvf));
    return l;
}

// The constants lighting_of's program reads (see above).
void lighting_constants(const rt::Context& c, const Lighting& l, float* out) {
    auto f = [&](uint32_t a) { return std::bit_cast<float>(ld(c, a)); };
    auto set = [&](uint32_t reg, float x, float y, float z, float w) { out[4 * reg] = x, out[4 * reg + 1] = y, out[4 * reg + 2] = z, out[4 * reg + 3] = w; };
    auto matrix = [&](uint32_t state, double m[4][4]) {
        for (int k = 0; k < 16; ++k) m[k / 4][k % 4] = f(g_device_storage + kDevTransforms + 64 * state + 4 * uint32_t(k));
    };
    double w[4][4], v[4][4], wv[4][4] = {};
    matrix(kTsWorld, w), matrix(kTsView, v);
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) wv[i][j] += w[i][k] * v[k][j];
    // n_eye[j] = Σ_i n[i]·inv[j][i], inv the inverse of world × view's 3×3 (row vectors).
    const double det = wv[0][0] * (wv[1][1] * wv[2][2] - wv[1][2] * wv[2][1]) - wv[0][1] * (wv[1][0] * wv[2][2] - wv[1][2] * wv[2][0]) +
                       wv[0][2] * (wv[1][0] * wv[2][1] - wv[1][1] * wv[2][0]);
    const double id = det != 0 ? 1.0 / det : 0.0;
    double inv[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            const int a0 = (j + 1) % 3, a1 = (j + 2) % 3, b0 = (i + 1) % 3, b1 = (i + 2) % 3;
            inv[i][j] = (wv[a0][b0] * wv[a1][b1] - wv[a0][b1] * wv[a1][b0]) * id;  // the adjugate's cofactor, transposed
        }
    for (int j = 0; j < 3; ++j) set(uint32_t(kCNormal + j), float(inv[j][0]), float(inv[j][1]), float(inv[j][2]), 0.0f);
    auto colour = [&](uint32_t reg, uint32_t state) {
        const uint32_t x = ld(c, g_render_state + 4 * state);
        set(reg, float((x >> 16) & 0xFF) / 255.0f, float((x >> 8) & 0xFF) / 255.0f, float(x & 0xFF) / 255.0f, 0.0f);
    };
    colour(kCAmbient, kRsAmbient), colour(kCBackAmbient, kRsBackAmbient);
    // D3DMATERIAL8: diffuse, ambient, specular, emissive (four floats each), power.
    auto material = [&](uint32_t reg, uint32_t m) {
        set(reg, f(m), f(m + 4), f(m + 8), f(m + 12));                // diffuse
        set(reg + 1, f(m + 16), f(m + 20), f(m + 24), f(m + 28));     // ambient
        set(reg + 2, f(m + 48), f(m + 52), f(m + 56), f(m + 60));     // emissive
        set(reg + 3, f(m + 32), f(m + 36), f(m + 40), f(m + 44));     // specular
    };
    material(kCMaterial, g_device_storage + kDevMaterial), material(kCBackMaterial, g_device_storage + kDevBackMaterial);
    set(kCZeroOne, 0.0f, 1.0f, 0.0f, 0.0f);
    set(kCPower, f(g_device_storage + kDevMaterial + 64), f(g_device_storage + kDevBackMaterial + 64), 0.0f, -1.0f);
    for (size_t i = 0; i < l.lights.size(); ++i) {
        const uint32_t rec = l.lights[i], b = uint32_t(kCLights + kCPerLight * i);
        // D3DLIGHT8: Type, Diffuse, Specular, Ambient, Position, Direction,
        // Range, Falloff, Attenuation0-2, Theta, Phi.
        const double px = f(rec + 0x34), py = f(rec + 0x38), pz = f(rec + 0x3C);
        const double dx = f(rec + 0x40), dy = f(rec + 0x44), dz = f(rec + 0x48);
        double pe[3], de[3];
        for (int j = 0; j < 3; ++j) {
            pe[j] = px * v[0][j] + py * v[1][j] + pz * v[2][j] + v[3][j];
            de[j] = dx * v[0][j] + dy * v[1][j] + dz * v[2][j];
        }
        const double dl = std::sqrt(de[0] * de[0] + de[1] * de[1] + de[2] * de[2]), dn = dl > 0 ? -1.0 / dl : 0.0;
        const double to_light[3] = {de[0] * dn, de[1] * dn, de[2] * dn};
        if (l.types[i] == kLightDirectional) set(b, float(to_light[0]), float(to_light[1]), float(to_light[2]), 0.0f);
        else set(b, float(pe[0]), float(pe[1]), float(pe[2]), 1.0f);
        set(b + 1, float(to_light[0]), float(to_light[1]), float(to_light[2]), 0.0f);
        set(b + 2, f(rec + 4), f(rec + 8), f(rec + 12), f(rec + 16));
        set(b + 3, f(rec + 36), f(rec + 40), f(rec + 44), f(rec + 48));
        set(b + 4, f(rec + 20), f(rec + 24), f(rec + 28), f(rec + 32));
        set(b + 5, f(rec + 0x54), f(rec + 0x58), f(rec + 0x5C), f(rec + 0x4C));
        const double cos_inner = std::cos(0.5 * f(rec + 0x60)), cos_outer = std::cos(0.5 * f(rec + 0x64));
        const double span = cos_inner - cos_outer;
        set(b + 6, float(cos_outer), float(span > 1e-6 ? 1.0 / span : 1e6), f(rec + 0x50), 0.0f);
        // The half vector towards (0, 0, −1), as the runtime writes it.
        const double h[3] = {to_light[0], to_light[1], to_light[2] - 1.0};
        const double hl = std::sqrt(h[0] * h[0] + h[1] * h[1] + h[2] * h[2]), hn = hl > 0 ? 1.0 / hl : 0.0;
        set(b + 7, float(h[0] * hn), float(h[1] * hn), float(h[2] * hn), 0.0f);
    }
}

// Appends lighting_of's lighting to a fixed-function program: oD0 and, with
// specular lighting, oD1 from the lights; with two-sided lighting oB0 and
// oB1 too (temporaries r0 and r2-r11, r1 for the ILU).
void lighting_program(gfx::vsh::Program& p, const Lighting& l) {
    using namespace gfx::vsh;
    struct Arg {
        Operand o;
        int c = -1;  // a constant's register, else -1
    };
    auto sw = [](Operand o, std::string_view swz) {  // "x", "xyz", "w"...: the last letter repeats
        const auto lane = [&](size_t k) {
            const char ch = swz[std::min(k, swz.size() - 1)];
            return uint8_t(ch == 'x' ? 0 : ch == 'y' ? 1 : ch == 'z' ? 2 : 3);
        };
        o.swizzle[0] = lane(0), o.swizzle[1] = lane(1), o.swizzle[2] = lane(2), o.swizzle[3] = lane(3);
        return o;
    };
    auto r = [&](uint8_t i, const char* swz = "xyzw") { Operand o; o.kind = gfx::vsh::Src::Temp; o.index = i; return Arg{sw(o, swz)}; };
    auto v = [&](uint8_t i, const char* swz = "xyzw") { Operand o; o.kind = gfx::vsh::Src::Input; o.index = i; return Arg{sw(o, swz)}; };
    auto k = [&](int reg, const char* swz = "xyzw") { Operand o; o.kind = gfx::vsh::Src::Const; return Arg{sw(o, swz), reg}; };
    auto neg = [](Arg a) { a.o.negate = !a.o.negate; return a; };
    auto mask = [](const char* m) {
        uint8_t b = 0;
        for (const char* q = m; *q; ++q) b |= uint8_t(*q == 'x' ? 8 : *q == 'y' ? 4 : *q == 'z' ? 2 : 1);
        return b;
    };
    // One MAC operation into a temporary (or, with out >= 0, an output); for
    // ADD the second operand given here goes in C, where ADD reads it (a + c).
    auto mac = [&](Mac op, uint8_t dst, const char* m, Arg a, Arg b = {}, Arg cc = {}, int out = -1) {
        if (op == Mac::Add) std::swap(b, cc);
        Instruction in;
        in.mac = op, in.a = a.o, in.b = b.o, in.c = cc.o;
        const int reg = a.c >= 0 ? a.c : b.c >= 0 ? b.c : cc.c;
        if ((a.c >= 0 && b.c >= 0 && a.c != b.c) || (cc.c >= 0 && reg != cc.c)) {  // one constant an instruction: a bug here
            std::fprintf(stderr, "qilin: the lighting program reads two constants in one instruction\n");
            std::abort();
        }
        if (reg >= 0) in.constant = uint8_t(reg);
        if (out >= 0) in.out_address = uint8_t(out), in.out_mask = mask(m);
        else in.temp = dst, in.mac_temp_mask = mask(m);
        p.code.push_back(in);
    };
    // One ILU operation (alone: it writes the instruction's temporary, r1 here).
    auto ilu = [&](Ilu op, const char* m, Arg a) {
        Instruction in;
        in.ilu = op, in.c = a.o, in.temp = 1, in.ilu_temp_mask = mask(m);
        if (a.c >= 0) in.constant = uint8_t(a.c);
        p.code.push_back(in);
    };
    const bool positional = std::ranges::any_of(l.types, [](uint8_t t) { return t != kLightDirectional; });
    const bool specular = l.specular && !l.lights.empty();
    if (positional || (specular && l.local_viewer))
        for (uint8_t row = 0; row < 3; ++row) mac(Mac::Dp4, 5, row == 0 ? "x" : row == 1 ? "y" : "z", v(0), k(4 + row));  // r5: eye position
    if (!l.lights.empty()) {
        for (uint8_t row = 0; row < 3; ++row) mac(Mac::Dp3, 6, row == 0 ? "x" : row == 1 ? "y" : "z", v(2), k(kCNormal + row));  // r6: eye normal
        if (l.normalize) {
            mac(Mac::Dp3, 7, "x", r(6), r(6));
            ilu(Ilu::Rsq, "x", r(7, "x"));
            mac(Mac::Mul, 6, "xyz", r(6), r(1, "x"));
        }
    }
    if (specular && l.local_viewer) {  // r4: the direction to the eye, −r5 normalised
        mac(Mac::Dp3, 4, "w", r(5), r(5));
        ilu(Ilu::Rsq, "x", r(4, "w"));
        mac(Mac::Mul, 4, "xyz", neg(r(5)), r(1, "x"));
    }
    // N·H into r3.y, for the light whose direction to it is `to` (a unit vector).
    auto half = [&](size_t i, Arg to) {
        if (!l.local_viewer && l.types[i] == kLightDirectional) {
            mac(Mac::Dp3, 3, "y", r(6), k(kCLights + kCPerLight * int(i) + 7));
            return;
        }
        if (l.local_viewer) mac(Mac::Add, 3, "xyz", to, r(4));
        else mac(Mac::Add, 3, "xyz", to, k(kCPower, "zzw"));  // + (0, 0, −1)
        mac(Mac::Dp3, 3, "w", r(3), r(3));
        ilu(Ilu::Rsq, "x", r(3, "w"));
        mac(Mac::Dp3, 3, "y", r(6), r(3));
        mac(Mac::Mul, 3, "y", r(3, "y"), r(1, "x"));
    };
    // The specular power of N·H where N·L > 0: r1.z (r3: N·L, N·H, -, P).
    auto power = [&](int side, Arg n_dot_l) {
        mac(Mac::Mov, 3, "x", n_dot_l);
        mac(Mac::Mov, 3, "w", k(kCPower, side ? "y" : "x"));
        ilu(Ilu::Lit, "z", r(3));
    };
    // One side's colours: the normal in r6 faces it.
    auto side = [&](int sd) {
        auto source = [&](uint8_t which, int material) { return which == 0 ? k(material) : v(which == 1 ? 3 : 4); };
        const int m = sd ? kCBackMaterial : kCMaterial;
        const Arg D = source(l.diffuse[sd], m), A = source(l.ambient[sd], m + 1), E = source(l.emissive[sd], m + 2),
                  S = source(l.specular_source[sd], m + 3);
        mac(Mac::Mov, 7, "xyz", k(sd ? kCBackAmbient : kCAmbient));  // r7: the ambient sum, from Ga
        mac(Mac::Mov, 8, "xyz", k(kCZeroOne, "x"));                   // r8: the diffuse sum
        if (specular) mac(Mac::Mov, 2, "xyz", k(kCZeroOne, "x"));     // r2: the specular sum
        for (size_t i = 0; i < l.lights.size(); ++i) {
            const int b = kCLights + kCPerLight * int(i);
            if (l.types[i] == kLightDirectional) {
                mac(Mac::Dp3, 10, "x", r(6), k(b));                   // N·L
                if (specular) {
                    half(i, k(b));
                    power(sd, r(10, "x"));
                    mac(Mac::Mad, 2, "xyz", k(b + 4), r(1, "z"), r(2));  // + Ls·(N·H)^P
                }
                mac(Mac::Max, 10, "x", r(10, "x"), k(kCZeroOne, "x"));
                mac(Mac::Mad, 8, "xyz", k(b + 2), r(10, "x"), r(8));  // + Ld·max(N·L, 0)
                mac(Mac::Add, 7, "xyz", r(7), k(b + 3));              // + La
                continue;
            }
            mac(Mac::Add, 9, "xyz", k(b), neg(r(5)));            // r9: to the light
            mac(Mac::Dp3, 10, "yz", r(9), r(9));                 // d²
            ilu(Ilu::Rsq, "yw", r(10, "y"));                     // 1/d
            mac(Mac::Dst, 10, "xyzw", r(10), r(1));              // r10 = (1, d, d², 1/d)
            mac(Mac::Mul, 9, "xyz", r(9), r(1, "w"));            // L
            mac(Mac::Dp3, 11, "x", r(10), k(b + 5));             // a0 + a1·d + a2·d²
            ilu(Ilu::Rcp, "x", r(11, "x"));
            mac(Mac::Sge, 11, "y", k(b + 5, "w"), r(10, "y"));   // within the range
            mac(Mac::Mul, 11, "x", r(1, "x"), r(11, "y"));       // r11.x: the attenuation
            if (l.types[i] == kLightSpot) {
                mac(Mac::Dp3, 10, "y", r(9), k(b + 1));          // ρ
                mac(Mac::Add, 10, "y", r(10, "y"), neg(k(b + 6, "x")));
                mac(Mac::Mul, 10, "y", r(10, "y"), k(b + 6, "y"));
                mac(Mac::Max, 10, "y", r(10, "y"), k(kCZeroOne, "x"));
                mac(Mac::Min, 10, "y", r(10, "y"), k(kCZeroOne, "y"));
                mac(Mac::Mov, 10, "x", k(kCZeroOne, "y"));       // lit's x: 1
                mac(Mac::Mov, 10, "w", k(b + 6, "z"));           // its power: the falloff
                ilu(Ilu::Lit, "z", r(10));                       // r1.z = t^falloff
                mac(Mac::Mul, 11, "x", r(11, "x"), r(1, "z"));
            }
            mac(Mac::Dp3, 10, "x", r(6), r(9));                  // N·L
            if (specular) {
                half(i, r(9));
                power(sd, r(10, "x"));
                mac(Mac::Mul, 10, "z", r(1, "z"), r(11, "x"));
                mac(Mac::Mad, 2, "xyz", k(b + 4), r(10, "z"), r(2));
            }
            mac(Mac::Max, 10, "x", r(10, "x"), k(kCZeroOne, "x"));
            mac(Mac::Mul, 10, "x", r(10, "x"), r(11, "x"));
            mac(Mac::Mad, 8, "xyz", k(b + 2), r(10, "x"), r(8));
            mac(Mac::Mad, 7, "xyz", k(b + 3), r(11, "x"), r(7));
        }
        const uint8_t colour = sd ? kB0 : kD0, spec = sd ? kB1 : kD1;
        mac(Mac::Mul, 0, "xyz", A, r(7));
        if (!l.lights.empty()) mac(Mac::Mad, 0, "xyz", D, r(8), r(0));
        mac(Mac::Add, 0, "xyz", r(0), E, {}, colour);
        mac(Mac::Mov, 0, "w", Arg{sw(D.o, "w"), D.c}, {}, {}, colour);
        if (specular) {
            mac(Mac::Mul, 0, "xyz", S, r(2), {}, spec);
            mac(Mac::Mov, 0, "w", v(4, "w"), {}, {}, spec);  // the vertex's specular alpha (the fog's)
        }
    };
    side(0);
    if (l.two_sided) {
        if (!l.lights.empty()) mac(Mac::Mov, 6, "xyz", neg(r(6)));  // the back faces the other way
        side(1);
    }
}

// `known(key)`: whether a program of that key is made already; then only
// the key is returned (the program was built afresh for every draw, its
// vector of instructions 7% of The Simpsons: Road Rage's game thread).
FixedFunction fixed_function_program(rt::Context& c, const char* fn, bool points, const std::function<bool(uint64_t)>& known) {
    using namespace gfx::vsh;
    const uint32_t fvf = ld(c, g_device_storage + kDevVertexShader + 4);
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    auto ts = [&](uint32_t stage, uint32_t i) { return ld(c, g_texture_state + 4 * (32 * stage + i)); };
    const uint32_t position = fvf & 0xE, texcount = (fvf >> 8) & 0xF;
    if (fvf & 1u) unmodelled(fn, strf("FVF %#x: a vertex shader handle where an FVF was expected", fvf));
    if (position != 0x2) unmodelled(fn, strf("the fixed-function pipeline with FVF %#x (positions other than D3DFVF_XYZ)", fvf));
    // Normals (D3DFVF_NORMAL) are read only by lighting and texture
    // coordinate generation, which stop below until they're modelled.
    if (fvf & ~0xFFFF0FF2u) unmodelled(fn, strf("FVF %#x", fvf));
    const Lighting lit = lighting_of(c, fn, fvf);
    if (rs(kRsVertexBlend)) unmodelled(fn, "vertex blending (D3DRS_VERTEXBLEND)");
    for (uint32_t n = 0; n < texcount; ++n) {
        if (ts(n, kTsTexCoordIndex) != n) unmodelled(fn, strf("stage %u's texture coordinates from set %#x", n, ts(n, kTsTexCoordIndex)));
        if (((fvf >> (16 + 2 * n)) & 3) == 3) unmodelled(fn, strf("FVF %#x: one-component texture coordinates", fvf));
    }
    uint64_t transforms = 0;  // 3 bits a stage: texture_transform_mode
    for (uint32_t n = 0; n < texcount && n < 4; ++n)
        transforms |= uint64_t(texture_transform_mode(fn, n, ts(n, kTsTextureTransformFlags), fvf_tex_size(fvf, n))) << (3 * n);

    // The fog coordinate, as the original sets the fog unit's source: the
    // specular alpha without a table mode, else eye-space z (planar), or the
    // distance to the eye with D3DRS_RANGEFOGENABLE (radial); the model-view
    // transform's columns in c4-c7 (fixed_function_constants).
    const uint32_t fog_gen = rs(kRsFogEnable) ? (rs(kRsFogTableMode) == 0 ? 0u : rs(kRsRangeFogEnable) ? 1u : 2u) : 3u;

    FixedFunction f;
    const bool point_scale = points && rs(kRsPointScaleEnable);
    {  // the key: everything the program depends on
        thread_local std::vector<uint32_t> k;  // kept from draw to draw: no allocation each time
        k = {fvf, fog_gen, uint32_t(points) | uint32_t(point_scale) << 1, uint32_t(transforms), uint32_t(transforms >> 32),
                                   uint32_t(lit.on) | uint32_t(lit.normalize) << 1 | uint32_t(lit.diffuse[0]) << 2 | uint32_t(lit.ambient[0]) << 4 |
                                       uint32_t(lit.emissive[0]) << 6 | uint32_t(lit.specular_source[0]) << 8 | uint32_t(lit.diffuse[1]) << 10 |
                                       uint32_t(lit.ambient[1]) << 12 | uint32_t(lit.emissive[1]) << 14 | uint32_t(lit.specular_source[1]) << 16 |
                                       uint32_t(lit.specular) << 18 | uint32_t(lit.local_viewer) << 19 | uint32_t(lit.two_sided) << 20};
        for (uint8_t t : lit.types) k.push_back(t);
        f.key = (hash_bytes(reinterpret_cast<const uint8_t*>(k.data()), k.size() * 4) & 0x0FFFFFFFFFFFFFFFull) | 0xF000000000000000ull;
    }
    if (known && known(f.key)) return f;
    auto input = [](uint8_t i) { Operand o; o.kind = Src::Input; o.index = i; return o; };
    auto temp = [](uint8_t i) { Operand o; o.kind = Src::Temp; o.index = i; return o; };
    auto konst = [] { Operand o; o.kind = Src::Const; return o; };
    auto out = [](Instruction& in, uint8_t address, uint8_t mask) { in.out_address = address, in.out_mask = mask; };
    for (uint8_t row = 0; row < 4; ++row) {  // dp4 oPos.<row>, v0, c<row>
        Instruction in;
        in.mac = Mac::Dp4, in.a = input(0), in.b = konst(), in.constant = row;
        out(in, kPos, uint8_t(8 >> row));
        f.program.code.push_back(in);
    }
    {  // mul oPos.xyz, r12, c-38 + rcc r1.x, r12.w
        Instruction in;
        in.mac = Mac::Mul, in.a = temp(12), in.b = konst(), in.constant = 58;
        in.ilu = Ilu::Rcc, in.c = temp(12);
        for (auto& s : in.c.swizzle) s = 3;
        in.ilu_temp_mask = 8;
        out(in, kPos, 0xE);
        f.program.code.push_back(in);
    }
    {  // mad oPos.xyz, r12, r1.x, c-37
        Instruction in;
        in.mac = Mac::Mad, in.a = temp(12), in.b = temp(1), in.c = konst(), in.constant = 59;
        for (auto& s : in.b.swizzle) s = 0;
        out(in, kPos, 0xE);
        f.program.code.push_back(in);
    }
    auto mov = [&](uint8_t address, uint8_t from) {
        Instruction in;
        in.mac = Mac::Mov, in.a = input(from);
        out(in, address, 0xF);
        f.program.code.push_back(in);
    };
    if (lit.on) {
        lighting_program(f.program, lit);
    } else {
        mov(kD0, 3);  // the vertices' colours, or the registers' (absent_colour_registers)
        if (rs(kRsTwoSidedLighting)) mov(kB0, 3), mov(kB1, 4);  // unlit: the same both sides
    }
    if (!lit.on || !lit.specular || lit.lights.empty()) mov(kD1, 4);  // else the lights' specular
    if (lit.on && lit.two_sided && (!lit.specular || lit.lights.empty())) mov(kB1, 4);
    if (fog_gen == 0) {  // mov oFog.x, v4.w
        Instruction in;
        in.mac = Mac::Mov, in.a = input(4);
        for (auto& s : in.a.swizzle) s = 3;
        out(in, kFog, 8);
        f.program.code.push_back(in);
    } else if (fog_gen != 3) {
        for (uint8_t row = 0; row < 3; ++row) {  // dp4 r2.<row>, v0, c<4 + row>: the eye-space position
            Instruction in;
            in.mac = Mac::Dp4, in.a = input(0), in.b = konst(), in.constant = uint8_t(4 + row);
            in.temp = 2, in.mac_temp_mask = uint8_t(8 >> row);
            f.program.code.push_back(in);
        }
        Instruction in;
        if (fog_gen == 2) {  // mov oFog.x, r2.z
            in.mac = Mac::Mov, in.a = temp(2);
            for (auto& s : in.a.swizzle) s = 2;
        } else {  // dp3 r3.x, r2, r2 + rsq r1.x, r3.x, then mul oFog.x, r3.x, r1.x
            Instruction d;
            d.mac = Mac::Dp3, d.a = temp(2), d.b = temp(2);
            d.temp = 3, d.mac_temp_mask = 8;
            f.program.code.push_back(d);
            Instruction r;
            r.ilu = Ilu::Rsq, r.c = temp(3), r.temp = 1;  // the ILU alone: writes the instruction's temporary
            for (auto& s : r.c.swizzle) s = 0;
            r.ilu_temp_mask = 8;
            f.program.code.push_back(r);
            in.mac = Mac::Mul, in.a = temp(3), in.b = temp(1);
            for (auto& s : in.a.swizzle) s = 0;
            for (auto& s : in.b.swizzle) s = 0;
        }
        out(in, kFog, 8);
        f.program.code.push_back(in);
    }
    if (points) {
        // The point size (point_constants): D3DRS_POINTSIZE in pixels, or
        // with D3DRS_POINTSCALEENABLE the viewport height × the size ×
        // 1/sqrt(A + B·d + C·d²), d the distance to the eye; either way
        // clamped to D3DRS_POINTSIZE_MIN and _MAX, as the NV2A's point
        // parameters (LazySetPointParams, 0x1783E0) have it.
        Operand size = konst();
        for (auto& s : size.swizzle) s = 0;
        if (point_scale) {
            for (uint8_t row = 0; row < 3; ++row) {  // dp4 r2.<row>, v0, c<4 + row>
                Instruction in;
                in.mac = Mac::Dp4, in.a = input(0), in.b = konst(), in.constant = uint8_t(4 + row);
                in.temp = 2, in.mac_temp_mask = uint8_t(8 >> row);
                f.program.code.push_back(in);
            }
            Instruction d2;  // dp3 r3.x, r2, r2
            d2.mac = Mac::Dp3, d2.a = temp(2), d2.b = temp(2), d2.temp = 3, d2.mac_temp_mask = 8;
            f.program.code.push_back(d2);
            Instruction inv;  // rsq r1.x, r3.x
            inv.ilu = Ilu::Rsq, inv.c = temp(3), inv.temp = 1, inv.ilu_temp_mask = 8;
            for (auto& s : inv.c.swizzle) s = 0;
            f.program.code.push_back(inv);
            Instruction dist;  // mul r3.y, r3.x, r1.x: d
            dist.mac = Mac::Mul, dist.a = temp(3), dist.b = temp(1), dist.temp = 3, dist.mac_temp_mask = 4;
            for (auto& s : dist.a.swizzle) s = 0;
            for (auto& s : dist.b.swizzle) s = 0;
            f.program.code.push_back(dist);
            Instruction mov0;  // mov r3.z, c9.w (0)
            mov0.mac = Mac::Mov, mov0.a = konst(), mov0.constant = 9, mov0.temp = 3, mov0.mac_temp_mask = 2;
            for (auto& s : mov0.a.swizzle) s = 3;
            f.program.code.push_back(mov0);
            Instruction att;  // dph r4.x, r3.xyz, c8: C·d² + B·d + A
            att.mac = Mac::Dph, att.a = temp(3), att.b = konst(), att.constant = 8, att.temp = 4, att.mac_temp_mask = 8;
            f.program.code.push_back(att);
            Instruction root;  // rsq r1.y, r4.x
            root.ilu = Ilu::Rsq, root.c = temp(4), root.temp = 1, root.ilu_temp_mask = 4;
            for (auto& s : root.c.swizzle) s = 0;
            f.program.code.push_back(root);
            Instruction scaled;  // mul r4.y, r1.y, c9.x
            scaled.mac = Mac::Mul, scaled.a = temp(1), scaled.b = konst(), scaled.constant = 9, scaled.temp = 4, scaled.mac_temp_mask = 4;
            for (auto& s : scaled.a.swizzle) s = 1;
            for (auto& s : scaled.b.swizzle) s = 0;
            f.program.code.push_back(scaled);
            size = temp(4);
            for (auto& s : size.swizzle) s = 1;
        }
        Instruction lo;  // max r4.z, size, c9.y
        lo.mac = Mac::Max, lo.a = size, lo.b = konst(), lo.constant = 9, lo.temp = 4, lo.mac_temp_mask = 2;
        for (auto& s : lo.b.swizzle) s = 1;
        if (!point_scale) lo.a = lo.b, lo.a.swizzle[0] = lo.a.swizzle[1] = lo.a.swizzle[2] = lo.a.swizzle[3] = 0;
        f.program.code.push_back(lo);
        Instruction hi;  // min oPts.x, r4.z, c9.z
        hi.mac = Mac::Min, hi.a = temp(4), hi.b = konst(), hi.constant = 9;
        for (auto& s : hi.a.swizzle) s = 2;
        for (auto& s : hi.b.swizzle) s = 2;
        out(hi, kPts, 8);
        f.program.code.push_back(hi);
    }
    for (uint8_t n = 0; n < texcount; ++n) {
        if (n >= 4 || !((transforms >> (3 * n)) & 7)) {
            mov(uint8_t(kT0 + n), uint8_t(9 + n));
            continue;
        }
        for (uint8_t row = 0; row < 4; ++row) {  // dp4 oT<n>.<row>, v<9+n>, c<10 + 4n + row> (texture_transform_constants)
            Instruction in;
            in.mac = Mac::Dp4, in.a = input(uint8_t(9 + n)), in.b = konst(), in.constant = uint8_t(10 + 4 * n + row);
            out(in, uint8_t(kT0 + n), uint8_t(8 >> row));
            f.program.code.push_back(in);
        }
    }
    f.program.code.back().final = true;
    f.program.header = 0x2078u | uint32_t(f.program.code.size()) << 16;
    return f;
}

// The constants the original loads with its passthrough program (0x173900),
// into the GPU's c-96 and c-95, where they stay as they do on the hardware:
// the multisample scale, the depth scale and the w scale (the depth scale
// times the device's 0x940 for w-buffering, else 1); the screen-space
// offset, less half a pixel where the device's flag 0x8000 and render state
// 152 ask for it.
void passthrough_constants(rt::Context& c, Device& d) {
    const uint32_t dev = g_device_storage;
    auto f = [&](uint32_t a) { return std::bit_cast<float>(ld(c, a)); };
    const float wscale = ld(c, g_render_state + 4 * kRsZEnable) == 2 ? f(dev + 0x944) * f(dev + 0x940) : 1.0f;
    const float half = (ld(c, dev + 8) & 0x8000) && ld(c, g_render_state + 4 * 152) ? 0.5f : 0.0f;
    const float c96[4] = {f(dev + 0x958), f(dev + 0x95C), f(dev + 0x944), wscale};
    const float c95[4] = {f(dev + 0xEE8) - half, f(dev + 0xEEC) - half, 0.0f, 0.0f};
    for (int k = 0; k < 4; ++k) {
        d.vs_constants[0][k] = std::bit_cast<uint32_t>(c96[k]);
        d.vs_constants[1][k] = std::bit_cast<uint32_t>(c95[k]);
    }
}

// The composite the fixed-function program reads in c0-c3: the columns of
// World × View × Projection (D3D's row vectors: clip = v · W · V · P).
// Made again only when one of the three matrices has changed (The Simpsons:
// Road Rage's cache; the products are the same, in the same order).
void composite_constants(const rt::Context& c, Device::CompositeConstants& cache, float* out) {
    constexpr size_t matrix_bytes = 16 * sizeof(float);
    const uint32_t transforms = g_device_storage + kDevTransforms;
    rt::check(mem(c), transforms, (kTsWorld + 1) * matrix_bytes, 0);
    const uint8_t* world = c.mem + transforms + kTsWorld * matrix_bytes;
    const uint8_t* view = c.mem + transforms + kTsView * matrix_bytes;
    const uint8_t* projection = c.mem + transforms + kTsProjection * matrix_bytes;
    if (!cache.valid || std::memcmp(cache.world.data(), world, matrix_bytes) || std::memcmp(cache.view.data(), view, matrix_bytes) ||
        std::memcmp(cache.projection.data(), projection, matrix_bytes)) {
        std::memcpy(cache.world.data(), world, matrix_bytes);
        std::memcpy(cache.view.data(), view, matrix_bytes);
        std::memcpy(cache.projection.data(), projection, matrix_bytes);
        float wv[4][4] = {}, wvp[4][4] = {};
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                for (int k = 0; k < 4; ++k) wv[i][j] += cache.world[size_t(i * 4 + k)] * cache.view[size_t(k * 4 + j)];
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                for (int k = 0; k < 4; ++k) wvp[i][j] += wv[i][k] * cache.projection[size_t(k * 4 + j)];
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row)
                cache.uniforms[size_t(col * 4 + row)] = wvp[row][col], cache.uniforms[size_t(16 + col * 4 + row)] = wv[row][col];
        cache.valid = true;
    }
    std::copy(cache.uniforms.begin(), cache.uniforms.end(), out);
}

// The texture transforms' constants for the program (c10 + 4n on, for
// stage n): the columns of the matrix (D3DTS_TEXTURE0 + n) that make each of
// oT's components from the coordinates as the vertex fetch gives them, the
// absent components 0 and the last 1. D3D extends coordinates with 1 and
// then 0s ((u, v) as (u, v, 1, 0), so a 2D transform's translation is its
// third row); the fetch extends with 0s and a final 1, so the matrix's rows
// are moved to match. Projected, the divisor goes to q, which the sampler
// divides by; otherwise q is 1.
void texture_transform_constants(const rt::Context& c, uint32_t fvf, float* out) {
    auto ts = [&](uint32_t stage, uint32_t i) { return ld(c, g_texture_state + 4 * (32 * stage + i)); };
    const uint32_t texcount = std::min<uint32_t>((fvf >> 8) & 0xF, 4);
    for (uint32_t n = 0; n < texcount; ++n) {
        const uint32_t flags = ts(n, kTsTextureTransformFlags);
        if (!flags) continue;
        float m[4][4];
        for (int k = 0; k < 16; ++k) m[k / 4][k % 4] = std::bit_cast<float>(ld(c, g_device_storage + kDevTransforms + 64 * (kTsTexture0 + n) + 4 * uint32_t(k)));
        float rows[4][4] = {};  // the matrix by the fetch's components
        switch (fvf_tex_size(fvf, n)) {
            case 1: std::copy_n(m[0], 4, rows[0]), std::copy_n(m[1], 4, rows[3]); break;
            case 2: std::copy_n(m[0], 4, rows[0]), std::copy_n(m[1], 4, rows[1]), std::copy_n(m[2], 4, rows[3]); break;
            default: std::memcpy(rows, m, sizeof m); break;
        }
        const uint32_t count = flags & 0xFF;
        const bool projected = flags & 0x100u;
        // Which matrix column each of oT's components takes (-1: 0, -2: 1).
        int from[4] = {0, 1, count >= 3 && !projected ? 2 : -1, projected ? int(count) - 1 : -2};
        if (projected && count == 4) from[2] = 2;
        float* col = out + 4 * 4 * n;
        for (int k = 0; k < 4; ++k)
            for (int i = 0; i < 4; ++i) col[4 * k + i] = from[k] >= 0 ? rows[i][from[k]] : from[k] == -2 && i == 3 ? 1.0f : 0.0f;
    }
}

// The fog unit, as the original's flush (0x178AC0) sets it from the render
// states: the mode (0 when fog is off) and the two parameters, linear with
// (1, 1) on the vertices' own fog value without a table mode; linear from
// D3DRS_FOGSTART and FOGEND (1 / (end − start), 8192 when they're equal);
// exp and exp2 from D3DRS_FOGDENSITY times the constants in the image.
struct FogUnit {
    uint32_t mode = 0;
    float p0 = 0, p1 = 0;
};
FogUnit fog_unit(const rt::Context& c) {
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    auto rf = [&](uint32_t i) { return std::bit_cast<float>(rs(i)); };
    auto img = [&](uint32_t a) { return std::bit_cast<float>(ld(c, a)); };
    if (!rs(kRsFogEnable)) return {};
    switch (rs(kRsFogTableMode)) {
        case 0: return {0x2601, 1.0f, 1.0f};
        case 3: {
            const float start = rf(kRsFogStart), end = rf(kRsFogEnd);
            const float scale = start == end ? img(0x176928) : 1.0f / (end - start);
            return {0x2601, end * scale + 1.0f, -scale};
        }
        case 1: return {0x800, 1.5f, rf(kRsFogDensity) * img(0x223754)};
        default: return {0x801, 1.5f, rf(kRsFogDensity) * img(0x223750)};
    }
}

// ---------------------------------------------------------------- the fixed-function pixel pipeline
// D3D's texture-stage operations, as register-combiner settings: a general
// combiner stage for each texture stage up to the first one disabled,
// "current" in r0 (the diffuse colour at stage 0), "temp" in r1, the
// texture factor in each stage's C0; the final combiner passes r0 through.
// Operations and arguments beyond these stop the runtime until they're
// modelled. (The original does this conversion in its state flush.)
constexpr uint32_t kRsTextureFactor = 148;
constexpr uint32_t kTsColorOp = 12, kTsAlphaOp = 16, kTsResultArg = 20;
constexpr uint32_t kOne = 0x20;  // the zero register, inverted: 1

// The final combiner the original's fog flush sets when the texture stages
// run without a pixel shader, and when a pixel shader has no final combiner
// of its own (the device's +0x784 is 0: both of the flush's paths, 0x1708E0
// and 0x17094E, test the handle at +0x780 and then that flag): with
// fog, rgb = fog.a × r0 + (1 − fog.a) × fog colour; without, r0; r0 + the
// specular colour (V1R0_SUM) in place of r0 with D3DRS_SPECULARENABLE;
// alpha r0's, the sum clamped.
void default_final_combiner(const rt::Context& c, gfx::nv2a::CombinerSetup& cs) {
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    const bool specular = rs(kRsSpecularEnable) != 0;
    cs.final_abcd = rs(kRsFogEnable) ? 0x130C0300u | (specular ? 0x20000u : 0u) : (specular ? 0x0Eu : 0x0Cu);
    cs.final_efgh = 0x1C80u;
}

void fixed_function_combiners(rt::Context& c, const char* fn, gfx::nv2a::CombinerSetup& cs, std::vector<float>& fsu) {
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    auto ts = [&](uint32_t stage, uint32_t i) { return ld(c, g_texture_state + 4 * (32 * stage + i)); };
    cs = {};
    uint32_t stages = 0, modes = 0;
    for (uint32_t stage = 0; stage < 4; ++stage) {
        if (ts(stage, kTsColorOp) == 1) break;  // D3DTOP_DISABLE: this stage and all after it
        const uint32_t tex = ld(c, g_device_storage + 0xF78 + 4 * stage);
        bool missing = false;  // an argument is the stage's texture, and it has none
        // An argument as a combiner input: the register, alpha replicated
        // (D3DTA_ALPHAREPLICATE, or the alpha portion), complemented.
        auto arg = [&](uint32_t a, bool alpha) -> uint32_t {
            uint32_t reg = 0;
            switch (a & 0xF) {
                case 0: reg = 4; break;                    // D3DTA_DIFFUSE
                case 1: reg = stage ? 12 : 4; break;      // D3DTA_CURRENT: the diffuse colour at stage 0
                case 2:  // D3DTA_TEXTURE (with none set: below)
                    reg = 8 + stage;
                    missing |= !tex;
                    break;
                case 3: reg = 1; break;                    // D3DTA_TFACTOR: C0
                case 4: reg = 5; break;                    // D3DTA_SPECULAR
                case 5: reg = 13; break;                   // D3DTA_TEMP: r1
                default: unmodelled(fn, strf("texture-stage argument %#x", a));
            }
            if (a & ~0x3Fu) unmodelled(fn, strf("texture-stage argument %#x", a));
            return reg | ((alpha || (a & 0x20)) ? 0x10u : 0u) | ((a & 0x10) ? 0x20u : 0u);
        };
        auto operation = [&](bool alpha, uint32_t& inputs, uint32_t& outputs) {
            missing = false;
            const uint32_t base = alpha ? kTsAlphaOp : kTsColorOp;
            uint32_t op = ts(stage, base);
            const uint32_t a1 = ts(stage, base + 2), a2 = ts(stage, base + 3);
            if (alpha && op == 1) op = 2, inputs = 0;  // alpha disabled with colour on: current's alpha
            // D3DTA_TEMP is r1, else current (r0), an unset (zero) result
            // argument included, as the XDK's flush selects them (The
            // Simpsons: Road Rage's, from its build's flush).
            const uint32_t result_arg = ts(stage, kTsResultArg);
            const uint32_t result = result_arg == 5 ? 13u : 12u;
            if (result_arg != 0 && result_arg != 1 && result_arg != 5)
                unmodelled(fn, strf("stage %u's result argument %#x", stage, result_arg));
            auto ab = [&](uint32_t a, uint32_t b) { return a << 24 | b << 16; };
            switch (op) {
                case 2: inputs = ab(alpha && ts(stage, base) == 1 ? (stage ? 0x1Cu : 0x14u) : arg(a1, alpha), kOne); outputs = result << 4; break;  // SELECTARG1
                case 3: inputs = ab(arg(a2, alpha), kOne); outputs = result << 4; break;                      // SELECTARG2
                case 4: inputs = ab(arg(a1, alpha), arg(a2, alpha)); outputs = result << 4; break;           // MODULATE
                case 5: inputs = ab(arg(a1, alpha), arg(a2, alpha)); outputs = result << 4 | 2u << 15; break; // MODULATE2X
                case 6: inputs = ab(arg(a1, alpha), arg(a2, alpha)); outputs = result << 4 | 4u << 15; break; // MODULATE4X
                case 7: inputs = ab(arg(a1, alpha), kOne) | arg(a2, alpha) << 8 | kOne; outputs = result << 8; break;  // ADD
                default: unmodelled(fn, strf("stage %u's %s operation %u", stage, alpha ? "alpha" : "colour", op));
            }
            // A stage that reads a texture it hasn't got passes the current
            // colour (the diffuse at stage 0) through, its operation's
            // output kept, as the XDK's flush makes it (such an argument's
            // register becomes -1 there, and the inputs current × 1; The
            // Simpsons: Road Rage's). The texture unit itself would read
            // (0, 0, 0, 1): a gradient drawn with no texture came out black.
            if (missing) inputs = ab((stage ? 12u : 4u) | (alpha ? 0x10u : 0u), kOne);
        };
        operation(false, cs.rgb_inputs[stage], cs.rgb_outputs[stage]);
        operation(true, cs.alpha_inputs[stage], cs.alpha_outputs[stage]);
        if (tex) {
            const uint32_t dims = (ld(c, tex + 12) >> 4) & 0xF, cube = ld(c, tex + 12) & 4;
            modes |= (cube ? 3u : dims == 3 ? 2u : 1u) << (5 * stage);  // CUBEMAP, PROJECT3D, PROJECT2D
        }
        ++stages;
    }
    if (!stages) {  // stage 0 disabled: the diffuse colour
        cs.rgb_inputs[0] = 4u << 24 | kOne << 16, cs.rgb_outputs[0] = 12u << 4;
        cs.alpha_inputs[0] = 0x14u << 24 | kOne << 16, cs.alpha_outputs[0] = 12u << 4;
        stages = 1;
    }
    cs.combiner_count = stages | 0x1000u;  // each stage its own C0 (all the texture factor)
    cs.texture_modes = modes;
    default_final_combiner(c, cs);  // as the original's flush sets it
    for (uint32_t i = 0; i < 8; ++i) color_to_float(rs(kRsTextureFactor), &fsu[(gfx::nv2a::kFsC0 + i) * 4]);
}

// A draw's state translated (translate_state): the vertex program chosen,
// the combiners and their uniforms, the fixed-function state, the textures
// bound. Not the vertex uniforms (made at every draw: the game sets an
// object's matrices between most draws), nor anything of the vertices.
// (GBTGhoulies' design, after its 0.51.0, on this game's issue_draw.)
// A shader's code by its key (empty until made), through a small cache of
// the keys looked up last: a draw looks up two, nearly always the ones the
// draw before did. d.shaders never loses an entry, so its references last
// (GBTGhoulies').
std::vector<uint32_t>& shader_code(Device& d, uint64_t key) {
    struct Entry {
        uint64_t device = 0, key = 0;
        std::vector<uint32_t>* code = nullptr;
    };
    thread_local std::array<Entry, 64> cache;
    Entry& e = cache[(key ^ key >> 29 ^ key >> 47) & 63];
    if (e.device != d.serial || e.key != key) e = {d.serial, key, &d.shaders[key]};
    return *e.code;
}

// m.find(key)'s value, or null, through a small cache of the entries found
// last: for the device's maps that never lose an entry (vs_programs,
// fs_setups, position_matrix), looked up by the same keys draw after draw.
// Misses aren't kept, so an entry added later is found.
template <class Map>
typename Map::mapped_type* find_kept(const Device& d, Map& m, uint64_t key) {
    struct Entry {
        const Map* map = nullptr;
        uint64_t device = 0, key = 0;
        typename Map::mapped_type* value = nullptr;
    };
    thread_local std::array<Entry, 64> cache;
    Entry& e = cache[(key ^ key >> 29 ^ key >> 47) & 63];
    if (e.map == &m && e.device == d.serial && e.key == key) return e.value;
    const auto it = m.find(key);
    if (it == m.end()) return nullptr;
    e = {&m, d.serial, key, &it->second};
    return e.value;
}

struct StageBinding {
    const Device::CachedTexture* t[4] = {};
    uint32_t levels[4] = {};
    int32_t shift[4] = {};  // CachedTexture::level_shift
    uint32_t textures[4] = {};
    gfx::SamplerDesc samplers[4];
    uint8_t dims[4] = {};
    float scale[4][3] = {{1, 1, 1}, {1, 1, 1}, {1, 1, 1}, {1, 1, 1}};  // 1/size for linear textures, else 1
    // What the translation took from the textures: the same for another
    // draw's textures means the same translation.
    bool same_shape(const StageBinding& o) const {
        return std::memcmp(dims, o.dims, sizeof dims) == 0 && std::memcmp(scale, o.scale, sizeof scale) == 0;
    }
};
struct Translated {
    gfx::DrawCmd cmd;  // the state's fields, the shaders' keys and code
    gfx::nv2a::CombinerSetup cs;
    std::vector<float> fsu;
    uint64_t fsu_id = 0;  // fsu's number (gfx::DrawCmd::fs_uniforms_id)
    StageBinding binding;
    bool passthrough = false, fixed_function = false;
    const int* position_at = nullptr;  // d.position_matrix's entry for the program (a node: it stays put)
    const int* camera_at = nullptr;    // the program's camera matrix (FSR 3), where known
};

// Each stage's texture as the draw samples it (made or brought up to date
// as its memory has changed, stage_texture) and sampler. `last`: the draw
// before's, whose samplers are kept for the same texture (the stage's
// states then being the same).
StageBinding bind_stage_textures(rt::Context& c, Device& d, const char* fn, uint32_t modes, const StageBinding* last) {
    StageBinding b;
    // Every mode that samples its stage's texture: the projected ones,
    // the bump maps, the dependent reads and the dot-product lookups.
    constexpr uint32_t kSamples = 1u << 1 | 1u << 2 | 1u << 3 | 1u << 6 | 1u << 7 | 1u << 9 | 1u << 11 | 1u << 12 | 1u << 13 | 1u << 14 | 1u << 15 | 1u << 16;
    for (uint32_t stage = 0; stage < 4; ++stage) {
        const uint32_t mode = modes >> (5 * stage) & 0x1F;
        const uint32_t tex = ld(c, g_device_storage + 0xF78 + 4 * stage);
        if (!tex || !(kSamples >> mode & 1)) continue;
        const Device::CachedTexture* t = stage_texture(c, d, fn, tex, stage);
        const uint32_t levels = std::max(1u, ld(c, tex + 12) >> 16 & 0xF);
        b.t[stage] = t, b.levels[stage] = levels, b.shift[stage] = t->level_shift;
        b.dims[stage] = uint8_t(t->dims);
        b.textures[stage] = t->id;
        b.samplers[stage] = last && last->t[stage] == t && last->levels[stage] == levels && last->shift[stage] == t->level_shift
                                ? last->samplers[stage]
                                : stage_sampler(c, fn, stage, *t, levels);
        if (t->linear) {  // the hardware addresses linear textures in texels
            b.scale[stage][0] = 1.0f / float(t->width);
            b.scale[stage][1] = 1.0f / float(t->height);
            b.scale[stage][2] = 1.0f / float(t->depth);
        }
    }
    return b;
}

// The program at a slot of program memory, as its words with the header.
const std::vector<uint32_t>& program_words(const Device& d, uint32_t start) {
    thread_local std::vector<uint32_t> words;  // kept from draw to draw: no allocation each time
    words.assign(1, 0x2078u);
    for (uint32_t i = start; i < 136; ++i) {
        words.insert(words.end(), d.vs_program[i], d.vs_program[i] + 4);
        if (d.vs_program[i][3] & 1) break;  // FINAL
    }
    words[0] |= uint32_t((words.size() - 1) / 4) << 16;  // the instruction count, as the header has it
    return words;
}
// Their hash, made again only after a load changed program memory.
uint64_t program_hash(Device& d, uint32_t start) {
    Device::ProgramHash& known = d.vs_program_hash[start];
    if (known.writes != d.vs_program_writes) {
        const std::vector<uint32_t>& words = program_words(d, start);
        known.hash = hash_bytes(reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);
        known.writes = d.vs_program_writes;
    }
    return known.hash;
}

void translate_state(rt::Context& c, Device& d, const char* fn, uint32_t prim, const Vertices& v, Translated& o) {
    const uint32_t dev = g_device_storage;
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };
    // The vertex program at the selected slot of the GPU's program memory,
    // or the fixed-function pipeline as one.
    const uint32_t vs_flags = ld(c, ld(c, dev + kDevVertexShader) + 4);
    const bool passthrough = o.passthrough = vs_flags & 0x2;  // pre-transformed (XYZRHW) vertices
    const bool fixed_function = o.fixed_function = !(vs_flags & 0x10) && !passthrough;
    uint64_t vs_key = 0;
    std::optional<gfx::vsh::Program> prog;
    if (passthrough) {
        // The original's own program for these (0x16AFC0 here, in its state
        // flush): one of three in its image by the fog table mode, scaling by
        // c-96 and offsetting by c-95, which it loads with it (passthrough_constants).
        const uint32_t start = rs(kRsFogTableMode) == 0 ? 0x175C20u : (ld(c, dev + 8) & 0x2) ? 0x175B70u : 0x175AB0u;
        const uint32_t dwords = start == 0x175B70u ? 0x2Cu : 0x30u;
        std::vector<uint32_t> words{0x2078u | (dwords / 4) << 16};
        for (uint32_t i = 0; i < dwords; ++i) words.push_back(ld(c, start + 4 * i));
        vs_key = 0xF2F0000000000000ull ^ uint64_t(start) ^ (uint64_t(v.mask) << 40);
        if (shader_code(d, vs_key).empty()) {
            std::string error;
            prog = gfx::vsh::decode(words.data(), words.size(), &error);
            if (!prog) unmodelled(fn, "the passthrough program doesn't decode (" + error + ")");
        }
    } else if (fixed_function) {
        const uint64_t mask_bits = uint64_t(v.mask) << 40;
        FixedFunction f = fixed_function_program(c, fn, prim == 1, [&](uint64_t key) {
            const auto it = d.shaders.find(key ^ mask_bits);
            return it != d.shaders.end() && !it->second.empty();
        });
        vs_key = f.key ^ mask_bits;
        if (!f.program.code.empty()) prog = std::move(f.program);  // else made already: d.vs_programs has it
    } else {
        const uint32_t start = ld(c, dev + kDevVertexShader + 8);
        if (start >= 136) unmodelled(fn, strf("a vertex program at slot %u", start));
        vs_key = program_hash(d, start) ^ (uint64_t(v.mask) << 40) ^ 1;
        if (shader_code(d, vs_key).empty()) {
            const std::vector<uint32_t>& words = program_words(d, start);
            std::string error;
            prog = gfx::vsh::decode(words.data(), words.size(), &error);
            if (!prog) unmodelled(fn, "a vertex program that doesn't decode (" + error + ")");
        }
    }
    if (prog && !passthrough) d.position_matrix[vs_key] = position_matrix_of(*prog), d.camera_matrix[vs_key] = camera_matrix_of(*prog);
    auto& vs_code = shader_code(d, vs_key);
    if (vs_code.empty()) {
        try {
            vs_code = gfx::nv2a::vertex_program(*prog, v.mask);
        } catch (const std::exception& e) {
            unmodelled(fn, e.what());
        }
        d.vs_programs[vs_key] = *prog;
    }

    // The register combiners as the render states hold them.
    gfx::nv2a::CombinerSetup& cs = o.cs;
    cs = {};
    for (uint32_t i = 0; i < 8; ++i) {
        cs.alpha_inputs[i] = rs(i);
        cs.alpha_outputs[i] = rs(kRsPsAlphaOutputs + i);
        cs.rgb_inputs[i] = rs(kRsPsRgbInputs + i);
        cs.rgb_outputs[i] = rs(kRsPsRgbOutputs + i);
    }
    cs.final_abcd = rs(8), cs.final_efgh = rs(9);
    cs.combiner_count = rs(kRsPsCombinerCount);
    cs.texture_modes = rs(kRsPsTextureModes);
    cs.input_texture = rs(kRsPsInputTexture), cs.dot_mapping = rs(kRsPsDotMapping), cs.compare_mode = rs(kRsPsCompareMode);
    cs.alpha_func = rs(kRsAlphaTestEnable) ? rs(kRsAlphaFunc) : 0;

    std::vector<float>& fsu = o.fsu;
    fsu.assign(gfx::nv2a::kFsUniformVec4s * 4, 0.0f);
    const bool fixed_pixels = !ld(c, dev + 0x780);  // no pixel shader: the texture-stage operations
    if (fixed_pixels) {
        fixed_function_combiners(c, fn, cs, fsu);
        cs.alpha_func = rs(kRsAlphaTestEnable) ? rs(kRsAlphaFunc) : 0;
    } else if (!ld(c, dev + 0x784)) {
        default_final_combiner(c, cs);  // as the original's flush: fog and specular for shaders without one
    }
    const FogUnit fog = fog_unit(c);
    cs.fog_mode = fog.mode;
    cs.point_sprite = prim == 1 && rs(kRsPointSpriteEnable);
    // Two-sided lighting: the GPU colours triangles facing away with the
    // back colours, its front being D3DRS_FRONTFACE's winding on screen
    // (0x900 clockwise). The pipeline's front face is clockwise unless
    // D3DCULL_CW culls clockwise ones (see the cull mode below).
    // Unwritten back colours keep the vertex results' defaults (0, 0, 0, 1),
    // as the vertex translator supplies them, masked writes included (The
    // Simpsons: Road Rage's; gfx_tests checks them).
    if (rs(kRsTwoSidedLighting)) {
        const bool pipeline_front_cw = rs(kRsCullMode) != 0x900, game_front_cw = rs(kRsFrontFace) != 0x901;
        cs.two_sided = pipeline_front_cw == game_front_cw ? 1 : 2;
    }
    // D3DTSS_ALPHAKILL (0xB; D3DTALPHAKILL_ENABLE is 4): a texel with alpha 0 in such a stage kills the pixel.
    for (uint32_t stage = 0; stage < 4; ++stage)
        if (ld(c, g_texture_state + 4 * (32 * stage + 0xB))) cs.alpha_kill |= 1u << stage;
    fsu[gfx::nv2a::kFsFogParams * 4 + 0] = fog.p0;
    fsu[gfx::nv2a::kFsFogParams * 4 + 1] = fog.p1;
    for (uint32_t stage = 0; stage < 4; ++stage) {
        const uint32_t mode = cs.texture_modes >> (5 * stage) & 0x1F;
        // The bump-environment matrix and luminance terms, from the table
        // entries of the stage D3D pushed them for: the stage itself under a
        // pixel shader, else the one before (SetTextureState_BumpEnv, 0x1719D0).
        if (stage && (mode == 6 || mode == 7)) {
            const uint32_t from = fixed_pixels ? stage - 1 : stage;
            auto tsf = [&](uint32_t i) { return std::bit_cast<float>(ld(c, g_texture_state + 4 * (32 * from + i))); };
            // The XDK numbers them MAT00, MAT01, MAT11, MAT10 (22-25), and its
            // setter (0x169630) stores each by that number; the shader takes
            // M00, M01, M10, M11 (GBTGhoulies').
            constexpr uint32_t kOrder[4] = {0, 1, 3, 2};
            for (uint32_t k = 0; k < 4; ++k) fsu[(gfx::nv2a::kFsBumpMat + stage) * 4 + k] = tsf(kTsBumpEnvMat00 + kOrder[k]);
            fsu[(gfx::nv2a::kFsBumpLum + stage) * 4 + 0] = tsf(kTsBumpEnvLScale);
            fsu[(gfx::nv2a::kFsBumpLum + stage) * 4 + 1] = tsf(kTsBumpEnvLOffset);
        }
    }
    // The stages' textures, for those that sample one.
    o.binding = bind_stage_textures(c, d, fn, cs.texture_modes, nullptr);
    for (uint32_t stage = 0; stage < 4; ++stage) {
        cs.texture_dims[stage] = o.binding.dims[stage];
        for (uint32_t k = 0; k < 3; ++k) fsu[(gfx::nv2a::kFsTexScale + stage) * 4 + k] = o.binding.scale[stage][k];
    }
    if (const char* why = gfx::nv2a::combiners_unsupported(cs)) {
        std::string formats;
        for (uint32_t stage = 0; stage < 4; ++stage)
            if (const uint32_t tex = ld(c, dev + 0xF78 + 4 * stage))
                formats += strf(" t%u format %#x size %08X data %08X;", stage, ld(c, tex + 12), ld(c, tex + 16), ld(c, tex + 4));
        unmodelled(fn, std::string(why) + formats);
    }
    // (The key hashed again only when the setup differs from the last one's.)
    thread_local gfx::nv2a::CombinerSetup last_setup;
    thread_local uint64_t last_key = 0;
    if (!last_key || !(cs == last_setup)) last_setup = cs, last_key = cs.hash() ^ 2;
    const uint64_t fs_key = last_key;
    auto& fs_code = shader_code(d, fs_key);
    if (fs_code.empty()) fs_code = gfx::nv2a::combiners(cs), d.fs_setups[fs_key] = cs;
    gfx::DrawCmd& cmd = o.cmd;
    cmd = gfx::DrawCmd{};
    cmd.vs_key = vs_key, cmd.fs_key = fs_key, cmd.vs_code = &vs_code, cmd.fs_code = &fs_code;
    if (const auto* p = find_kept(d, d.vs_programs, vs_key)) cmd.vs_program = p;
    if (const auto* p = find_kept(d, d.fs_setups, fs_key)) cmd.fs_setup = p;
    o.position_at = passthrough ? nullptr : find_kept(d, d.position_matrix, vs_key);
    o.camera_at = passthrough ? nullptr : find_kept(d, d.camera_matrix, vs_key);
    if (!fixed_pixels) {
        for (uint32_t i = 0; i < 8; ++i) {
            color_to_float(rs(kRsPsConstant0 + i), &fsu[(gfx::nv2a::kFsC0 + i) * 4]);
            color_to_float(rs(kRsPsConstant1 + i), &fsu[(gfx::nv2a::kFsC1 + i) * 4]);
        }
        color_to_float(rs(kRsPsFinalC0), &fsu[gfx::nv2a::kFsFinalC0 * 4]);
        color_to_float(rs(kRsPsFinalC1), &fsu[gfx::nv2a::kFsFinalC1 * 4]);
    }
    color_to_float(rs(kRsFogColor), &fsu[gfx::nv2a::kFsFogColor * 4]);
    fsu[gfx::nv2a::kFsAlphaRef * 4] = float(rs(kRsAlphaRef) & 0xFF);

    // Fixed-function state.
    cmd.blend = rs(kRsAlphaBlendEnable);
    if (cmd.blend) {
        cmd.src_color = cmd.src_alpha = blend_factor(fn, rs(kRsSrcBlend));
        cmd.dst_color = cmd.dst_alpha = blend_factor(fn, rs(kRsDestBlend));
        cmd.color_op = cmd.alpha_op = blend_op(fn, rs(kRsBlendOp));
    }
    color_to_float(rs(kRsBlendColor), cmd.blend_constant);
    const uint32_t cw = rs(kRsColorWriteEnable);
    cmd.write_mask = uint8_t((cw >> 16 & 1) | (cw >> 8 & 1) << 1 | (cw & 1) << 2 | (cw >> 24 & 1) << 3);
    const uint32_t zenable = rs(kRsZEnable);
    if (zenable == 2) notice_once(d, "w-buffering (D3DZB_USEW, drawn as z)");
    // States still unmodelled are reported when a draw uses them (their
    // table entries: D3DRS_FILLMODE 139, BACKFILLMODE 140, LOGICOP 150, as
    // their setters, 0x177CDC on, have them; D3DTSS_COLORKEYOP 9, COLORSIGN 10).
    for (const uint32_t fill : {rs(139), rs(140)})
        if (fill && fill != 0x1B02u) notice_once(d, "point or wireframe fill (D3DRS_FILLMODE, D3DRS_BACKFILLMODE: drawn solid)");
    if (rs(150)) notice_once(d, "a logic op (D3DRS_LOGICOP: blended as without)");
    // Never translated before, and said nowhere: flat shading (D3DSHADE_FLAT
    // 0x1D00: colours interpolated as Gouraud's) and texture coordinate
    // wrapping (D3DRS_WRAP0-3: D3DWRAP_U/V/W, wrapped the short way round;
    // drawn the long way, a seam's triangles smear the whole texture).
    if (rs(kRsShadeMode) == 0x1D00u) notice_once(d, "flat shading (D3DRS_SHADEMODE D3DSHADE_FLAT: colours interpolated)");
    for (uint32_t stage = 0; stage < 4; ++stage)
        if (rs(kRsWrap0 + stage) && (cs.texture_modes >> (5 * stage) & 0x1F))
            notice_once(d, "texture coordinate wrapping (D3DRS_WRAP0-3: coordinates interpolated without it)");
    for (uint32_t stage = 0; stage < 4; ++stage) {
        if (!(cs.texture_modes >> (5 * stage) & 0x1F)) continue;
        if (ld(c, g_texture_state + 4 * (32 * stage + 0x9))) notice_once(d, "colour keys (D3DTSS_COLORKEYOP: texels kept)");
        if (ld(c, g_texture_state + 4 * (32 * stage + 0xA))) notice_once(d, "signed texture channels (D3DTSS_COLORSIGN: read unsigned)");
    }
    cmd.depth_test = zenable != 0;
    cmd.depth_write = zenable != 0 && rs(kRsZWriteEnable);
    cmd.depth_compare = compare(fn, rs(kRsZFunc));
    cmd.stencil_test = rs(kRsStencilEnable);
    if (cmd.stencil_test) {
        cmd.stencil_compare = compare(fn, rs(kRsStencilFunc));
        cmd.stencil_fail = stencil_op(fn, rs(kRsStencilFail));
        cmd.stencil_depth_fail = stencil_op(fn, rs(kRsStencilZFail));
        cmd.stencil_pass = stencil_op(fn, rs(kRsStencilPass));
        cmd.stencil_ref = uint8_t(rs(kRsStencilRef));
        cmd.stencil_read_mask = uint8_t(rs(kRsStencilMask));
        cmd.stencil_write_mask = uint8_t(rs(kRsStencilWriteMask));
    }
    const uint32_t cull = rs(kRsCullMode);
    // D3D's cull modes name the winding culled as it appears on screen:
    // D3DCULL_CW culls clockwise triangles, D3DCULL_CCW counter-clockwise
    // ones. (Checked on the attract sequence's books: the other way round,
    // pages read mirrored and the desk behind them vanishes.)
    // The polygon offset (polygon_offset.hpp): D3DRS_ZBIAS (toward the eye
    // for a positive bias, every primitive), else the simple states' own
    // offset for polygons whose fill mode's enable is on.
    const auto offset = polygon_offset::for_draw(int32_t(rs(kRsZBias)), rs(kRsPolygonOffsetZSlopeScale), rs(kRsPolygonOffsetZOffset),
                                                 rs(kRsPointOffsetEnable), rs(kRsWireFrameOffsetEnable), rs(kRsSolidOffsetEnable),
                                                 rs(kRsFillMode), prim);
    cmd.depth_bias = offset.bias;
    cmd.depth_slope = offset.slope;
    // D3DRS_LINEWIDTH, as SetRenderState_LineWidth (0x171570) gives the
    // GPU: the width times the supersampling scale, in eighths of a pixel
    // up to 63.875. The renderer draws at the guest's resolution, so the
    // width as set.
    if (prim >= 2 && prim <= 4) {
        cmd.line_width = std::clamp(std::bit_cast<float>(ld(c, g_render_state + 4 * kRsLineWidth)), 0.0f, 63.875f);
        if (cmd.line_width > 1 && !d.renderer->wide_lines()) notice_once(d, "lines wider than a pixel (this GPU draws only thin lines)");
    }
    cmd.cull = cull == 0x900 ? gfx::Cull::Clockwise : cull == 0x901 ? gfx::Cull::CounterClockwise : gfx::Cull::None;
    // The viewport's rectangle bounds what's drawn.
    cmd.scissor.x = int32_t(ld(c, dev + kDevViewport));
    cmd.scissor.y = int32_t(ld(c, dev + kDevViewport + 4));
    cmd.scissor.w = ld(c, dev + kDevViewport + 8);
    cmd.scissor.h = ld(c, dev + kDevViewport + 12);
    static std::atomic<uint64_t> blocks{0};  // (never one number twice, whichever the device or thread)
    o.fsu_id = blocks.fetch_add(1, std::memory_order_relaxed) + 1;
}

// What a draw's translation is made from, besides the textures' own
// (StageBinding::same_shape): the render-state and texture-state tables
// (with D3D's dirty flags and the z-bias and line-width slots among them,
// up to the device object), the device's flags, its shader words (the
// pixel shader, its final-combiner flag, the vertex shader, its handle or
// FVF and start) and light slots with each light's type, its viewport, the
// vertex shader's flags, each stage's texture and format, the primitive,
// the vertex inputs, and the loads into program memory. The draw before's
// translation is this draw's when they're the same.
// The tables run up to the device object: from the dirty flags, 0x4A8 bytes
// of D3D's data in XDK 5558 (register_d3d checks this build has it so).
constexpr uint32_t kStateTablesBytes = 0x4A8;
struct StateWords {
    uint32_t flags, shader[18], light_types[8], viewport[8], vs_flags, textures[4][3];
    uint32_t prim, mask, program[2];  // program: program_hash's, for draws with a program of the game's
};
static_assert(std::is_trivially_copyable_v<StateWords> && sizeof(StateWords) % 4 == 0);
void state_words(rt::Context& c, Device& d, uint32_t prim, uint32_t mask, StateWords& in) {
    std::memset(&in, 0, sizeof in);
    const uint32_t dev = g_device_storage;
    in.flags = ld(c, dev + 8);
    static_assert(kDevVertexShader == 0x790 && kDevLightSlots == 0x7A8);
    std::memcpy(in.shader, c.mem + dev + 0x780, sizeof in.shader);  // 0x780 to the last light slot (0x7C4)
    for (uint32_t k = 0; k < 8; ++k)
        if (const uint32_t rec = ld(c, dev + kDevLightSlots + 4 * k)) in.light_types[k] = ld(c, rec);
    std::memcpy(in.viewport, c.mem + dev + kDevViewport, sizeof in.viewport);
    in.vs_flags = ld(c, ld(c, dev + kDevVertexShader) + 4);
    for (uint32_t stage = 0; stage < 4; ++stage)
        if (const uint32_t tex = ld(c, dev + 0xF78 + 4 * stage)) in.textures[stage][0] = 1, in.textures[stage][1] = ld(c, tex + 12), in.textures[stage][2] = ld(c, tex + 16);
    in.prim = prim, in.mask = mask;
    // (As translate_state takes it: neither the fixed-function pipeline nor
    // pre-transformed vertices read program memory. A start past its end stops there.)
    if (const uint32_t start = ld(c, dev + kDevVertexShader + 8); (in.vs_flags & 0x12) == 0x10 && start < 136) {
        const uint64_t hash = program_hash(d, start);
        in.program[0] = uint32_t(hash), in.program[1] = uint32_t(hash >> 32);
    }
}
struct StateInputs {
    uint8_t tables[kStateTablesBytes];
    StateWords words;
};
// The translations of the last states drawn with: a frame goes from one
// material to the next and back, in much the same order as the frame before.
// So the draw before's is looked at first, then the one that came after that
// the last time, and only then is anything hashed; whichever is found has had
// all its inputs compared.
struct StateCache {
    static constexpr size_t kSets = 32, kWays = 4;
    static constexpr uint32_t kNone = UINT32_MAX;
    struct Entry {
        bool valid = false;
        uint64_t hash = 0;       // of `in`
        uint32_t next = kNone;   // the entry that came after it
        StateInputs in;
        Translated tr;
        bool made_from(const StateWords& words, const uint8_t* tables) const {
            return valid && std::memcmp(&in.words, &words, sizeof words) == 0 && std::memcmp(in.tables, tables, sizeof in.tables) == 0;
        }
    };
    uint64_t device = 0;  // the Device's serial it is for
    uint64_t dropped = 0;  // its textures_dropped when made (it points at textures)
    std::vector<Entry> entries;  // kSets sets of kWays, made with the first draw (a thread that never draws has none)
    std::array<uint8_t, kSets> turn{};  // each set's entry to give up next
    uint32_t last = 0;  // the draw before's
    uint64_t hits = 0, misses = 0, earlier = 0, checked = 0, differed = 0;  // earlier: of the hits, those not the draw before's
    // The one made from these inputs; null for none, `hash` then theirs.
    Entry* find(const StateWords& words, const uint8_t* tables, uint64_t& hash) {
        Entry& before = entries[last];
        if (before.made_from(words, tables)) return &before;
        if (before.next != kNone && before.next != last && entries[before.next].made_from(words, tables)) return &entries[before.next];
        hash = hash_bytes(tables, kStateTablesBytes, hash_bytes(reinterpret_cast<const uint8_t*>(&words), sizeof words));
        Entry* const set = &entries[(hash >> 32) % kSets * kWays];
        for (size_t way = 0; way < kWays; ++way)
            if (set[way].hash == hash && set[way].made_from(words, tables)) return &set[way];
        return nullptr;
    }
    // Where a new one goes, its hash noted.
    Entry& place(uint64_t hash) {
        const size_t set = (hash >> 32) % kSets;
        Entry& e = entries[set * kWays + turn[set]];
        turn[set] = uint8_t((turn[set] + 1) % kWays);
        e.hash = hash;
        return e;
    }
    // The one this draw has.
    void drawn(const Entry& e) {
        const auto at = uint32_t(&e - entries.data());
        if (at != last) entries[last].next = at;
        last = at;
    }
};
StateCache& state_cache(const Device& d) {
    thread_local StateCache cache;
    if (cache.device != d.serial || cache.dropped != d.textures_dropped) {
        if (cache.entries.empty()) cache.entries.resize(StateCache::kSets * StateCache::kWays);
        for (StateCache::Entry& e : cache.entries) e.valid = false;
        cache.device = d.serial, cache.dropped = d.textures_dropped;
    }
    return cache;
}
// QILIN_CHECK_STATE_CACHE=1: each draw whose translation is the draw
// before's translated again too, any difference reported.
bool check_state_cache() {
    static const bool on = std::getenv("QILIN_CHECK_STATE_CACHE") != nullptr;
    return on;
}
void compare_translations(const Device& d, const char* fn, StateCache& sc, const Translated& a, const Translated& fresh) {
    const gfx::DrawCmd &x = a.cmd, &y = fresh.cmd;
    std::string what;
    auto differs = [&](bool same, const char* name) {
        if (!same) what += std::string(what.empty() ? "" : ", ") + name;
    };
    differs(x.vs_key == y.vs_key && x.fs_key == y.fs_key && x.vs_code == y.vs_code && x.fs_code == y.fs_code && x.vs_program == y.vs_program &&
                x.fs_setup == y.fs_setup,
            "shaders");
    differs(a.cs == fresh.cs, "combiners");
    differs(a.fsu.size() == fresh.fsu.size() && std::memcmp(a.fsu.data(), fresh.fsu.data(), a.fsu.size() * 4) == 0, "pixel uniforms");
    differs(a.passthrough == fresh.passthrough && a.fixed_function == fresh.fixed_function && a.position_at == fresh.position_at && a.camera_at == fresh.camera_at, "vertex program kind");
    differs(x.blend == y.blend && x.src_color == y.src_color && x.dst_color == y.dst_color && x.src_alpha == y.src_alpha && x.dst_alpha == y.dst_alpha &&
                x.color_op == y.color_op && x.alpha_op == y.alpha_op && x.write_mask == y.write_mask &&
                std::memcmp(x.blend_constant, y.blend_constant, sizeof x.blend_constant) == 0,
            "blending");
    differs(std::bit_cast<uint32_t>(x.depth_bias) == std::bit_cast<uint32_t>(y.depth_bias) &&
                std::bit_cast<uint32_t>(x.depth_slope) == std::bit_cast<uint32_t>(y.depth_slope) &&
                std::bit_cast<uint32_t>(x.line_width) == std::bit_cast<uint32_t>(y.line_width),
            "bias or line width");
    differs(x.depth_test == y.depth_test && x.depth_write == y.depth_write && x.depth_compare == y.depth_compare && x.stencil_test == y.stencil_test &&
                x.stencil_compare == y.stencil_compare && x.stencil_fail == y.stencil_fail && x.stencil_depth_fail == y.stencil_depth_fail &&
                x.stencil_pass == y.stencil_pass && x.stencil_ref == y.stencil_ref && x.stencil_read_mask == y.stencil_read_mask &&
                x.stencil_write_mask == y.stencil_write_mask,
            "depth or stencil");
    differs(x.cull == y.cull && x.scissor.x == y.scissor.x && x.scissor.y == y.scissor.y && x.scissor.w == y.scissor.w && x.scissor.h == y.scissor.h,
            "cull or scissor");
    bool textures = true;
    for (uint32_t s = 0; s < 4; ++s) textures = textures && a.binding.textures[s] == fresh.binding.textures[s] && a.binding.samplers[s] == fresh.binding.samplers[s];
    differs(textures, "textures or samplers");
    ++sc.checked;
    if (what.empty()) return;
    if (++sc.differed <= 20)
        std::fprintf(stderr, "qilin: state cache: draw %llu of swap %u (%s) kept a translation that differs in %s\n",
                     (unsigned long long)(sc.hits + sc.misses), d.swaps, fn, what.c_str());
}

// A draw, as the original's state flush leaves the GPU, into the renderer.
// A draw's 16-bit indices where they are in guest memory, for primitives
// Vulkan draws as they are (seq is then unused; GBTGhoulies' and The
// Simpsons: Road Rage's).
struct RawIndices {
    const uint8_t* at = nullptr;
    uint32_t count = 0;
    int32_t base_vertex = 0;  // added to each
};
// FSR 3's scene ends (Renderer::end_scene): with the reprojection and the
// lens, from the projection most of this frame's 3D draws used and last frame's.
void end_fsr3_scene(Device& d) {
    d.scene.ended = true;
    const Device::Scene::Seen* now = nullptr;
    for (const auto& [key, seen] : d.scene.cameras)
        if (!now || seen.draws > now->draws) now = &seen;
    scene_motion::Camera cam;
    if (now && d.scene.had) cam = scene_motion::find_camera(d.scene.before, now->screen, now->clip, d.scene.width, d.scene.height);
    d.scene.had = now != nullptr;
    if (now) d.scene.before = now->screen;
    gfx::Renderer::SceneEnd e;
    e.camera = cam.found;
    e.cut = cam.cut;
    std::copy(cam.reproject.begin(), cam.reproject.end(), e.reproject);
    e.fov_y = cam.fov_y, e.near_plane = cam.near_plane, e.far_plane = cam.far_plane;
    static const bool trace = std::getenv("QILIN_FSR3_TRACE") != nullptr;
    if (trace)
        std::fprintf(stderr, "qilin: FSR 3 frame %u: %zu camera matrices, the most drawn %u times%s%s; fov %.1f, planes %.2f to %.0f; %u draws moved on their own\n",
                     d.swaps, d.scene.cameras.size(), now ? now->draws : 0u, cam.found ? "" : ", no motion", cam.cut ? ", a cut" : "",
                     double(cam.fov_y) * 57.29578, double(cam.near_plane), double(cam.far_plane), d.scene.moved);
    d.renderer->end_scene(e);
}

// FSR 3, at a Swap: the scene ended if the HUD didn't end it.
void next_fsr3_frame(Device& d) {
    if (d.picture.fsr3 && d.scene.drawn && !d.scene.ended) end_fsr3_scene(d);
    if (!d.scene.drawn) d.scene.had = false;
    d.scene.cameras.clear();
    d.scene.occurrences.clear();
    d.scene.moved = 0;
    if (d.swaps >= d.scene.swept + 600) {  // the draws not seen lately forgotten
        d.scene.swept = d.swaps;
        std::erase_if(d.scene.objects, [&](const auto& e) { return e.second.swap + 2 < d.swaps; });
    }
    d.scene.drawn = d.scene.ended = false;
}

void issue_draw(rt::Context& c, Device& d, const char* fn, uint32_t prim, Vertices&& v, std::vector<uint32_t> seq, bool indexed,
                const RawIndices& raw = {}) {
    st(c, g_device_storage + 8, ld(c, g_device_storage + 8) | 0x800u);
    if (!v.count) {
        t_spare_vertices = std::move(v), t_spare_sequence = std::move(seq);
        return;
    }
    // An attribute the vertices don't have reads the GPU's register for it:
    // the last value SetVertexData* wrote there (0, 0, 0, 1 if never written).
    for (uint32_t n = 0; n < 16; ++n) {
        if ((v.mask & (1u << n)) || !(d.attributes_written & (1u << n))) continue;
        v.mask |= 1u << n;
        static const bool off = [] { const char* e = std::getenv("QILIN_NO_VERTEX_CACHE"); return e && *e == '1'; }();
        if (off) {
            v.attr[n].resize(size_t(v.count) * 4);
            for (uint32_t i = 0; i < v.count; ++i) std::copy_n(d.attribute_values[n], 4, &v.attr[n][size_t(i) * 4]);
            continue;
        }
        v.attr[n].assign(d.attribute_values[n], d.attribute_values[n] + 4);  // one value, for every vertex
        v.constant |= 1u << n;
    }
    const uint32_t dev = g_device_storage;
    auto rs = [&](uint32_t i) { return ld(c, g_render_state + 4 * i); };

    // The back buffer, or a texture the game renders into.
    const auto [target_w, target_h] = apply_target(c, d, fn);

    // The draw's state, translated (translate_state): an earlier draw's
    // translation when all it is made from is as it was then (StateInputs;
    // a run of draws of one material, a material come back to), else made
    // again. The textures are bound at every draw: they are the same kind
    // as before, but not necessarily the same, and their memory is tracked
    // on its own.
    StateCache& sc = state_cache(d);
    StateWords words;
    state_words(c, d, prim, v.mask, words);
    rt::check(mem(c), g_dirty_flags, kStateTablesBytes, 0);
    const uint8_t* tables = c.mem + g_dirty_flags;
    uint64_t state_hash = 0;
    StateCache::Entry* kept = sc.find(words, tables, state_hash);
    bool hit = kept != nullptr;
    if (hit) {
        const StageBinding b = bind_stage_textures(c, d, fn, kept->tr.cs.texture_modes, &kept->tr.binding);
        hit = b.same_shape(kept->tr.binding);
        if (hit) kept->tr.binding = b;
    }
    StateCache::Entry& state = kept ? *kept : sc.place(state_hash);
    if (hit) {
        ++sc.hits;
        if (&state != &sc.entries[sc.last]) ++sc.earlier;
        if (check_state_cache()) {
            Translated fresh;
            translate_state(c, d, fn, prim, v, fresh);
            compare_translations(d, fn, sc, state.tr, fresh);
        }
    } else {
        ++sc.misses;
        state.valid = false;  // (none, should the translation stop)
        translate_state(c, d, fn, prim, v, state.tr);
        std::memcpy(state.in.tables, tables, sizeof state.in.tables);
        std::memcpy(&state.in.words, &words, sizeof words);
        state.valid = true;
    }
    sc.drawn(state);
    static const bool stats = std::getenv("QILIN_DRAW_STATS") != nullptr;
    if (stats && (sc.hits + sc.misses) % 100000 == 0)
        std::fprintf(stderr, "qilin: state cache: %llu draws, %.1f%% translated as the one before, %.1f%% as an earlier one%s\n", (unsigned long long)(sc.hits + sc.misses),
                     100.0 * double(sc.hits - sc.earlier) / double(sc.hits + sc.misses), 100.0 * double(sc.earlier) / double(sc.hits + sc.misses),
                     check_state_cache() ? strf(" (%llu checked, %llu differed)", (unsigned long long)sc.checked, (unsigned long long)sc.differed).c_str() : "");
    const Translated& tr = state.tr;
    gfx::DrawCmd cmd = tr.cmd;
    for (uint32_t stage = 0; stage < 4; ++stage) cmd.textures[stage] = tr.binding.textures[stage], cmd.samplers[stage] = tr.binding.samplers[stage];
    const bool passthrough = tr.passthrough, fixed_function = tr.fixed_function;
    const gfx::nv2a::CombinerSetup& cs = tr.cs;
    if (passthrough) passthrough_constants(c, d);

    // Vertex constants, with the viewport's and the renderer's own.
    thread_local std::vector<float> vsu;
    vsu.resize(size_t(gfx::nv2a::kVsUniformVec4s) * 4);
    std::memcpy(vsu.data(), d.vs_constants, sizeof d.vs_constants);
    std::fill(vsu.begin() + sizeof d.vs_constants / sizeof(float), vsu.end(), 0.0f);
    viewport_constants(c, &vsu[58 * 4], &vsu[59 * 4]);  // c-38, c-37
    if (fixed_function && (ld(c, g_dirty_flags) & 0x80000000u)) {
        // The title's composite (SetModelView), already to the screen: the
        // program's screen-space step only divides by w.
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row) vsu[size_t(col) * 4 + size_t(row)] = d.composite[row * 4 + col];
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row) vsu[16 + size_t(col) * 4 + size_t(row)] = d.model_view[row * 4 + col];
        const float one[4] = {1, 1, 1, 0}, zero[4] = {};
        std::copy_n(one, 4, &vsu[58 * 4]);
        std::copy_n(zero, 4, &vsu[59 * 4]);
    } else if (fixed_function) {
        composite_constants(c, d.composite_cache, vsu.data());  // c0-c3, and the model view in c4-c7 (the program's own constants aren't used)
    }
    if (fixed_function) {
        texture_transform_constants(c, ld(c, dev + kDevVertexShader + 4), &vsu[10 * 4]);
        const Lighting lit = lighting_of(c, fn, ld(c, dev + kDevVertexShader + 4));
        if (lit.on) lighting_constants(c, lit, vsu.data());
    }
    if (prim == 1) {
        // The point size's constants (fixed_function_program): c8 the
        // attenuation (C, B, 0, A), c9 (viewport height × size, or the size,
        // minimum, maximum, 0); the screen uniform's w the size for programs
        // that don't write oPts.
        auto rf = [&](uint32_t i) { return std::bit_cast<float>(rs(i)); };
        const float vh = float(ld(c, dev + kDevViewport + 12));
        const float scale = rs(kRsPointScaleEnable) ? vh : 1.0f;
        const float c8[4] = {rf(kRsPointScaleC), rf(kRsPointScaleB), 0.0f, rf(kRsPointScaleA)};
        const float c9[4] = {scale * rf(kRsPointSize), rf(kRsPointSizeMin), std::min(rf(kRsPointSizeMax), 63.875f), 0.0f};
        if (fixed_function) std::copy_n(c8, 4, &vsu[8 * 4]), std::copy_n(c9, 4, &vsu[9 * 4]);
        vsu[gfx::nv2a::kVsScreen * 4 + 3] = rf(kRsPointSize);
    }
    const float zscale = std::bit_cast<float>(ld(c, dev + 0x944));
    vsu[gfx::nv2a::kVsScreen * 4 + 0] = 2.0f / float(target_w);
    vsu[gfx::nv2a::kVsScreen * 4 + 1] = 2.0f / float(target_h);
    vsu[gfx::nv2a::kVsScreen * 4 + 2] = zscale > 0 ? 1.0f / zscale : 1.0f;
    vsu[gfx::nv2a::kVsPixels * 4] = float(d.renderer->resolution_scale_y());
    vsu[gfx::nv2a::kVsPixels * 4 + 1] = 1.0f;  // the HUD's squeeze across, and the x it's about (flat_overlay)
    vsu[gfx::nv2a::kVsPixels * 4 + 2] = 0.0f;

    // Flat: placed by a position matrix with no perspective (the HUD, the
    // menus' and pages' pictures and text), and where on screen across.
    bool flat = false;
    float flat_x0 = 0, flat_x1 = 0, flat_y0 = 0, flat_y1 = 0;
    // (Positions in the vertex arena are converted again for it: attr[0] was
    // then what an earlier draw left there, its places another draw's, and
    // read past its end where that draw had fewer vertices.)
    const bool in_arena = v.arena[0] != gfx::DrawCmd::kNoArena;
    const bool placed = in_arena ? v.positions != nullptr : (v.mask & 1) && !v.attr[0].empty();
    thread_local Floats converted;
    const auto flat_matrix = [&] {  // no perspective in its w row
        if (!tr.position_at || *tr.position_at < 0) return false;
        const float* w = &vsu[size_t(*tr.position_at) * 4 + 12];
        return w[0] == 0 && w[1] == 0 && w[2] == 0 && w[3] != 0;
    };
    if (placed && in_arena && (passthrough || flat_matrix())) {
        converted.resize(size_t(v.count) * 4);
        convert_attribute_run(v.positions, v.position_stride, v.count, v.position_format, converted.data());
    }
    const Floats& positions = in_arena ? converted : v.attr[0];
    const bool one_position = !in_arena && (v.constant & 1);
    if (const int* at = placed ? tr.position_at : nullptr; at && *at >= 0) {
        const float* m = &vsu[size_t(*at) * 4];  // the x row at m[0], the w row at m[12]
        if (m[12] == 0 && m[13] == 0 && m[14] == 0 && m[15] != 0) {
            const float sx = vsu[(96 - 38) * 4], ox = vsu[(96 - 37) * 4], sy = vsu[(96 - 38) * 4 + 1], oy = vsu[(96 - 37) * 4 + 1];
            flat_x0 = flat_y0 = INFINITY, flat_x1 = flat_y1 = -INFINITY;
            for (uint32_t i = 0; i < v.count; ++i) {
                const float* p = &positions[one_position ? 0 : size_t(i) * 4];
                const float x = (p[0] * m[0] + p[1] * m[1] + p[2] * m[2] + p[3] * m[3]) * sx / (p[3] * m[15]) + ox;
                const float y = (p[0] * m[4] + p[1] * m[5] + p[2] * m[6] + p[3] * m[7]) * sy / (p[3] * m[15]) + oy;
                flat_x0 = std::min(flat_x0, x), flat_x1 = std::max(flat_x1, x);
                flat_y0 = std::min(flat_y0, y), flat_y1 = std::max(flat_y1, y);
            }
            flat = v.count > 0;
        }
    } else if (passthrough && placed) {
        // Pre-transformed vertices (this game's menus, buttons and text):
        // screen positions already, scaled by c-96 and offset by c-95.
        const float sx = vsu[0], ox = vsu[4], sy = vsu[1], oy = vsu[5];
        flat_x0 = flat_y0 = INFINITY, flat_x1 = flat_y1 = -INFINITY;
        for (uint32_t i = 0; i < v.count; ++i) {
            const float* p = &positions[one_position ? 0 : size_t(i) * 4];
            const float x = p[0] * sx + ox, y = p[1] * sy + oy;
            flat_x0 = std::min(flat_x0, x), flat_x1 = std::max(flat_x1, x);
            flat_y0 = std::min(flat_y0, y), flat_y1 = std::max(flat_y1, y);
        }
        flat = v.count > 0;
    }
    // The HUD at its own shape on pictures wider than 4:3. The game lays its
    // 2D out in 640×480 and, for 16:9, lets the TV stretch it with the 3D;
    // what it draws flat across the whole frame (its menus and pages draw in
    // a 4:3 viewport of their own, already their shape) is squeezed back by
    // 4:3 over the picture's shape, about the screen's edge it's nearest (a
    // part within the left or right third) or its middle. Pictures across
    // the whole frame (videos, fades) stay as they are. A part is the line
    // it's on: the flat draws of this frame and the last that share its
    // height and sit within 3% of the frame's width of it, as the game draws
    // a line of text in pieces (the pause menu's "Chapter 1, Scene 9:
    // Basement" in three), which would otherwise each go their own way.
    const platform::Settings* hs = d.config.settings;
    //
    // Custom placement (the settings' hud_placement): the in-game HUD's
    // corners (fixed-function text and pre-transformed boxes alike; the
    // menus are in a 4:3 viewport of their own) are moved, each corner's
    // pieces together, to the insets asked for from the screen's edges,
    // squeezed about their own side (hud::corner_placement), at any HUD
    // setting but "stretched", which only moves them.
    // (A loading page has its shape whole: swap.)
    const bool page_drawn = game_loading_drawn();
    const bool squeeze_hud = hs && !page_drawn && hs->hud != platform::Settings::Hud::Stretched && d.aspect > 4.0f / 3.0f + 1e-3f;
    const bool custom_hud = hs && !page_drawn && hs->hud_placement == platform::Settings::HudPlacement::Custom;
    // Riding without the HUD (Settings::hide_hud): its flat pieces, not a
    // fade across the picture. The pause and every other page have theirs.
    if (flat && hs && hs->hide_hud && d.no_hud && !lens_flares_drawn() && hud::riding_piece(flat_x0, flat_x1, flat_y0, flat_y1, float(target_w), float(target_h)) &&
        std::ranges::find(d.frame_buffers, ld(c, dev + kDevRenderTarget)) != d.frame_buffers.end())
        return;
    hud::Offset hud_offset;
    if (!flat && squeeze_hud) {  // the girl to choose, beside her name
        const float x = float(ld(c, dev + kDevViewport)), y = float(ld(c, dev + kDevViewport + 4));
        const hud::Rect view{x, x + float(ld(c, dev + kDevViewport + 8)), y, y + float(ld(c, dev + kDevViewport + 12))};
        if (const int side = hud::portrait_side(view, float(target_w), float(target_h));
            side && std::ranges::find(d.frame_buffers, ld(c, dev + kDevRenderTarget)) != d.frame_buffers.end()) {
            if (std::ranges::find(d.portraits_now, view) == d.portraits_now.end()) d.portraits_now.push_back(view);
            hud_offset.x = hud::portrait_shift(view, (4.0f / 3.0f) / d.aspect, hs->hud == platform::Settings::Hud::Middle ? float(target_w) * 0.5f : side < 0 ? 0.0f : float(target_w));
        }
    }
    if (flat && lens_flares_drawn()) {
        // A lens flare's rings lie on the line from the sun through the picture's middle, as the 3D camera sees it: they
        // stay there, each in its own shape. (Taken for the HUD's, each went towards the edge or the middle it was
        // nearest to, away from the sun.)
        if (d.aspect > 4.0f / 3.0f + 1e-3f) {
            vsu[gfx::nv2a::kVsPixels * 4 + 1] = (4.0f / 3.0f) / d.aspect;
            vsu[gfx::nv2a::kVsPixels * 4 + 2] = (flat_x0 + flat_x1) * 0.5f;
        }
    } else if (flat && (squeeze_hud || custom_hud)) {
        const uint32_t target = ld(c, dev + kDevRenderTarget);
        const bool frame_buffer = std::find(d.frame_buffers.begin(), d.frame_buffers.end(), target) != d.frame_buffers.end();
        const float w = float(target_w);
        if (frame_buffer && ld(c, dev + kDevViewport) == 0 && ld(c, dev + kDevViewport + 8) == target_w && flat_x1 - flat_x0 < 0.9f * w) {
            d.flat_now.push_back({flat_x0, flat_x1, flat_y0, flat_y1});
            float lo = flat_x0, hi = flat_x1;
            const float gap = 0.03f * w, h = flat_y1 - flat_y0;
            // Within a panel that doesn't reach the frame's edges (the
            // minigames' menu: each button a frame of tiles round its box and
            // text, the description a frame round a box), the panel's place
            // is its pieces': each line on its own went to its nearest edge,
            // or, joined to the next panel's, stayed as it was, tearing the
            // frames from their buttons and text at 16:9.
            bool page = false;
            for (const auto& b : d.flat_panels)
                if (flat_x0 >= b[0] - 1 && flat_x1 <= b[1] + 1 && flat_y0 >= b[2] - 1 && flat_y1 <= b[3] + 1 && b[0] > 0.02f * w &&
                    b[1] < 0.98f * w) {
                    lo = b[0], hi = b[1], page = true;
                    break;
                }
            for (bool grew = !page; grew;) {
                grew = false;
                for (const auto* list : {&d.flat_before, &d.flat_now})
                    for (const auto& r : *list) {
                        const float shared = std::min(r[3], flat_y1) - std::max(r[2], flat_y0);
                        if (shared <= 0.5f * std::min(h, r[3] - r[2]) || std::fabs(r[3] - r[2] - h) > 0.25f * std::max(h, r[3] - r[2]) ||
                            r[0] > hi + gap || r[1] < lo - gap)
                            continue;  // not on its line: another height, or apart
                        // Two wide boxes side by side with a gap between are
                        // two parts of the HUD, not one line of text: the
                        // stables' stamina bar (225-417) and the "Talk" prompt
                        // beside it (421-625) went together to the middle,
                        // the prompt out of line with the others below it and
                        // its text (drawn by the letter) left at the right.
                        if (r[1] - r[0] > 0.1f * w && hi - lo > 0.1f * w && (r[0] > hi || r[1] < lo)) continue;
                        if (r[0] < lo || r[1] > hi) lo = std::min(lo, r[0]), hi = std::max(hi, r[1]), grew = true;
                    }
            }
            // A row of pieces across the whole frame is a backdrop drawn in
            // tiles (this game's menus): it stays across the whole picture.
            const int hangs = page ? 0 : hi - lo < 0.9f * w ? 0 : hud::hangs_from(lo, hi, w);
            if (page || hi - lo < 0.9f * w || hangs) {
                const float centre = (lo + hi) * 0.5f;
                const float k = squeeze_hud ? (4.0f / 3.0f) / d.aspect : 1.0f;
                float about = hs->hud == platform::Settings::Hud::Middle ? w * 0.5f : centre < w / 3 ? 0.0f : centre > w * 2 / 3 ? w : w * 0.5f;
                if (hangs) about = hangs < 0 ? 0.0f : w;
                if (hs->hud != platform::Settings::Hud::Middle)
                    for (const auto& b : d.portraits_before)
                        if (lo >= b[0] - 1 && hi <= b[1] + 1 && flat_y0 >= b[2] - 1 && flat_y1 <= b[3] + 1)
                            about = hud::portrait_side(b, w, float(target_h)) < 0 ? 0.0f : w;
                hud::Placement p;
                if (custom_hud && !hangs && hud::corner_placement({lo, hi, flat_y0, flat_y1}, d.flat_before, w, float(target_h), k, hs->hud_inset_x,
                                                        hs->hud_inset_y, &p))
                    about = p.about, hud_offset = p.offset;
                vsu[gfx::nv2a::kVsPixels * 4 + 1] = k;
                vsu[gfx::nv2a::kVsPixels * 4 + 2] = about;
            }
        }
    }
    if (hud_offset.x != 0 || hud_offset.y != 0) {
        // Programs apply c-37 after projection (XYZRHW quads c-95): moved
        // there, before the squeeze across, so the size is kept.
        float* offset = &vsu[(passthrough ? 1 : 59) * 4];
        offset[0] += hud_offset.x / vsu[gfx::nv2a::kVsPixels * 4 + 1];
        offset[1] += hud_offset.y;
    }


    cmd.primitive = convert_primitive(fn, prim, seq, indexed);
    cmd.inputs = v.mask;
    cmd.vertex_count = v.count;
    for (uint32_t n = 0; n < 16; ++n)
        if (v.mask & (1u << n)) {
            cmd.attributes[n] = v.attr[n].data();
            cmd.arena[n] = v.arena[n];
            if (v.constant & (1u << n)) cmd.constant_inputs |= 1u << n;
        }
    if (raw.at) cmd.indices_u16 = raw.at, cmd.index_count = raw.count, cmd.base_vertex = raw.base_vertex;
    else if (indexed) cmd.indices = seq.data(), cmd.index_count = uint32_t(seq.size());
    cmd.vs_uniforms = vsu.data();
    cmd.fs_uniforms = tr.fsu.data(), cmd.fs_uniforms_id = tr.fsu_id;
    if (trace_draws(d)) {
        const uint32_t cw = rs(kRsColorWriteEnable), zenable = rs(kRsZEnable), cull = rs(kRsCullMode);
        std::string t;
        for (uint32_t stage = 0; stage < 4; ++stage)
            if (const uint32_t tex = ld(c, dev + 0xF78 + 4 * stage); tex && cmd.textures[stage])
                t += strf(" t%u=%08X/%x", stage, ld(c, tex + 4), (ld(c, tex + 12) >> 8) & 0xFF);
        const uint32_t target = ld(c, dev + kDevRenderTarget), depth = ld(c, dev + kDevDepth);
        const std::string line =
            strf("draw %u %s rt=%08X zs=%08X %ux%u vp=%d,%d %ux%u prim=%u n=%u %s%s blend=%u %x/%x/%x z=%u/%u/%x st=%u zb=%u cw=%08X a=%u/%u "
                 "cull=%x modes=%x c0=%08X/%08X vs=%08X%s\n",
                 d.swaps, fn, ld(c, target + 4), depth ? ld(c, depth + 4) : 0u, target_w, target_h, cmd.scissor.x, cmd.scissor.y,
                 cmd.scissor.w, cmd.scissor.h, prim, v.count, passthrough ? "xyzrhw" : fixed_function ? "ff" : "prog", t.c_str(),
                 rs(kRsAlphaBlendEnable), rs(kRsSrcBlend), rs(kRsDestBlend), rs(kRsBlendOp), zenable, rs(kRsZWriteEnable), rs(kRsZFunc),
                 rs(kRsStencilEnable), ld(c, g_render_state + 4 * kRsZBias), cw, rs(kRsAlphaTestEnable), rs(kRsAlphaRef), cull, cs.texture_modes,
                 rs(kRsPsRgbInputs), rs(kRsPsRgbOutputs), ld(c, dev + kDevVertexShader),
                 flat ? strf(" flat=%.0f..%.0f,%.0f..%.0f", double(flat_x0), double(flat_x1), double(flat_y0), double(flat_y1)).c_str() : "");
        // A capture (F9) has every draw of its first frame, and of the others
        // those that draw into a texture, sample one the game draws into, or
        // have a depth bias (the shadows, the effects), with their details: a
        // whole frame's details are megabytes.
        const bool capturing = gfx::capture::active();
        bool noteworthy = true;
        if (capturing) {
            noteworthy = ld(c, g_render_state + 4 * kRsZBias) != 0 || std::ranges::find(d.frame_buffers, target) == d.frame_buffers.end();
            for (uint32_t stage = 0; stage < 4 && !noteworthy; ++stage)
                for (const auto& [addr, tt] : d.targets)
                    if (cmd.textures[stage] && tt.texture.id == cmd.textures[stage]) noteworthy = true;
        }
        if (noteworthy || d.swaps + gfx::capture::kFrames == gfx::capture::until()) trace_line(line);
        // QILIN_TRACE_DETAIL=1: each logged draw's stencil, alpha test, combiners and positions too.
        static const bool detail = std::getenv("QILIN_TRACE_DETAIL") != nullptr;
        if (capturing ? noteworthy : (detail && trace_wanted(line))) {
            std::string x = strf("  stencil f=%u ref=%u mask=%x/%x ops=%u/%u/%u alpha f=%u ref=%u combiners=%u final=%08X/%08X modes=%x in=%x dot=%x\n",
                                 rs(kRsStencilFunc), rs(kRsStencilRef), rs(kRsStencilMask), rs(kRsStencilWriteMask), rs(kRsStencilFail),
                                 rs(kRsStencilZFail), rs(kRsStencilPass), rs(kRsAlphaFunc), rs(kRsAlphaRef), cs.combiner_count, cs.final_abcd,
                                 cs.final_efgh, cs.texture_modes, cs.input_texture, cs.dot_mapping);
            {
                auto fl = [&](uint32_t a) { return double(std::bit_cast<float>(ld(c, a))); };
                const uint32_t m = g_device_storage + kDevMaterial;
                x += strf("  lighting=%u colourvertex=%u sources=%u/%u/%u ambient=%08X material d=(%.3g %.3g %.3g) a=(%.3g %.3g %.3g) e=(%.3g %.3g %.3g)\n",
                          rs(kRsLighting), rs(kRsColorVertex), rs(kRsDiffuseMaterialSource), rs(kRsAmbientMaterialSource),
                          rs(kRsEmissiveMaterialSource), rs(kRsAmbient), fl(m), fl(m + 4), fl(m + 8), fl(m + 16), fl(m + 20), fl(m + 24),
                          fl(m + 48), fl(m + 52), fl(m + 56));
                {
                    std::vector<float> k(4 * 192, 0.0f);
                    if (rs(kRsLighting)) lighting_constants(c, lighting_of(c, "trace", ld(c, g_device_storage + kDevVertexShader + 4)), k.data());
                    auto len = [&](int reg) { return std::sqrt(double(k[4 * reg]) * k[4 * reg] + double(k[4 * reg + 1]) * k[4 * reg + 1] + double(k[4 * reg + 2]) * k[4 * reg + 2]); };
                    x += strf("  normalize=%u normal matrix rows' lengths %.4g %.4g %.4g\n", rs(kRsNormalizeNormals), len(kCNormal), len(kCNormal + 1), len(kCNormal + 2));
                }
                {
                    const uint32_t ttf = ld(c, g_texture_state + 4 * kTsTextureTransformFlags);
                    x += strf("  stage 0 texture transform %#x", ttf);
                    if (ttf)
                        for (int k = 0; k < 16; ++k)
                            x += strf(k % 4 ? " %.3g" : " | %.3g", fl(g_device_storage + kDevTransforms + 64 * kTsTexture0 + 4 * uint32_t(k)));
                    x += strf(" fvf %#x\n", ld(c, g_device_storage + kDevVertexShader + 4));
                }
                x += strf("  fog=%u table=%u range=%u start=%g end=%g density=%g colour=%08X\n", rs(kRsFogEnable), rs(kRsFogTableMode),
                          rs(kRsRangeFogEnable), fl(g_render_state + 4 * kRsFogStart), fl(g_render_state + 4 * kRsFogEnd),
                          fl(g_render_state + 4 * kRsFogDensity), rs(kRsFogColor));
                for (uint32_t k = 0; k < 8; ++k)
                    if (const uint32_t rec = ld(c, g_device_storage + kDevLightSlots + 4 * k))
                        x += strf("  light %u type %u d=(%.3g %.3g %.3g) a=(%.3g %.3g %.3g) dir=(%.3g %.3g %.3g)\n", k, ld(c, rec), fl(rec + 4),
                                  fl(rec + 8), fl(rec + 12), fl(rec + 36), fl(rec + 40), fl(rec + 44), fl(rec + 0x40), fl(rec + 0x44), fl(rec + 0x48));
            }
            for (uint32_t i = 0; i < 8 && i < (cs.combiner_count & 0xFF); ++i)
                x += strf("  stage %u rgb %08X>%08X alpha %08X>%08X c0=%08X c1=%08X\n", i, cs.rgb_inputs[i], cs.rgb_outputs[i], cs.alpha_inputs[i],
                          cs.alpha_outputs[i], rs(kRsPsConstant0 + i), rs(kRsPsConstant1 + i));
            for (uint32_t i = 0; i < v.count && i < 4; ++i) {
                x += strf("  v%u", i);
                for (uint32_t n = 0; n < 16; ++n)
                    if ((v.mask & (1u << n)) && v.arena[n] == gfx::DrawCmd::kNoArena &&  // not those in the arena (QILIN_NO_VERTEX_CACHE=1 for them)
                        v.attr[n].size() >= ((v.constant & (1u << n)) ? 0 : i * 4) + 4) {
                        const float* a = v.attr[n].data() + ((v.constant & (1u << n)) ? 0 : i * 4);
                        x += strf(" a%u=(%.3g %.3g %.3g %.3g)", n, a[0], a[1], a[2], a[3]);
                    }
                x += "\n";
            }
            if (capturing) {  // the program's first constants and the viewport's (c-38, c-37)
                for (int k : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, -38, -37}) {
                    const float* q = &vsu[size_t(96 + k) * 4];
                    x += strf("%sc%d=(%.9g %.9g %.9g %.9g)", k % 4 == 0 || k == -38 ? "\n  " : " ", k, double(q[0]), double(q[1]), double(q[2]), double(q[3]));
                }
                x += "\n";
                gfx::capture::write(x);
            } else {
                std::fputs(x.c_str(), stderr);
            }
        }
        const std::string capture_dir = capturing ? qilin::utf8_path(gfx::capture::dir()) : std::string();
        static const std::string trace_dump = qilin::environment_utf8("QILIN_TRACE_DUMP");  // a folder, in UTF-8
        if (const char* dir = capturing ? capture_dir.c_str() : trace_dump.c_str(); *dir && (capturing || trace_wanted(line))) {
            static uint32_t n = 0;
            for (uint32_t stage = 0; stage < 4; ++stage)
                for (const auto& [addr, tt] : d.targets)
                    if (cmd.textures[stage] && tt.texture.id == cmd.textures[stage]) {
                        // In a capture, once for each state of the target, and not without end.
                        if (capturing) {
                            if (!gfx::capture::want_target(addr)) continue;
                            gfx::capture::write(strf("  target %08X as %u_%04u_%08X.pam\n", addr, d.swaps, n, addr));
                        }
                        const gfx::Image im = d.renderer->read_render_target(tt.texture.id);
                        if (FILE* f = qilin::open_file(qilin::native_path(strf("%s/%u_%04u_%08X.pam", dir, d.swaps, n++, addr)), "wb")) {
                            std::fprintf(f, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", im.width, im.height);
                            std::fwrite(im.rgba.data(), 1, im.rgba.size(), f);
                            std::fclose(f);
                        }
                    }
        }
    }
    // FSR 3's scene: the 3D draws into the back buffer (depth tested, not
    // flat), each program's camera matrix counted (with the screen's), until
    // the first draw after them that's flat or isn't depth tested (the HUD,
    // which the game draws depth tested but flat) ends it.
    if (d.picture.fsr3 && !d.scene.ended &&
        std::find(d.frame_buffers.begin(), d.frame_buffers.end(), ld(c, dev + kDevRenderTarget)) != d.frame_buffers.end()) {
        if (!flat && !passthrough && cmd.depth_test) {
            // The camera: a program's projection rows (camera_matrix_of), or
            // the fixed-function pipeline's view and projection transforms
            // (most of this game's 3D: its c0-c3 are the object's composite).
            const float* m = nullptr;
            int at = -1;
            float view_projection[16], projection[16];
            if (tr.camera_at && *tr.camera_at >= 0) {
                at = *tr.camera_at, m = &vsu[size_t(at) * 4];
            } else if (fixed_function && !(ld(c, g_dirty_flags) & 0x80000000u)) {
                auto transform = [&](uint32_t which, uint32_t i) { return std::bit_cast<float>(ld(c, dev + kDevTransforms + 64 * which + 4 * i)); };
                for (uint32_t row = 0; row < 4; ++row)
                    for (uint32_t col = 0; col < 4; ++col) {
                        float sum = 0;
                        for (uint32_t k = 0; k < 4; ++k) sum += transform(kTsView, row * 4 + k) * transform(kTsProjection, k * 4 + col);
                        view_projection[col * 4 + row] = sum, projection[col * 4 + row] = transform(kTsProjection, row * 4 + col);
                    }
                m = view_projection;
            }
            if (m) {
                const float depth_scale = zscale > 0 ? 1.0f / zscale : 1.0f;
                uint64_t key = 0xcbf29ce484222325ull;
                auto mix = [&](const float* f, int n) {
                    for (int k = 0; k < n; ++k) key = (key ^ std::bit_cast<uint32_t>(f[k])) * 0x100000001b3ull;
                };
                mix(m, 16), mix(&vsu[58 * 4], 3), mix(&vsu[59 * 4], 3), mix(&depth_scale, 1);
                Device::Scene::Seen& seen = d.scene.cameras[key];
                if (!seen.draws++) {
                    for (int k = 0; k < 16; ++k) seen.clip[size_t(k)] = at >= 0 ? m[k] : projection[k];  // the lens
                    seen.screen = scene_motion::screen_matrix(m, &vsu[58 * 4], &vsu[59 * 4], depth_scale);
                }
                // Moved on its own: a uniform it reads differs from last
                // frame's at the same draw, other than the camera's and the screen's.
                uint64_t id = 0xcbf29ce484222325ull;
                for (const uint64_t part : {cmd.vs_key, uint64_t(cmd.primitive), uint64_t(cmd.vertex_count), uint64_t(cmd.index_count),
                                         uint64_t(uintptr_t(cmd.indices_u16)), uint64_t(cmd.arena[0]), uint64_t(cmd.textures[0])})
                    id = (id ^ part) * 0x100000001b3ull;
                id = (id ^ d.scene.occurrences[id]++) * 0x100000001b3ull;
                auto [mk, fresh] = d.scene.masks.try_emplace(cmd.vs_key);
                if (fresh) {
                    mk->second.read = gfx::vs_uniforms_read(cmd.vs_program);
                    std::array<uint64_t, 4>& cmp = mk->second.compared;
                    cmp = cmd.vs_program ? scene_motion::position_constants(*cmd.vs_program) : mk->second.read;
                    for (const int row : {at, at + 1, at + 2, at + 3, 58, 59, int(gfx::nv2a::kVsScreen), int(gfx::nv2a::kVsPixels)})
                        if (row >= 0) cmp[size_t(row) / 64] &= ~(uint64_t(1) << (row % 64));
                }
                const Device::Scene::Masks& masks = mk->second;
                // Runs of a mask's vec4s, as float offsets into the uniforms.
                auto runs = [&](const std::array<uint64_t, 4>& mask, auto&& each) {
                    for (uint32_t w = 0; w < 4; ++w)
                        for (uint64_t bits = mask[w]; bits;) {
                            const uint32_t lo = uint32_t(std::countr_zero(bits)), n = uint32_t(std::countr_one(bits >> lo));
                            bits = lo + n >= 64 ? 0 : bits & ~((uint64_t(1) << (lo + n)) - 1);
                            const size_t from = (size_t(w) * 64 + lo) * 4, to = std::min(vsu.size(), from + size_t(n) * 4);
                            if (from < to && !each(from, to)) return;
                        }
                };
                Device::Scene::Object& o = d.scene.objects[id];
                if (o.swap != d.swaps) {
                    if (o.swap + 1 == d.swaps) std::swap(o.now, o.before);
                    else o.before.clear();
                    // Only what the program reads (the renderer looks at no more).
                    o.now.resize(vsu.size());
                    runs(masks.read, [&](size_t from, size_t to) {
                        std::memcpy(&o.now[from], &vsu[from], (to - from) * sizeof(float));
                        return true;
                    });
                    o.swap = d.swaps;
                    // By runs of the vec4s compared, the bytes first (most are
                    // the same), then each float's change against its size
                    // (rows the game builds again each frame differ in the last bits).
                    bool moved = false;
                    if (o.before.size() == vsu.size())
                        runs(masks.compared, [&](size_t from, size_t to) {
                            if (std::memcmp(&o.before[from], &vsu[from], (to - from) * sizeof(float)) == 0) return true;
                            for (size_t k = from; k < to; ++k) {
                                const float was = o.before[k], is = vsu[k], change = std::fabs(was - is);
                                if (change > 1e-5f && change > 1e-5f * std::max(std::fabs(was), std::fabs(is))) return !(moved = true);
                            }
                            return true;
                        });
                    if (moved) cmd.vs_uniforms_before = o.before.data(), ++d.scene.moved;
                }
            }
            d.scene.width = float(target_w), d.scene.height = float(target_h);
            d.scene.drawn = true;
        } else if (d.scene.drawn && (flat || !cmd.depth_test)) {
            end_fsr3_scene(d);
        }
    }
    d.renderer->draw(cmd);
    if (cmd.write_mask && !d.targets.empty()) {
        const uint32_t surface = ld(c, dev + kDevRenderTarget);
        if (auto target = d.targets.find(ld(c, surface + 4)); target != d.targets.end()) target->second.guest_current = false;
    }
    t_spare_vertices = std::move(v);
    t_spare_sequence = std::move(seq);
}

std::vector<uint32_t> identity_sequence(uint32_t n) {
    std::vector<uint32_t> s = take_sequence(n);
    for (uint32_t i = 0; i < n; ++i) s[i] = i;
    return s;
}

// VOID D3DDevice_DrawVertices(D3DPRIMITIVETYPE, UINT StartVertex, UINT VertexCount)
void draw_vertices(rt::Context& c) {
    const char* fn = "D3DDevice_DrawVertices";
    Device& d = device(fn);
    const uint32_t primitive = arg(c, 0), start = arg(c, 1), count = arg(c, 2);
    consume_dirty_state(c, 0);
    // (The sequence only for the primitives convert_primitive makes lists of.)
    const bool as_they_are = primitive == 1 || primitive == 2 || primitive == 4 || primitive == 5 || primitive == 6;
    issue_draw(c, d, fn, primitive, vertex_arrays(c, fn, 0, start, count), identity_sequence(as_they_are ? 0 : count), false);
    ret(c, c.eax, 12);
}

// VOID D3DDevice_DrawVerticesUP(D3DPRIMITIVETYPE, UINT VertexCount,
//     CONST void* pVertexStreamZeroData, UINT VertexStreamZeroStride): vertices
// from the caller's memory, which the original (0x1727B0) copies into the
// push buffer as inline vertices, each attribute from its slot's offset in
// the caller's vertex (the stream isn't read). Its state flush (0x179BC0)
// is the ordinary one (dirty flags left & 0xC0000070), then the inline
// layout: 0x20 off, 0x10 and 0x40 on, so the next ordinary draw sends the
// stream layout and base vertex again. The device's own copy of that layout
// (+0xBB8 on) only serves the original's copying, which this replaces.
void draw_vertices_up(rt::Context& c) {
    const char* fn = "D3DDevice_DrawVerticesUP";
    Device& d = device(fn);
    const uint32_t primitive = arg(c, 0), count = arg(c, 1), data = arg(c, 2), stride = arg(c, 3);
    uint32_t dirty = ld(c, g_dirty_flags);
    if (dirty & 0x3FFFFF8Fu) dirty &= 0xC0000070u;
    if (dirty & 0x20u) dirty = (dirty & ~0x20u) | 0x50u;
    st(c, g_dirty_flags, dirty);
    Vertices v = take_vertices();  // (the spare's buffers: no allocation per draw)
    v.count = count;
    const auto sl = slots(c, fn);
    for (uint32_t n = 0; n < 16; ++n) {
        if (!sl[n].bytes) continue;
        v.mask |= 1u << n;
        if (!count) {
            v.attr[n].clear();
            continue;
        }
        // Checked whole, then read in place (as vertex_arrays): byte by byte
        // through the guest's loads, a menu's or a sprite's vertices cost a
        // call a byte; and a stride or count that ran past 4 GB wrapped round
        // to the bottom of memory.
        const uint32_t at = data + sl[n].offset;
        const uint64_t span = uint64_t(stride) * (count - 1) + sl[n].bytes;
        if (uint64_t(at) + span > 0x100000000ull) unmodelled(fn, strf("vertex attribute %u runs past 4 GB", n));
        rt::check(mem(c), at, span, 0);
        v.attr[n].resize(size_t(count) * 4);
        convert_attribute_run(mem(c).base + at, stride, count, sl[n].format, v.attr[n].data());
    }
    issue_draw(c, d, fn, primitive, std::move(v), identity_sequence(count), false);
    const uint32_t flags = ld(c, g_device_storage + 8);
    st(c, g_device_storage + 8, flags & ~0x1800u);
    if (flags & 0x1000u) unmodelled(fn, "the device's flag 0x1000 (a kick-off the original makes after the draw)");
    ret(c, c.eax, 16);
}

// The lowest and highest of n 16-bit indices (unaligned) into lo and hi,
// eight at a time where the host has vectors (the compiler left the plain
// loop scalar: a fiftieth of GBTGhoulies' runtime's time).
void index_bounds(const uint8_t* src, uint32_t n, uint32_t& lo, uint32_t& hi) {
    uint32_t k = 0;
#if defined(QILIN_MMX_SSE2)
    if (n >= 8) {
        // Unsigned through signed: the top bit flipped.
        const __m128i flip = _mm_set1_epi16(INT16_MIN);
        __m128i vlo = _mm_set1_epi16(0x7FFF), vhi = _mm_set1_epi16(INT16_MIN);
        for (; k + 8 <= n; k += 8) {
            const __m128i x = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 2 * size_t(k))), flip);
            vlo = _mm_min_epi16(vlo, x), vhi = _mm_max_epi16(vhi, x);
        }
        alignas(16) uint16_t l[8], h[8];
        _mm_store_si128(reinterpret_cast<__m128i*>(l), _mm_xor_si128(vlo, flip));
        _mm_store_si128(reinterpret_cast<__m128i*>(h), _mm_xor_si128(vhi, flip));
        for (int i = 0; i < 8; ++i) lo = std::min<uint32_t>(lo, l[i]), hi = std::max<uint32_t>(hi, h[i]);
    }
#elif defined(QILIN_MMX_NEON)
    if (n >= 8) {
        uint16x8_t vlo = vdupq_n_u16(0xFFFF), vhi = vdupq_n_u16(0);
        for (; k + 8 <= n; k += 8) {
            uint16_t w[8];
            std::memcpy(w, src + 2 * size_t(k), 16);
            const uint16x8_t x = vld1q_u16(w);
            vlo = vminq_u16(vlo, x), vhi = vmaxq_u16(vhi, x);
        }
        lo = std::min<uint32_t>(lo, vminvq_u16(vlo)), hi = std::max<uint32_t>(hi, vmaxvq_u16(vhi));
    }
#endif
    for (; k < n; ++k) {
        uint16_t i;
        std::memcpy(&i, src + 2 * size_t(k), 2);
        lo = std::min<uint32_t>(lo, i), hi = std::max<uint32_t>(hi, i);
    }
}

// VOID D3DDevice_DrawIndexedVertices(D3DPRIMITIVETYPE, UINT VertexCount, CONST WORD* pIndexData):
// relative to the base vertex index SetIndices left at +0x1C.
void draw_indexed_vertices(rt::Context& c) {
    const char* fn = "D3DDevice_DrawIndexedVertices";
    Device& d = device(fn);
    const uint32_t primitive = arg(c, 0), count = arg(c, 1), index_data = arg(c, 2);
    const uint32_t base = ld(c, g_device_storage + 0x1C);
    consume_dirty_state(c, base);
    rt::check(mem(c), index_data, uint64_t(count) * 2, 0);
    const uint8_t* src = mem(c).base + index_data;
    uint32_t lo = 0xFFFF, hi = 0;
    index_bounds(src, count, lo, hi);
    if (!count) lo = hi = 0;
    // The vertices from the lowest index on. Points, lines, line strips,
    // triangle lists and strips take the game's indices as they are, the
    // lowest taken off by the draw's base vertex (half the bytes into the
    // renderer's ring, and no pass over them here); the rest are made lists
    // (convert_primitive) from the indices less the lowest.
    const bool as_they_are = primitive == 1 || primitive == 2 || primitive == 4 || primitive == 5 || primitive == 6;
    std::vector<uint32_t> indices = take_sequence(as_they_are ? 0 : count);
    if (!as_they_are) {
        for (uint32_t k = 0; k < count; ++k) {
            uint16_t i;
            std::memcpy(&i, src + 2 * size_t(k), 2);
            indices[k] = uint32_t(i) - lo;
        }
    }
    RawIndices raw;
    if (as_they_are && count) raw = {src, count, -int32_t(lo)};
    issue_draw(c, d, fn, primitive, vertex_arrays(c, fn, base, lo, count ? hi - lo + 1 : 0), std::move(indices), true, raw);
    ret(c, c.eax, 12);
}

// ------------------------------------------------- the game's push-buffer writes
// D3DDevice_BeginPush(Count) returns room for Count dwords of raw NV2A
// methods, which the game fills and hands back with EndPush(pPush). The
// original first writes the dirty state out (0x179A20); here the renderer
// reads D3D's state when it draws. EndPush decodes what the game wrote:
// only the methods the game uses (SET_BEGIN_END, INLINE_ARRAY); anything
// else stops the run.
constexpr uint32_t kNv097SetBeginEnd = 0x17FC, kNv097InlineArray = 0x1818;
void begin_push(rt::Context& c) {
    Device& d = device("D3DDevice_BeginPush_4");
    const uint32_t count = arg(c, 0);
    if (d.push_begun) unmodelled("D3DDevice_BeginPush_4", "a BeginPush inside another");
    if (count > 0x40000) unmodelled("D3DDevice_BeginPush_4", strf("%u dwords", count));
    if (count + 1 > d.push_dwords) {
        d.push_dwords = std::max<uint32_t>(0x4000, (count + 1 + 0xFFF) & ~0xFFFu);
        d.push = contiguous(4 * d.push_dwords, 0, kPhysicalLimit - 1, 0x1000, 4);
        if (!d.push) rt::trap(0, "D3D: out of guest memory for the push buffer");
    }
    d.push_begun = count + 1;
    consume_dirty_state(c, 0);  // the original's BeginPush flushes the state (0x179A20 with base 0)
    ret(c, d.push, 4);
}

void decode_push(rt::Context& c, Device& d, uint32_t from, uint32_t to) {
    const char* fn = "D3DDevice_EndPush";
    uint32_t open = 0;  // the primitive between SET_BEGIN_END's
    thread_local std::vector<uint32_t> inline_data;  // kept from push to push: no allocation each time
    inline_data.clear();
    for (uint32_t at = from; at < to;) {
        const uint32_t header = ld(c, at);
        at += 4;
        if (header & 0xA0000003u) unmodelled(fn, strf("push-buffer jump or call %08X at %08X", header, at - 4));
        const uint32_t method = header & 0x1FFCu, count = (header >> 18) & 0x7FFu, subchannel = (header >> 13) & 7u;
        const bool same_method = header & 0x40000000u;
        if (subchannel) unmodelled(fn, strf("subchannel %u (method %04X)", subchannel, method));
        if (at + 4 * count > to) unmodelled(fn, strf("method %04X runs past the end", method));
        if (method == kNv097SetBeginEnd && count == 1) {
            const uint32_t primitive = ld(c, at);
            if (primitive) {
                if (open) unmodelled(fn, "SET_BEGIN_END inside another");
                open = primitive;
                inline_data.clear();
            } else {
                if (!open) unmodelled(fn, "SET_BEGIN_END(END) without a begin");
                Vertices v = inline_vertices(c, fn, inline_data);
                const uint32_t n = v.count;
                issue_draw(c, d, fn, open, std::move(v), identity_sequence(n), false);
                open = 0;
            }
        } else if (method == kNv097InlineArray && (same_method || count == 1)) {
            if (!open) unmodelled(fn, "INLINE_ARRAY outside SET_BEGIN_END");
            for (uint32_t k = 0; k < count; ++k) inline_data.push_back(ld(c, at + 4 * k));
        } else {
            unmodelled(fn, strf("NV2A method %04X x%u%s", method, count, same_method ? " (non-incrementing)" : ""));
        }
        at += 4 * count;
    }
    if (open) unmodelled(fn, "a push that leaves SET_BEGIN_END open");
}

void end_push(rt::Context& c) {
    Device& d = device("D3DDevice_EndPush");
    const uint32_t end = arg(c, 0);
    if (!d.push_begun) unmodelled("D3DDevice_EndPush", "an EndPush without BeginPush");
    if (end < d.push || end > d.push + 4 * d.push_begun || (end & 3))
        unmodelled("D3DDevice_EndPush", strf("end %08X outside the %u dwords at %08X", end, d.push_begun, d.push));
    d.push_begun = 0;
    decode_push(c, d, d.push, end);
    ret(c, c.eax, 4);
}

// ---------------------------------------------------------------- immediate mode
// D3DDevice_Begin, SetVertexData2f/4f/Color and End write NV2A methods
// themselves in the original: SET_BEGIN_END, then the GPU's attribute
// registers (VERTEX_DATA2F_M, 4F_M, 4UB, and SET_VERTEX4F for
// D3DVSDE_VERTEX). Writing attribute 0 emits a vertex with every
// register's current value. Here the registers are the device's, and End
// draws the vertices collected, with every attribute ever written.
constexpr uint32_t kDevStateFlags = 8;  // the device's flags word: 0x800 between Begin and End

void immediate_attribute(const char* fn, uint32_t reg, const float v[4]) {
    Device& d = device(fn);
    const bool provoke = reg == 0xFFFFFFFFu || reg == 0;  // D3DVSDE_VERTEX, or the position register
    // Outside Begin/End a register is a constant: draws whose vertices lack
    // that attribute read it (issue_draw).
    if (reg == 0xFFFFFFFFu) reg = 0;
    if (reg >= 16) unmodelled(fn, strf("attribute register %u", reg));
    if (provoke && !d.immediate) unmodelled(fn, "a vertex outside Begin/End");
    std::copy(v, v + 4, d.attribute_values[reg]);
    d.attributes_written |= 1u << reg;
    if (provoke)
        for (const auto& a : d.attribute_values) d.immediate_vertices.insert(d.immediate_vertices.end(), a, a + 4);
}

float arg_float(const rt::Context& c, int i) { return std::bit_cast<float>(arg(c, i)); }

// VOID D3DDevice_SetVertexData2f(INT Register, FLOAT a, FLOAT b): (a, b, 0, 1).
void set_vertex_data_2f(rt::Context& c) {
    const float v[4] = {arg_float(c, 1), arg_float(c, 2), 0.0f, 1.0f};
    immediate_attribute("D3DDevice_SetVertexData2f", arg(c, 0), v);
    ret(c, c.eax, 12);
}

// VOID D3DDevice_SetVertexData4f(INT Register, FLOAT a, FLOAT b, FLOAT c, FLOAT d).
void set_vertex_data_4f(rt::Context& c) {
    const float v[4] = {arg_float(c, 1), arg_float(c, 2), arg_float(c, 3), arg_float(c, 4)};
    immediate_attribute("D3DDevice_SetVertexData4f", arg(c, 0), v);
    ret(c, c.eax, 20);
}

// VOID D3DDevice_SetVertexDataColor(INT Register, D3DCOLOR Color): the
// original swaps red and blue into the 4UB method's byte order, so the
// register reads (R, G, B, A), as a D3DCOLOR vertex attribute does.
void set_vertex_data_color(rt::Context& c) {
    const uint32_t argb = arg(c, 1);
    const float v[4] = {float((argb >> 16) & 0xFF) / 255.0f, float((argb >> 8) & 0xFF) / 255.0f, float(argb & 0xFF) / 255.0f,
                        float(argb >> 24) / 255.0f};
    immediate_attribute("D3DDevice_SetVertexDataColor", arg(c, 0), v);
    ret(c, c.eax, 8);
}

// VOID D3DDevice_Begin(D3DPRIMITIVETYPE PrimitiveType): flushes the dirty
// state as the original's 0x1799A0 does (keeping 0xC0000070) and sets the
// device's flag 0x800, as the original (draws set it too; End clears it).
void begin(rt::Context& c) {
    static constexpr const char* fn = "D3DDevice_Begin";
    Device& d = device(fn);
    const uint32_t prim = arg(c, 0);
    if (d.immediate) unmodelled(fn, "a Begin inside another");
    if (prim < 1 || prim > 10) unmodelled(fn, strf("primitive type %u", prim));
    st(c, g_dirty_flags, ld(c, g_dirty_flags) & 0xC0000070u);
    st(c, g_device_storage + kDevStateFlags, ld(c, g_device_storage + kDevStateFlags) | 0x800u);
    d.immediate = prim;
    d.immediate_vertices.clear();
    ret(c, c.eax, 4);
}

// VOID D3DDevice_End(): draws what was given since Begin.
void end(rt::Context& c) {
    static constexpr const char* fn = "D3DDevice_End";
    Device& d = device(fn);
    if (!d.immediate) unmodelled(fn, "an End without Begin");
    const uint32_t prim = d.immediate;
    d.immediate = 0;
    Vertices v = take_vertices();
    v.count = uint32_t(d.immediate_vertices.size() / 64);
    v.mask = d.attributes_written;
    for (uint32_t n = 0; n < 16; ++n) {
        if (!(v.mask & (1u << n))) continue;
        v.attr[n].resize(size_t(v.count) * 4);
        for (uint32_t i = 0; i < v.count; ++i)
            std::copy_n(&d.immediate_vertices[size_t(i) * 64 + n * 4], 4, &v.attr[n][size_t(i) * 4]);
    }
    if (v.count) {
        const uint32_t n = v.count;
        issue_draw(c, d, fn, prim, std::move(v), identity_sequence(n), false);
    }
    const uint32_t flags = ld(c, g_device_storage + kDevStateFlags);
    st(c, g_device_storage + kDevStateFlags, flags & ~0x1800u);
    if (flags & 0x1000u) unmodelled(fn, "the device's flag 0x1000 (a kick-off the original makes after End)");
    ret(c, c.eax, 0);
}

// ---------------------------------------------------------------- vertex shaders
struct VertexShader {
    std::vector<uint32_t> declaration;          // D3DVSD tokens, up to D3DVSD_END
    std::optional<gfx::vsh::Program> program;   // none: a declaration for the fixed-function pipeline
};
std::map<uint32_t, VertexShader>& vertex_shaders() {  // by handle
    static std::map<uint32_t, VertexShader> v;
    return v;
}

// HRESULT D3DDevice_CreateVertexShader(CONST DWORD* pDeclaration, CONST DWORD* pFunction,
//     DWORD* pHandle, DWORD Usage): the handle is the shader object's address
// with bit 0 set, as the original's (SetVertexShader tells programmable
// shaders from FVF codes by that bit). QILIN_DUMP_VSH=1 prints each one's
// declaration and disassembly, =2 its raw words too.
void create_vertex_shader(rt::Context& c) {
    device("D3DDevice_CreateVertexShader");
    const uint32_t decl = arg(c, 0), fn = arg(c, 1), out = arg(c, 2);
    VertexShader vs;
    for (uint32_t k = 0; decl && k < 256; ++k) {
        const uint32_t t = ld(c, decl + 4 * k);
        if (t == 0xFFFFFFFFu) break;  // D3DVSD_END
        vs.declaration.push_back(t);
    }
    if (fn) {
        const uint32_t n = std::min<uint32_t>(ld(c, fn) >> 16, 136);
        std::vector<uint32_t> words(1 + 4 * size_t(n));
        for (size_t k = 0; k < words.size(); ++k) words[k] = ld(c, fn + 4 * uint32_t(k));
        std::string error;
        vs.program = gfx::vsh::decode(words.data(), words.size(), &error);
        if (const char* v = std::getenv("QILIN_DUMP_VSH"); v && *v == '2') {
            std::fprintf(stderr, "vertex shader words:");
            for (uint32_t w : words) std::fprintf(stderr, " %08X", w);
            std::fprintf(stderr, "\n");
        }
        if (!vs.program) unmodelled("D3DDevice_CreateVertexShader", "a function that isn't a vertex program (" + error + ")");
    }
    // The shader object, as the original builds it (0x1732A0) with D3D's
    // own helpers: {refs 1, flags (Usage; 0x10 a program, 1 unless a plain
    // vertex program, 8 read/write), instructions, size in dwords, 16
    // attribute slots {stream, offset, format; 2 disabled} from the
    // declaration, then the program and the declaration's constant loads
    // in push-buffer form at +0x114}, from XAPI's allocator (XMemAlloc, 0xEAF48 here).
    const uint32_t usage = arg(c, 3);
    const uint32_t header = fn ? rt::ld16(mem(c), fn, 0) : 0, count = fn ? rt::ld16(mem(c), fn + 2, 0) : 0;
    const uint32_t program_bytes = fn ? count * 16 + 4 * ((count * 16 + 0x7F) >> 7) : 0;
    uint32_t decl_bytes = 0;
    if (decl) {
        host::call_guest(c, 0x16A860, {decl, 0});
        decl_bytes = 4 * c.eax;
    }
    const uint32_t bytes = decl_bytes + program_bytes;
    host::call_guest(c, 0x0EAF48, {bytes + 0x118, 0x24800000});
    const uint32_t obj = c.eax;
    if (!obj) {
        ret(c, 0x8007000Eu, 16);  // E_OUTOFMEMORY
        return;
    }
    for (uint32_t k = 0; k < 0x46; ++k) st(c, obj + 4 * k, 0);
    st(c, obj + 4, usage);
    st(c, obj, 1);
    for (uint32_t k = 0; k < 16; ++k) st(c, obj + 0x1C + 16 * k, 2);
    if (decl) host::call_guest(c, 0x16A6C0, {obj, decl, fn ? 0u : 1u});
    uint32_t program_dwords = 0;
    if (fn) {
        uint32_t flags = ld(c, obj + 4) | 0x10u;
        if (header != 0x2078) flags |= 1u;
        if (header == 0x7378) flags |= 8u;
        st(c, obj + 4, flags);
        st(c, obj + 8, count);
        host::call_guest(c, 0x16A650, {obj + 0x114, fn + 4, count * 4});
        program_dwords = (c.eax - (obj + 0x114)) >> 2;
    }
    if (decl) host::call_guest(c, 0x16A860, {decl, obj + 0x114 + 4 * program_dwords});
    st(c, obj + 0xC, bytes >> 2);
    st(c, obj + 0x114 + 4 * (bytes >> 2), 0);
    const uint32_t handle = obj | 1u;
    if (const char* v = std::getenv("QILIN_DUMP_VSH"); v && *v && *v != '0') {
        std::fprintf(stderr, "vertex shader %08X: %zu declaration tokens", handle, vs.declaration.size());
        for (uint32_t t : vs.declaration) std::fprintf(stderr, " %08X", t);
        std::fprintf(stderr, "\n%s", vs.program ? gfx::vsh::disassemble(*vs.program).c_str() : "(no function)\n");
    }
    vertex_shaders()[handle] = std::move(vs);
    if (out) st(c, out, handle);
    ret(c, 0, 16);
}

// ---------------------------------------------------------------- state
// Setters store state where the original keeps it when the game (or
// lifted D3D code) reads it back; state only the GPU saw goes to the
// renderer's own copy (gfx state, filled in with drawing). None of them
// writes GPU commands: the draw calls turn the state into Vulkan.
// (0x175954: the dirty bits each transform sets, a table in D3D's data: the sister build's 0x17FD90.)

// VOID D3DDevice_SetTransform(D3DTRANSFORMSTATETYPE, CONST D3DMATRIX*): as the
// original, the matrix into the device (GetTransform, lifted, reads it
// there) and the transform's dirty bits. The values the original derives
// from the projection for fog and depth are the renderer's to compute.
void set_transform(rt::Context& c) {
    const uint32_t state = arg(c, 0), m = arg(c, 1);
    if (state > 21) unmodelled("D3DDevice_SetTransform", strf("transform state %u", state));
    for (uint32_t k = 0; k < 16; ++k) st(c, g_device_storage + kDevTransforms + 64 * state + 4 * k, ld(c, m + 4 * k));
    st(c, g_dirty_flags, ld(c, g_dirty_flags) | ld(c, 0x175954 + 4 * state));
    ret(c, c.eax, 8);
}

// VOID D3DDevice_SetViewport(CONST D3DVIEWPORT8*): X, Y, Width, Height,
// MinZ, MaxZ. As the original: the right and bottom edges are clipped to the
// render target, the result stored in the device (+0xED0 …) and the
// viewport's dirty bit set, the origin clamped into the target too (an X
// past its right edge no longer wraps the width round; GBTGhoulies'). The
// fog, depth and projection values the original then derives are the
// renderer's to compute, and GetProjectionViewportMatrix's.
// A surface's width and height: from Size for linear surfaces, else from
// the log2 sizes in Format (swizzled), as D3D reads them.
std::pair<uint32_t, uint32_t> surface_size(const rt::Context& c, uint32_t surf) {
    const uint32_t size = ld(c, surf + 16), format = ld(c, surf + 12);
    if (size) return {(size & 0xFFF) + 1, ((size >> 12) & 0xFFF) + 1};
    return {1u << ((format >> 20) & 0xF), 1u << ((format >> 24) & 0xF)};
}
void set_viewport(rt::Context& c) {
    Device& d = device("D3DDevice_SetViewport");
    const uint32_t vp = arg(c, 0);
    if (!vp) unmodelled("D3DDevice_SetViewport", "a null viewport");
    // The original measures the front buffer when the target is the back buffer (they're the same size).
    uint32_t target = ld(c, g_device_storage + kDevRenderTarget);
    if (target == ld(c, g_device_storage + kDevFrameBuffers)) target = ld(c, g_device_storage + kDevFrameBuffers + 4);
    const auto [tw, th] = surface_size(c, target);
    const uint32_t x = std::min(ld(c, vp), tw), y = std::min(ld(c, vp + 4), th);
    const uint32_t width = std::min(ld(c, vp + 8), tw - x), height = std::min(ld(c, vp + 12), th - y);
    st(c, g_device_storage + kDevViewport, x);
    st(c, g_device_storage + kDevViewport + 4, y);
    st(c, g_device_storage + kDevViewport + 8, width);
    st(c, g_device_storage + kDevViewport + 12, height);
    st(c, g_device_storage + kDevViewport + 16, ld(c, vp + 16));  // MinZ
    st(c, g_device_storage + kDevViewport + 20, ld(c, vp + 20));  // MaxZ
    st(c, g_dirty_flags, ld(c, g_dirty_flags) | 0x100u);
    (void)d;
    ret(c, c.eax, 4);
}

// VOID D3DDevice_GetProjectionViewportMatrix(D3DMATRIX*): the device's
// derived matrix (+0x970, as GBTGhoulies' build derives it at 0x171210):
// Projection × Viewport for row vectors. Its translation uses the
// scaled half extents. The viewport origin and screen-space offsets are
// applied separately when drawing.
void get_projection_viewport_matrix(rt::Context& c) {
    const uint32_t dev = g_device_storage;
    const uint32_t out = arg(c, 0);
    auto f = [&](uint32_t offset) { return std::bit_cast<float>(ld(c, dev + offset)); };
    std::array<float, 16> projection;
    for (uint32_t i = 0; i < projection.size(); ++i)
        projection[i] = f(kDevTransforms + 64 * kTsProjection + 4 * i);

    const float half_width = float(double(ld(c, dev + kDevViewport + 8)) * f(0x958) * 0.5);
    const float half_height = float(double(ld(c, dev + kDevViewport + 12)) * f(0x95C) * 0.5);
    const float depth_max = f(0x944);
    const float min_z = f(kDevViewport + 16);
    const float max_z = f(kDevViewport + 20);
    const float depth_scale = float((double(max_z) - min_z) * depth_max);
    const float depth_offset = float(double(min_z) * depth_max);

    float w_scale = 1.0f;
    if (ld(c, g_render_state + 4 * kRsZEnable) == 2) {
        const double z = projection[10], w = projection[11];
        const float far_w = z != 0.0 && z != w
            ? float(projection[15] + (double(projection[15]) - projection[14]) / (z - w) * w)
            : 1.0f;
        w_scale = float(double(depth_max) / far_w);
    }
    const float sx = half_width * w_scale;
    const float sy = -half_height * w_scale;
    const float sz = depth_scale * w_scale;
    const float tz = depth_offset * w_scale;
    for (uint32_t i = 0; i < projection.size(); i += 4) {
        const float w = projection[i + 3];
        const float row[] = {
            projection[i] * sx + w * sx,
            projection[i + 1] * sy - w * sy,
            projection[i + 2] * sz + w * tz,
            w * w_scale
        };
        for (uint32_t col = 0; col < 4; ++col)
            st(c, out + 4 * (i + col), std::bit_cast<uint32_t>(row[col]));
    }
    ret(c, c.eax, 4);
}

// VOID FASTCALL D3DDevice_SetRenderState_Simple(DWORD Method, DWORD Value):
// the GPU method and value for a render state that maps straight onto one.
// The game's inline SetRenderState has already stored the D3D value in
// D3D__RenderState, which the renderer reads: nothing is left to do. (A map
// of the methods was kept here that nothing read, a tree insert for each of
// the hundreds of render states a frame sets.)
void set_render_state_simple(rt::Context& c) {
    ret(c, c.eax, 0);
}

// Drops the device's internal reference on a resource, as the original:
// Lock takes the current fence, and one with no references left is
// destroyed (D3D_DestroyResource, lifted).
void drop_internal_ref(rt::Context& c, uint32_t r, const char*) {
    st(c, r + 8, ld(c, g_device_storage + kDevFence));
    const uint32_t common = ld(c, r) - kIntRef1;
    st(c, r, common);
    if ((common & (kIntRefMask | kRefMask)) == 0) host::call_guest(c, 0x16D440, {r});  // D3D_DestroyResource, lifted
}

// VOID D3DDevice_SetTexture(DWORD Stage, D3DBaseTexture*): as the original.
// The device holds the stage's texture (+0xF78) with an internal reference
// (Common + 0x80000), dropped from the one it replaces; the stage's format
// key (+0x0C: the format's swizzle/cube/linear bits, with bit 30 for the
// compressed and YUV formats 0x2A-0x31, or 0x80000000 for no texture)
// changes only when the format kind does, setting dirty bit 0x4000; the
// first texture on a stage also sets 0x800, no texture 0x4800.
constexpr uint32_t kDevTextures = 0xF78, kDevTextureKeys = 0x0C;
void set_texture(rt::Context& c) {
    const uint32_t stage = arg(c, 0), tex = arg(c, 1);
    if (stage > 3) unmodelled("D3DDevice_SetTexture", strf("texture stage %u", stage));
    const uint32_t slot = g_device_storage + kDevTextures + 4 * stage, key_slot = g_device_storage + kDevTextureKeys + 4 * stage;
    const uint32_t old = ld(c, slot);
    if (old) drop_internal_ref(c, old, "D3DDevice_SetTexture");
    st(c, slot, tex);
    if (!tex) {
        st(c, key_slot, 0x80000000u);
        st(c, g_dirty_flags, ld(c, g_dirty_flags) | 0x4800u);
        ret(c, c.eax, 8);
        return;
    }
    st(c, tex, ld(c, tex) + kIntRef1);
    const uint32_t format = ld(c, tex + 12);
    uint32_t key = format & 0x20F4u;
    if (ld(c, key_slot) != key) {
        if (key & 0x2000u) {
            const uint32_t code = format & 0xFF00u;
            key &= ~0x2000u;
            if (code >= 0x2A00u && code <= 0x3100u) key |= 0x40000000u;
        }
        st(c, key_slot, key);
        uint32_t dirty = ld(c, g_dirty_flags) | 0x4000u;
        if (!old) dirty |= 0x800u;
        st(c, g_dirty_flags, dirty);
    }
    ret(c, c.eax, 8);
}

// ------------------------------------------------- texture-stage state
// D3D__TextureState (0x181970): 32 dwords per stage. As the original, each
// setter stores the value there and marks the dirty bits the original does;
// the GPU methods it would push are left to the renderer.
uint32_t texture_state_slot(uint32_t stage, uint32_t state) { return g_texture_state + 4 * (32 * stage + state); }

void texture_stage_check(const char* fn, uint32_t stage) {
    if (stage > 3) unmodelled(fn, strf("texture stage %u", stage));
}

// VOID D3DDevice_SetTextureState_TexCoordIndex(DWORD Stage, DWORD Value):
// also, as the original, the texgen byte of the stage's push-buffer
// template (0x32CF41 + stage) and the device's mask of stages that generate
// normals or reflection vectors (+0x94C), dirty bit 0x200 when the first one
// appears, and 0x47F.
void tex_coord_index_impl(rt::Context& c, uint32_t stage, uint32_t value) {
    texture_stage_check("D3DDevice_SetTextureState_TexCoordIndex", stage);
    st(c, texture_state_slot(stage, 0x1C), value);
    const uint32_t mode = value & 0xFFFF0000u;
    const uint32_t needs_normals = mode == 0x10000u || mode == 0x30000u ? 1 : 0;  // CAMERASPACENORMAL, CAMERASPACEREFLECTIONVECTOR
    rt::st8(mem(c), 0x24D0BD + stage, uint8_t((mode ? stage : value) + 9), 0);
    const uint32_t mask = ld(c, g_device_storage + 0x94C);
    uint32_t dirty = ld(c, g_dirty_flags);
    if (!mask && needs_normals) dirty |= 0x200u;
    st(c, g_device_storage + 0x94C, (mask & ~(1u << stage)) | (needs_normals << stage));
    st(c, g_dirty_flags, dirty | 0x47Fu);
}
void set_tex_coord_index(rt::Context& c) {
    tex_coord_index_impl(c, arg(c, 0), arg(c, 1));
    ret(c, c.eax, 8);
}

// The bump-environment states (0x16-0x1B) and the border and colour-key
// colours only reach the GPU besides their table entries.
void set_bump_env(rt::Context& c) {
    const uint32_t stage = arg(c, 0), state = arg(c, 1);
    texture_stage_check("D3DDevice_SetTextureState_BumpEnv", stage);
    st(c, texture_state_slot(stage, state), arg(c, 2));
    ret(c, c.eax, 12);
}
void set_border_color(rt::Context& c) {
    texture_stage_check("D3DDevice_SetTextureState_BorderColor", arg(c, 0));
    st(c, texture_state_slot(arg(c, 0), 0x1D), arg(c, 1));
    ret(c, c.eax, 8);
}
void set_color_key_color(rt::Context& c) {
    texture_stage_check("D3DDevice_SetTextureState_ColorKeyColor", arg(c, 0));
    st(c, texture_state_slot(arg(c, 0), 0x1E), arg(c, 1));
    ret(c, c.eax, 8);
}

// VOID D3DDevice_SetTextureStageStateNotInline(DWORD Stage, D3DTEXTURESTAGESTATETYPE, DWORD):
// as the original, by state (the Xbox numbering): the sampler states
// (ADDRESSU to ALPHAKILL, 0-0xB) mark the stage's own dirty bit; COLOROP
// (0xC) marks 0x800, or 0x480F for the ops from 0x19 up (the bump-map ones,
// which change the texture modes); 0xD-0x15 mark their table entry's bits
// (0x20A260); BUMPENV*, TEXCOORDINDEX, BORDERCOLOR and COLORKEYCOLOR go to
// their own setters. Unknown states do nothing.
void set_texture_stage_state_not_inline(rt::Context& c) {
    const uint32_t stage = arg(c, 0), state = arg(c, 1), value = arg(c, 2);
    texture_stage_check("D3DDevice_SetTextureStageStateNotInline", stage);
    if (state == 0x1C) tex_coord_index_impl(c, stage, value);
    else if (state == 0x1D || state == 0x1E || (state >= 0x16 && state <= 0x1B)) st(c, texture_state_slot(stage, state), value);
    else if (state < 0x16) {
        uint32_t bits = 0;
        if (state < 0xC) bits = 1u << stage;
        else if (state == 0xC) bits = value < 0x19 ? 0x800u : 0x480Fu;
        else bits = ld(c, 0x20B528 + 4 * state);
        st(c, g_dirty_flags, ld(c, g_dirty_flags) | bits);
        st(c, texture_state_slot(stage, state), value);
    }
    ret(c, c.eax, 12);
}

// VOID D3DDevice_SetScreenSpaceOffset(FLOAT x, FLOAT y): as the original,
// the device keeps each plus D3D's pixel-centre bias (the float at 0x17FD10)
// at +0xEE8/+0xEEC; the viewport constants derived from them are the
// renderer's. (Single precision, as the x87 stores them: a float sum taken in
// double and rounded once is the correctly rounded float sum.)
void set_screen_space_offset(rt::Context& c) {
    const float bias = std::bit_cast<float>(ld(c, 0x175890));
    for (uint32_t k = 0; k < 2; ++k) {
        const float v = std::bit_cast<float>(arg(c, k));
        st(c, g_device_storage + 0xEE8 + 4 * k, std::bit_cast<uint32_t>(float(double(v) + double(bias))));
    }
    ret(c, c.eax, 8);
}

// ------------------------------------------------- vertex shader constants
// D3D's register numbers arrive biased by 96 (0-191). Every setter loads
// the GPU's constants (the renderer's copy here); all but the Fast one also
// update D3D's shadow (0x180D50, 16 bytes a register) as the original does,
// NotInline only when the device isn't recording (flag 0x10).
constexpr uint32_t kVsConstantShadow = 0x176C90;
void load_vs_constants(rt::Context& c, const char* fn, uint32_t reg, uint32_t data, uint32_t dwords, bool shadow) {
    Device& d = device(fn);
    if (reg >= 192 || dwords > 4 * (192 - reg)) unmodelled(fn, strf("%u dwords at constant register %u", dwords, reg));
    // (One run of words each side: copied whole.)
    const uint64_t bytes = uint64_t(dwords) * 4;
    rt::check(mem(c), data, bytes, 0);
    std::memcpy(&d.vs_constants[reg][0], mem(c).base + data, size_t(bytes));
    if (shadow) {
        rt::check(mem(c), kVsConstantShadow + 16 * reg, bytes, 0);
        rt::traced(kVsConstantShadow + 16 * reg, bytes);
        std::memmove(mem(c).base + kVsConstantShadow + 16 * reg, mem(c).base + data, size_t(bytes));
    }
}
// VOID D3DDevice_SetShaderConstantMode(D3DSHADERCONSTANTMODE): as the
// original (0x16AE60): D3DSCM_NORESERVEDCONSTANTS (0x10) as the device's
// flag 0x200, the mode (96 constants 0, 192 constants 1, 192 and the fixed
// pipeline 2) at +0x1918. Back to 96 constants it reloads the GPU's
// constants 60-62 from D3D's table (0x175A80) and the fixed pipeline's
// matrices, which the renderer's fixed-function path computes itself, and
// marks the shader state dirty (0x1600).
void set_shader_constant_mode(rt::Context& c) {
    const char* fn = "D3DDevice_SetShaderConstantMode";
    Device& d = device(fn);
    const uint32_t mode = arg(c, 0), m = mode & ~0x10u;
    if (m > 2) unmodelled(fn, strf("mode %#x", mode));
    const uint32_t flags = ld(c, g_device_storage + 8);
    st(c, g_device_storage + 8, mode & 0x10u ? flags | 0x200u : flags & ~0x200u);
    st(c, g_device_storage + 0x1918, m);
    if (m == 0) {
        st(c, g_dirty_flags, ld(c, g_dirty_flags) | 0x1600u);
        for (uint32_t k = 0; k < 12; ++k) d.vs_constants[60 + k / 4][k % 4] = ld(c, 0x175A80 + 4 * k);
    }
    ret(c, c.eax, 4);
}

// Fastcall: ecx the register, edx the data.
void set_vs_constant1(rt::Context& c) {
    load_vs_constants(c, "D3DDevice_SetVertexShaderConstant1", c.ecx, c.edx, 4, true);
    ret(c, c.eax, 0);
}
void set_vs_constant4(rt::Context& c) {
    load_vs_constants(c, "D3DDevice_SetVertexShaderConstant4", c.ecx, c.edx, 16, true);
    ret(c, c.eax, 0);
}
// ... and the number of dwords (4 a register) on the stack.
void set_vs_constant_not_inline(rt::Context& c) {
    const bool recording = rt::ld8(mem(c), g_device_storage + 8, 0) & 0x10;
    load_vs_constants(c, "D3DDevice_SetVertexShaderConstantNotInline", c.ecx, c.edx, arg(c, 0), !recording);
    ret(c, c.eax, 4);
}
void set_vs_constant_not_inline_fast(rt::Context& c) {
    load_vs_constants(c, "D3DDevice_SetVertexShaderConstantNotInlineFast", c.ecx, c.edx, arg(c, 0), false);
    ret(c, c.eax, 4);
}

// VOID D3DDevice_SetRenderStateNotInline(D3DRENDERSTATETYPE, DWORD): as the
// original, by range: the pixel-shader states (below 0x5C) go straight to the
// GPU and are stored; the simple ones (to 0x88) are stored and mark the dirty
// bits of their table entry (0x20A148); the rest go to their own setter
// through D3D's table (0x17F798), which the runtime replaces natively.
void set_render_state_not_inline(rt::Context& c) {
    const uint32_t state = arg(c, 0), value = arg(c, 1);
    if (state >= 0xA6) unmodelled("D3DDevice_SetRenderStateNotInline", strf("render state %#x", state));
    if (state >= 0x88) {
        host::call_guest(c, ld(c, 0x175778 + 4 * state), {value});
    } else {
        if (state >= 0x5C) st(c, g_dirty_flags, ld(c, g_dirty_flags) | ld(c, 0x20B410 + 4 * state));
        st(c, g_render_state + 4 * state, value);
    }
    ret(c, c.eax, 8);
}

// VOID D3DDevice_SetPixelShader(DWORD Handle): a pixel shader (a D3DPixelShader
// whose +8 is its D3DPIXELSHADERDEF), or 0 for the fixed function. As the
// original: the device keeps the handle (+0x780) and from the definition its
// final-combiner flag (+0x784), the texture-mode bit (+0x788) and the stage
// modes (+0x78C); unless the device is recording (flag 0x10 at +8) the
// definition's 0x39 registers are copied into D3D__RenderState, which the
// game can read back. The push-buffer writes are left to the renderer.
// Handle 0 also re-issues the texture factor, which only reaches the GPU.
void set_pixel_shader(rt::Context& c) {
    const uint32_t handle = arg(c, 0), dev = g_device_storage;
    st(c, dev + 0x780, handle);
    uint32_t dirty = ld(c, g_dirty_flags);
    if (!handle) {
        dirty |= 0x4800u;
        if (ld(c, dev + 0x784)) dirty |= 0x2000u;
        st(c, g_dirty_flags, dirty);
        ret(c, c.eax, 4);
        return;
    }
    const uint32_t def = ld(c, handle + 8);
    const uint32_t final_combiner = ld(c, def + 0x24) | ld(c, def + 0x20);
    if (!final_combiner && ld(c, dev + 0x784)) dirty |= 0x2000u;
    st(c, dev + 0x784, final_combiner);
    st(c, dev + 0x788, ld(c, def + 0xEC) & 0x100u);
    st(c, dev + 0x78C, ld(c, def + 0xD8));
    st(c, g_dirty_flags, dirty | 0x4000u);
    if (!(rt::ld8(mem(c), dev + 8, 0) & 0x10)) {
        for (uint32_t k = 0; k < 0x39; ++k) st(c, g_render_state + 4 * k, ld(c, def + 4 * k));
        st(c, g_render_state + 4 * 0x88, ld(c, def + 0xD8));  // D3DRS_PSTEXTUREMODES (0x181D90)
    }
    ret(c, c.eax, 4);
}

// LoadVertexShader(Handle, Address): as the original, unless the device is
// recording (flag 0x10), D3D's shadows of the program (device +0x1098, 16
// bytes a slot) and of the declaration's constants (0x180D50) (the lifted
// 0x172EE0); the GPU's program memory and constants get what the shader
// object's push-buffer form at +0x114 loads: program words (method 0x0B00)
// from Address on, and constants (0x0B80) from the register 0x1EA4 names.
void load_vertex_shader_impl(rt::Context& c, const char* fn, uint32_t handle, uint32_t address) {
    Device& d = device(fn);
    const uint32_t obj = handle - 1;
    if (!(rt::ld8(mem(c), g_device_storage + 8, 0) & 0x10)) host::call_guest(c, 0x16A5A0, {obj, address});
    const uint32_t dwords = ld(c, obj + 0xC);
    // Address is a program slot (16 bytes, four words), as SelectVertexShader's
    // start is and as draws read d.vs_program; the loads below run in words.
    uint64_t program_word = uint64_t(address) * 4;
    uint32_t constant = 0;
    for (uint32_t at = obj + 0x114, end = at + 4 * dwords; at < end;) {
        const uint32_t header = ld(c, at);
        const uint32_t count = header >> 18, method = header & 0xFFFFu;
        at += 4;
        if (method == 0x0B00) {
            // Counted only when a word changes: a load of the same program
            // again leaves issue_draw's hash of it as it is. (Compared and
            // copied whole: the GPU's slots are one run of words.)
            if (count && program_word + count > 136 * 4) unmodelled(fn, strf("a program past the GPU's 136 slots (from slot %u)", address));
            static_assert(sizeof d.vs_program == 136 * 4 * 4);
            rt::check(mem(c), at, uint64_t(count) * 4, 0);
            uint32_t* words = &d.vs_program[0][0] + program_word;
            const uint8_t* from = mem(c).base + at;
            if (std::memcmp(words, from, size_t(count) * 4) != 0) {
                std::memcpy(words, from, size_t(count) * 4);
                ++d.vs_program_writes;
            }
            program_word += count;
        } else if (method == 0x1EA4 && count == 1) {
            constant = ld(c, at) * 4;
        } else if (method == 0x0B80) {
            for (uint32_t k = 0; k < count; ++k, ++constant) {
                if (constant >= 192 * 4) unmodelled(fn, "constants past the GPU's 192");
                d.vs_constants[constant / 4][constant % 4] = ld(c, at + 4 * k);
            }
        } else {
            unmodelled(fn, strf("shader object method %04X x%u", method, count));
        }
        at += 4 * count;
    }
}

// SelectVertexShader(Handle, Address): as the original, with a handle the
// device takes the object (+0x790) and handle (+0x794), dirty bits 0x70
// and 0x1000 when the flags that matter (0x13) change; then the program
// start (+0x798) in either case.
void select_vertex_shader_impl(rt::Context& c, uint32_t handle, uint32_t address) {
    const uint32_t dev = g_device_storage;
    if (handle) {
        const uint32_t old_flags = ld(c, ld(c, dev + kDevVertexShader) + 4), obj = handle - 1;
        st(c, dev + kDevVertexShader, obj);
        st(c, dev + kDevVertexShader + 4, handle);
        uint32_t dirty = ld(c, g_dirty_flags) | 0x70u;
        if ((ld(c, obj + 4) ^ old_flags) & 0x13u) dirty |= 0x1000u;
        st(c, g_dirty_flags, dirty);
    }
    st(c, dev + kDevVertexShader + 8, address);
}

void load_vertex_shader(rt::Context& c) {
    load_vertex_shader_impl(c, "D3DDevice_LoadVertexShader", arg(c, 0), arg(c, 1));
    ret(c, c.eax, 8);
}
void select_vertex_shader(rt::Context& c) {
    select_vertex_shader_impl(c, arg(c, 0), arg(c, 1));
    ret(c, c.eax, 8);
}

// VOID D3DDevice_SetVertexShader(DWORD Handle): a vertex shader (object | 1)
// or an FVF, which the original turns into its fixed-function shader object
// at 0x184478 (the lifted 0x172DA0). As the original: the device keeps the
// object (+0x790), the handle (+0x794) and clears +0x798; dirty bits 0x70,
// 0x400 when the attribute layout (+0x10) changes and 0x1600 when the
// shader's flags (+4) do. The program upload and the viewport constants it
// pushes are left to the renderer, which reads these at draw time.
// VOID D3DDevice_SetModelView(CONST D3DMATRIX* pModelView,
//     CONST D3DMATRIX* pInverseModelView, CONST D3DMATRIX* pComposite):
// the title's own transforms for the fixed-function pipeline, the composite
// as D3D's own is, through the viewport to the screen (its
// GetProjectionViewportMatrix). As the original (0x174BC0): with a
// composite, dirty flag 0x80000000 on and 0x200 off, the composite kept at
// the device's +0x9B0 unless its flag 0x10 is set, and the three pushed to
// the GPU (the inverse's 4×3 only if given), which the runtime keeps for
// draws; with none, 0x80000000 off and 0x200 on (D3D's own again).
void set_model_view(rt::Context& c) {
    const char* fn = "D3DDevice_SetModelView";
    Device& d = device(fn);
    const uint32_t mv = arg(c, 0), inv = arg(c, 1), comp = arg(c, 2);
    const uint32_t dirty = ld(c, g_dirty_flags);
    if (!comp) {
        st(c, g_dirty_flags, (dirty & 0x7FFFFDFFu) | 0x200u);
        ret(c, c.eax, 12);
        return;
    }
    st(c, g_dirty_flags, (dirty & ~0x200u) | 0x80000000u);
    if (!(ld(c, g_device_storage + 8) & 0x10))
        for (uint32_t k = 0; k < 16; ++k) st(c, g_device_storage + 0x9B0 + 4 * k, ld(c, comp + 4 * k));
    auto f = [&](uint32_t a) { return std::bit_cast<float>(ld(c, a)); };
    for (uint32_t k = 0; k < 16; ++k) d.model_view[k] = f(mv + 4 * k), d.composite[k] = f(comp + 4 * k);
    if (inv)
        for (uint32_t k = 0; k < 12; ++k) d.inverse_model_view[k] = f(inv + 4 * k);
    ret(c, c.eax, 12);
}

// What the original's SetVertexShader (0x1739F0) pushes for a fixed-function
// shader object, besides its program: the GPU's attribute registers for
// the colours its vertices lack (the object's flags at +4: 0x400 diffuse,
// 0x800 specular, 0x1000 back diffuse, 0x2000 back specular), diffuse ones
// white and specular ones zero (SET_VERTEX_DATA4UB). Draws without that
// attribute read the register (issue_draw), so a vertex with no colour is white.
void absent_colour_registers(rt::Context& c, uint32_t vs) {
    Device& d = device("D3DDevice_SetVertexShader");
    const uint32_t flags = ld(c, vs + 4);
    constexpr struct { uint32_t flag, reg; float value; } kColours[] = {{0x400, 3, 1}, {0x800, 4, 0}, {0x1000, 7, 1}, {0x2000, 8, 0}};
    for (const auto& k : kColours) {
        if (flags & k.flag) continue;
        std::fill_n(d.attribute_values[k.reg], 4, k.value);
        d.attributes_written |= 1u << k.reg;
    }
}

void set_vertex_shader(rt::Context& c) {
    const char* fn = "D3DDevice_SetVertexShader";
    const uint32_t handle = arg(c, 0), dev = g_device_storage;
    const uint32_t old = ld(c, dev + kDevVertexShader);
    if (!old) unmodelled(fn, "no current vertex shader (the device's init sets the fixed-function one)");
    const uint32_t old_flags = ld(c, old + 4), old_layout = ld(c, old + 0x10);
    uint32_t vs = 0;
    if (handle & 1) {
        if (rt::ld8(mem(c), handle + 3, 0) & 0x10) {  // the object's flags: a vertex program
            load_vertex_shader_impl(c, fn, handle, 0);
            select_vertex_shader_impl(c, handle, 0);
            ret(c, c.eax, 4);
            return;
        }
        vs = handle - 1;
    } else {
        vs = 0x17A3B8;
        host::call_guest(c, 0x16A460, {vs, handle});
    }
    uint32_t dirty = ld(c, g_dirty_flags) | 0x70u;
    if (old_layout != ld(c, vs + 0x10)) dirty |= 0x400u;
    if (old_flags != ld(c, vs + 4)) dirty |= 0x1600u;
    st(c, g_dirty_flags, dirty);
    st(c, dev + kDevVertexShader, vs);
    st(c, dev + kDevVertexShader + 4, handle);
    st(c, dev + kDevVertexShader + 8, 0);
    absent_colour_registers(c, vs);
    ret(c, c.eax, 4);
}

// VOID D3DDevice_SetVertexShaderInput(DWORD Handle, DWORD StreamCount,
//     CONST D3DSTREAM_INPUT*): a shader with its own streams ({VertexBuffer,
// Stride, Offset} each), or with Handle 0 back to the device's streams. As
// the original: the device holds the buffers (internal references), keeps
// the handle (+0xAF0), the count (+0xAF4) and a copy of the inputs (+0xAF8),
// and swaps dirty bits 0x70 and 0x40000000.
constexpr uint32_t kDevInputHandle = 0xAF0, kDevInputCount = 0xAF4, kDevInputs = 0xAF8;
void set_vertex_shader_input(rt::Context& c) {
    const char* fn = "D3DDevice_SetVertexShaderInput";
    const uint32_t handle = arg(c, 0), count = arg(c, 1), inputs = arg(c, 2);
    if (handle && count > 16) unmodelled(fn, strf("%u streams", count));
    for (uint32_t k = 0; handle && k < count; ++k) {
        const uint32_t vb = ld(c, inputs + 12 * k);
        st(c, vb, ld(c, vb) + kIntRef1);
    }
    const uint32_t held = ld(c, g_device_storage + kDevInputCount);
    for (uint32_t k = 0; k < held; ++k) drop_internal_ref(c, ld(c, g_device_storage + kDevInputs + 12 * k), fn);
    const uint32_t dirty = ld(c, g_dirty_flags);
    if (!handle) {
        st(c, g_dirty_flags, (dirty & ~0x40000000u) | 0x70u);
        st(c, g_device_storage + kDevInputCount, 0);
        ret(c, c.eax, 12);
        return;
    }
    st(c, g_dirty_flags, (dirty & ~0x70u) | 0x40000000u);
    st(c, g_device_storage + kDevInputHandle, handle);
    st(c, g_device_storage + kDevInputCount, count);
    for (uint32_t k = 0; k < 3 * count; ++k) st(c, g_device_storage + kDevInputs + 4 * k, ld(c, inputs + 4 * k));
    ret(c, c.eax, 12);
}

// The render states D3D sets through functions (the "complex" ones, whose
// GPU encoding depends on other state): VOID D3DDevice_SetRenderState_X(DWORD
// Value). As the originals: the value into its slot of D3D's render-state
// table, and the dirty bits the original sets (TwoSidedLighting's only when
// enabled). The GPU state they derive is the renderer's to compute.
struct ComplexRenderState {
    const char* name;
    uint32_t state;  // its D3D render state (the numbering of Rs): the slot is D3D__RenderState + 4 * state
    uint32_t dirty;  // dirty bits set
};
constexpr ComplexRenderState kComplexRenderStates[] = {
    {"D3DDevice_SetRenderState_PSTextureModes", 136, 0x0},
    {"D3DDevice_SetRenderState_EdgeAntiAlias", 151, 0x0},
    {"D3DDevice_SetRenderState_ShadowFunc", 156, 0x0},
    {"D3DDevice_SetRenderState_FogColor", 138, 0x0},
    {"D3DDevice_SetRenderState_CullMode", 147, 0x0},
    {"D3DDevice_SetRenderState_FrontFace", 146, 0x0},
    {"D3DDevice_SetRenderState_NormalizeNormals", 142, 0x0},
    {"D3DDevice_SetRenderState_TextureFactor", 148, 0x0},
    {"D3DDevice_SetRenderState_LineWidth", 157, 0x0},
    {"D3DDevice_SetRenderState_Dxt1NoiseEnable", 159, 0x0},
    {"D3DDevice_SetRenderState_ZBias", 149, 0x0},
    {"D3DDevice_SetRenderState_LogicOp", 150, 0x0},
    {"D3DDevice_SetRenderState_FillMode", 139, 0x0},
    {"D3DDevice_SetRenderState_BackFillMode", 140, 0x0},
    {"D3DDevice_SetRenderState_TwoSidedLighting", 141, 0x9000},
    {"D3DDevice_SetRenderState_VertexBlend", 137, 0x200},
    {"D3DDevice_SetRenderState_ZEnable", 143, 0x0},
    {"D3DDevice_SetRenderState_StencilEnable", 144, 0x0},
    {"D3DDevice_SetRenderState_StencilFail", 145, 0x0},
    {"D3DDevice_SetRenderState_YuvEnable", 160, 0x0},
    {"D3DDevice_SetRenderState_OcclusionCullEnable", 161, 0x0},
    {"D3DDevice_SetRenderState_StencilCullEnable", 162, 0x0},
    {"D3DDevice_SetRenderState_RopZCmpAlwaysRead", 163, 0x0},
    {"D3DDevice_SetRenderState_RopZRead", 164, 0x0},
    {"D3DDevice_SetRenderState_DoNotCullUncompressed", 165, 0x0},
    {"D3DDevice_SetRenderState_MultiSampleMode", 154, 0x0},
    {"D3DDevice_SetRenderState_MultiSampleRenderTargetMode", 155, 0x0},
    {"D3DDevice_SetRenderState_MultiSampleAntiAlias", 152, 0x0},
    {"D3DDevice_SetRenderState_MultiSampleMask", 153, 0x0},
    {"D3DDevice_SetRenderState_SampleAlpha", 158, 0x0},
};
void set_complex_render_state(rt::Context& c, const ComplexRenderState& r) {
    const uint32_t v = arg(c, 0);
    st(c, g_render_state + 4 * r.state, v);
    const bool sets_dirty = r.dirty && (std::string_view(r.name) != "D3DDevice_SetRenderState_TwoSidedLighting" || v != 0);
    if (sets_dirty) st(c, g_dirty_flags, ld(c, g_dirty_flags) | r.dirty);
    ret(c, c.eax, 4);
}
template <size_t N> void complex_render_state(rt::Context& c) { set_complex_render_state(c, kComplexRenderStates[N]); }
template <size_t... I> constexpr std::array<HleFn, sizeof...(I)> complex_render_state_fns(std::index_sequence<I...>) {
    return {complex_render_state<I>...};
}
constexpr auto kComplexRenderStateFns = complex_render_state_fns(std::make_index_sequence<std::size(kComplexRenderStates)>());

struct D3dFn {
    const char* name;
    uint32_t arg_bytes;  // the original's stdcall argument bytes, as its ret n pops them (checked when written)
    HleFn fn;
};
constexpr D3dFn kD3d[] = {
    {"Direct3D_SetPushBufferSize", 8, set_push_buffer_size},
    {"Direct3D_CreateDevice", 24, create_device},
    {"D3DDevice_GetBackBuffer2", 4, get_back_buffer2},
    {"D3DDevice_GetDisplayMode", 4, get_display_mode},
    {"D3DDevice_SetPalette", 8, set_palette},
    {"D3DDevice_SetShaderConstantMode", 4, set_shader_constant_mode},
    {"D3DPalette_Lock2", 8, palette_lock2},
    {"D3DDevice_EnableOverlay", 4, enable_overlay},
    {"D3DDevice_GetDisplayFieldStatus", 4, get_display_field_status},
    {"D3DDevice_KickPushBuffer", 0, kick_push_buffer},
    {"D3DDevice_PersistDisplay", 0, persist_display},
    {"D3DDevice_GetOverlayUpdateStatus", 0, get_overlay_update_status},
    {"D3DDevice_UpdateOverlay", 20, update_overlay},
    {"D3DDevice_GetDepthStencilSurface2", 0, get_depth_stencil_surface2},
    {"D3DDevice_GetRenderTarget2", 0, get_render_target2},
    {"D3D_BlockOnResource", 4, block_on_resource},
    {"D3DResource_BlockUntilNotBusy", 4, block_on_resource},  // a jump to D3D_BlockOnResource in this build (0x16D740)
    {"D3DVertexBuffer_Lock2", 8, vertex_buffer_lock2},
    {"D3DResource_Release", 4, resource_release},
    {"D3DDevice_Release", 0, device_release},
    {"D3DResource_IsBusy", 4, resource_is_busy},
    {"D3DResource_Register", 8, resource_register},
    {"D3DDevice_SetVerticalBlankCallback", 4, set_vertical_blank_callback},
    {"D3DDevice_SetGammaRamp", 8, set_gamma_ramp},
    {"D3DDevice_BlockUntilIdle", 0, block_until_idle},
    {"D3DDevice_Clear", 24, clear},
    {"D3DDevice_CreateVertexShader", 16, create_vertex_shader},
    {"D3DDevice_SetTransform", 8, set_transform},
    {"D3DDevice_SetRenderState_Simple", 0, set_render_state_simple},
    {"D3DDevice_SetViewport", 4, set_viewport},
    {"D3DDevice_SetTexture", 8, set_texture},
    {"D3DDevice_SetVertexShaderInput", 12, set_vertex_shader_input},
    {"D3DDevice_SetPixelShader", 4, set_pixel_shader},
    {"D3DDevice_SetVertexShader", 4, set_vertex_shader},
    {"D3DDevice_SetModelView", 12, set_model_view},
    {"D3DDevice_LoadVertexShader", 8, load_vertex_shader},
    {"D3DDevice_SelectVertexShader", 8, select_vertex_shader},
    {"D3DDevice_SetRenderStateNotInline", 8, set_render_state_not_inline},
    {"D3DDevice_SetScreenSpaceOffset", 8, set_screen_space_offset},
    {"D3DDevice_SetVertexShaderConstant1", 0, set_vs_constant1},
    {"D3DDevice_BeginPush_4", 4, begin_push},
    {"D3DDevice_MakeSpace", 0, make_space},
    {"D3DDevice_BeginStateBig", 4, begin_state_big},
    {"D3DDevice_SetRenderTarget", 8, set_render_target},
    {"D3DDevice_DrawVertices", 12, draw_vertices},
    {"D3DDevice_DrawVerticesUP", 16, draw_vertices_up},
    {"D3DDevice_DrawIndexedVertices", 12, draw_indexed_vertices},
    {"D3DDevice_InsertFence", 0, insert_fence},
    {"D3DDevice_BlockOnFence", 4, block_on_fence},
    {"D3DDevice_EndPush", 4, end_push},
    {"D3DDevice_SetVertexShaderConstant4", 0, set_vs_constant4},
    {"D3DDevice_SetVertexShaderConstantNotInline", 4, set_vs_constant_not_inline},
    {"D3DDevice_SetVertexShaderConstantNotInlineFast", 4, set_vs_constant_not_inline_fast},
    {"D3DDevice_SetTextureStageStateNotInline", 12, set_texture_stage_state_not_inline},
    {"D3DDevice_SetTextureState_TexCoordIndex", 8, set_tex_coord_index},
    {"D3DDevice_SetTextureState_BumpEnv", 12, set_bump_env},
    {"D3DDevice_SetTextureState_BorderColor", 8, set_border_color},
    {"D3DDevice_SetTextureState_ColorKeyColor", 8, set_color_key_color},
    {"D3DDevice_GetProjectionViewportMatrix", 4, get_projection_viewport_matrix},
    {"D3DDevice_Swap", 4, swap},
    {"D3DDevice_CopyRects", 20, copy_rects},
    {"D3DDevice_Begin", 4, begin},
    {"D3DDevice_End", 0, end},
    {"D3DDevice_SetVertexData2f", 12, set_vertex_data_2f},
    {"D3DDevice_SetVertexData4f", 20, set_vertex_data_4f},
    {"D3DDevice_SetVertexDataColor", 8, set_vertex_data_color},
};

D3dConfig& config_storage() {
    static D3dConfig cfg;
    return cfg;
}

}  // namespace


const D3dConfig& d3d_config() { return config_storage(); }

namespace {
std::atomic<bool> g_loading_drawn{false}, g_riding_seen{false}, g_loading_fast{false};
}
// (A loading page's steps go as fast as the work is done: 1000 is the game's own word for no limit.)
float game_frame_limit() { return g_loading_fast.load(std::memory_order_relaxed) ? 1000.0f : g_game_frame_limit.load(std::memory_order_relaxed); }
void game_loading() { g_loading_drawn.store(true, std::memory_order_relaxed); }
void game_riding() { g_riding_seen.store(true, std::memory_order_relaxed); }
bool opening_films_wanted() { return !config_storage().settings || config_storage().settings->opening_films; }
bool g_flares = false;  // (the guest's one processor)
void lens_flares(bool drawn) { g_flares = drawn; }
bool lens_flares_drawn() { return g_flares; }
bool game_loading_drawn() { return g_loading_drawn.load(std::memory_order_relaxed); }
bool take_game_loading() { return g_loading_drawn.exchange(false, std::memory_order_relaxed); }
bool take_game_riding() { return g_riding_seen.exchange(false, std::memory_order_relaxed); }
void loading_fast(bool on) { g_loading_fast.store(on, std::memory_order_relaxed); }
void set_game_step(float step) { g_game_step.store(step, std::memory_order_relaxed); }
float game_step() { return g_game_step.load(std::memory_order_relaxed); }

void shutdown_d3d() {
    // The device belongs to the process through g_device, a raw pointer that
    // nothing destroyed: std::exit, which ends a run, runs no destructor
    // for it. Destroyed here, the menu goes first, then the renderer, which
    // waits for the GPU, saves the pipeline cache and frees its Vulkan
    // objects, the surface before the window.
    std::unique_ptr<Device> owned(std::exchange(g_device, nullptr));
    if (!owned) return;
    start_done();  // (an end in order)
    if (owned->config.input) owned->config.input->stop_rumble();
    // What the render thread still has queued, done while the device's
    // members are all here (they go before the renderer).
    if (owned->renderer) owned->renderer->flush();
    owned.reset();
    gfx::finish_png_writes();  // captured frames still being compressed
    gfx::capture::abandon();   // an F9 capture not finished: its trace closed, its folder named
}

void shutdown_player() {
    // What the end takes goes to the log, step by step, where it is more than half a second.
    const auto from = std::chrono::steady_clock::now();
    auto last = from;
    std::string steps;
    const auto step = [&](const char* what) {
        const auto now = std::chrono::steady_clock::now();
        if (const double s = std::chrono::duration<double>(now - std::exchange(last, now)).count(); s >= 0.05) steps += strf("%s%s %.2f s", steps.empty() ? "" : ", ", what, s);
    };
    finish_file_work();  // the files the game wrote, closed (kernel_io.cpp's Closer)
    step("files");
    // The run's file-call waits, as the long-frame log gives them per frame.
    if (const sched::Contention w = sched::contention_totals(); w.released || w.lock_waits) {
        const AsyncReads a = async_reads();
        std::fprintf(stderr,
                     "qilin: over the run, %llu host calls without the processor; the I/O lock waited for %llu times (%.1f ms), the processor "
                     "after a host call %llu times (%.1f ms); reads on asynchronous handles: %llu with an event, %llu with an APC, %llu with neither\n",
                     static_cast<unsigned long long>(w.released), static_cast<unsigned long long>(w.lock_waits), double(w.lock_wait_ns) / 1e6,
                     static_cast<unsigned long long>(w.processor_waits), double(w.processor_wait_ns) / 1e6, static_cast<unsigned long long>(a.evented),
                     static_cast<unsigned long long>(a.apc), static_cast<unsigned long long>(a.polled));
    }
    if (platform::Input* input = config_storage().input) input->stop_rumble();
    shutdown_dsound();  // the mixer joined and a --dump-audio file finished, before the sound device goes
    step("sound");
    shutdown_d3d();     // before the window and the controllers
    step("graphics");
    platform::file_writes().wait();  // (settings the menu's close just changed)
    step("settings");
    if (const double s = std::chrono::duration<double>(last - from).count(); s >= 0.5) qilin::log_out("qilin_run: the end took %.2f s: %s\n", s, steps.c_str());
    quit_done();        // a Windows sign-out waits no longer for the game
}

namespace {

// D3D's globals in this build (the guest layout at the top), by name, with
// a stop naming one that is missing or laid out otherwise than XDK 5558's
// D3D8 has it.
void find_d3d_globals() {
    const auto fail = [](const std::string& why) {
        std::fprintf(stderr, "qilin: %s\n", why.c_str());
        std::abort();
    };
    const auto symbol = [&](const char* name) {
        const XdkSymbol* s = xdk_symbol(name);
        if (!s) fail(strf("D3D's %s isn't among this build's XDK symbols", name));
        return s ? s->address : 0u;
    };
    const auto check = [&](const std::string& what, uint32_t found, uint32_t expected) {
        if (found != expected) fail(strf("D3D's %s is at %08X, not at %08X where XDK 5558's layout puts it", what.c_str(), found, expected));
    };
    g_device_pointer = symbol("D3D_g_pDevice");
    g_device_storage = g_device_pointer + 8;
    g_render_state = symbol("D3D_g_RenderState");
    g_texture_state = symbol("D3D_g_DeferredTextureState");
    g_dirty_flags = g_texture_state - 8;
    g_stream_table = symbol("D3D_g_Stream");
    check("D3D_g_ComplexRenderState", symbol("D3D_g_ComplexRenderState"), g_render_state + 4 * kRsPsTextureModes);
    check("device object", g_device_storage, g_dirty_flags + kStateTablesBytes);
    // Each complex render state's slot, where the database names it too.
    for (const ComplexRenderState& r : kComplexRenderStates) {
        const std::string name = "D3DRS_" + std::string(std::string_view(r.name).substr(std::string_view("D3DDevice_SetRenderState_").size()));
        if (const XdkSymbol* s = xdk_symbol(name, false)) check(name, s->address, g_render_state + 4 * r.state);
    }
}

}  // namespace

void register_d3d(const D3dConfig& config) {
    config_storage() = config;
    find_d3d_globals();
    add_idle_hook([](rt::Context& c) {
        if (!g_device) return;
        Device& d = *g_device;
        pump_window(d);
        // Pixels the title writes into a frame buffer while it waits (no draws, no Swap).
#if defined(QILIN_IOS)
        if (d.config.window && d.config.window->in_background()) return;
#endif
        const auto now = host::clock::now();
        if (!d.cpu_frames.empty() && now - d.cpu_frames_checked >= std::chrono::milliseconds(16)) {
            d.cpu_frames_checked = now;
            flush_cpu_frames(c, d);
        }
    });
    // By name, at this build's addresses. A replacement whose function this
    // build doesn't have (or XbSymbolDatabase doesn't name in it) isn't
    // registered: a call into the library that nothing replaces stops the
    // runtime, naming the address. One whose arguments differ from what the
    // replacement pops would unbalance the stack, so that stops here.
    const auto place = [](const char* name, uint32_t arg_bytes, HleFn fn) {
        const XdkSymbol* s = xdk_symbol(name);
        if (!s) return;
        const int pops = xdk_ret_bytes(name);
        if (pops >= 0 && uint32_t(pops) != arg_bytes) {
            std::fprintf(stderr, "qilin: D3D replacement %s pops %u argument bytes, this build's function %d\n", name, arg_bytes, pops);
            std::abort();
        }
        register_hle(s->address, name, fn);
    };
    for (const D3dFn& f : kD3d) place(f.name, f.arg_bytes, f.fn);
    for (size_t k = 0; k < std::size(kComplexRenderStates); ++k) place(kComplexRenderStates[k].name, 4, kComplexRenderStateFns[k]);
}

}  // namespace qilin::host

