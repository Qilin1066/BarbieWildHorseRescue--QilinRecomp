// Exercise the actual internal stream cache, including GPU-deferred frees,
// without a disc or a test-only API in the runtime. This translation unit
// supplies d3d.cpp's symbols in place of the library's copy.
#include "d3d.cpp"

#define REQUIRE(condition)                                                                        \
    do {                                                                                          \
        if (!(condition)) {                                                                       \
            std::fprintf(stderr, "vertex cache line %d: %s\n", __LINE__, #condition);                \
            return 1;                                                                             \
        }                                                                                         \
    } while (0)

int main() {
    using namespace qilin;
    // A run converted at once is bit for bit each vertex converted alone:
    // floats of every size, both colour orders, the signed and packed kinds.
    {
        std::vector<uint8_t> bytes(64 * 7);
        for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t(i * 37 + 11);
        for (uint32_t format : {0x12u, 0x22u, 0x32u, 0x42u, 0x72u, 0x40u, 0x30u, 0x44u, 0x21u, 0x31u, 0x25u, 0x16u}) {
            const uint32_t stride = 28, count = 13;
            std::vector<float> run(count * 4, -7.0f), one(4);
            host::convert_attribute_run(bytes.data() + 3, stride, count, format, run.data());
            for (uint32_t i = 0; i < count; ++i) {
                host::convert_attribute(bytes.data() + 3 + i * stride, format, one.data());
                REQUIRE(std::memcmp(one.data(), &run[i * 4], 16) == 0);
            }
        }
    }
    host::Device d;
    gfx::Config config;
    config.width = 64; config.height = 48; config.validation = true;
    std::string error;
    d.renderer = gfx::Renderer::create(config, &error);
    if (!d.renderer) {
        std::printf("Vertex cache test skipped: %s\n", error.c_str());
        const char* required = std::getenv("QILIN_REQUIRE_VULKAN");
        return required && std::string(required) == "1" ? 1 : 77;
    }
    auto ram = std::make_unique<uint8_t[]>(16u << 20);
    rt::Context c{};
    c.mem = ram.get(); c.mem_size = 16u << 20;
    rt::g_ram_aliases = false;
    std::array<host::Slot, 16> slots{};
    slots[0] = {0, 0, 0x42, 16};  // FLOAT4 positions
    auto stream = [&](uint32_t at, uint32_t count) {
        host::Vertices vertices;
        return host::stream_from_arena(c, d, slots, 0, at, at, 16, count, vertices);
    };
    // A run takes room in the arena only when it's drawn again in a later
    // frame than its first: before that it's converted for its draw alone.
    const uint32_t live_at = 0x1000;
    d.swaps = 0;
    REQUIRE(!stream(live_at, 256));
    REQUIRE(!stream(live_at, 256));  // again in the same frame: still not kept
    d.swaps = 1;
    REQUIRE(stream(live_at, 256));
    REQUIRE(d.runs_admitted == 1 && d.runs_turned_away == 2);
    {
        // From the arena, the guest's positions come with it (issue_draw
        // places flat draws by them: the floats left in `attr` are another draw's).
        host::Vertices vertices;
        REQUIRE(host::stream_from_arena(c, d, slots, 0, live_at, live_at, 16, 256, vertices));
        REQUIRE(vertices.arena[0] != gfx::DrawCmd::kNoArena && vertices.positions == ram.get() + live_at);
        REQUIRE(vertices.position_stride == 16 && vertices.position_format == 0x42);
    }
    // Fill the real arena with distinct cached runs, as dynamic meshes do,
    // each seen once in an earlier frame; and small runs, seen once too.
    // 1,024 vertices each, overlapping in guest memory: more than the
    // largest arena (2,097,152 vertices) holds.
    const uint32_t small_at = 12u << 20;
    for (uint32_t a = 0x2000; a < (12u << 20); a += 4096) {
        REQUIRE(!stream(a, 1024));
        REQUIRE(!stream(a, 16));
    }
    for (uint32_t draw = 0; draw < 1024; ++draw) REQUIRE(!stream(small_at + draw * 256, 16));
    d.swaps = 2;
    uint32_t at = 0x2000;
    for (; at < (12u << 20) && stream(at, 1024); at += 4096) {}
    REQUIRE(at < (12u << 20) && d.vertex_runs.size() >= 100);
    // What the large runs leave, filled with small ones.
    for (uint32_t a = 0x2000; a < (12u << 20) && stream(a, 16); a += 4096) {}
    for (uint32_t frame = 3; frame < 7; ++frame) {
        d.swaps = frame;
        // A live cached run still works when the arena has no free space.
        REQUIRE(stream(live_at, 256));
        const auto before = d.vertex_pressure_sweeps;
        for (uint32_t draw = 0; draw < 1024; ++draw) {
            REQUIRE(!stream(small_at + draw * 256, 16));
        }
        const auto sweeps = d.vertex_pressure_sweeps - before;
        if (sweeps > 1) {
            std::fprintf(stderr, "vertex cache: %llu full-cache sweeps in one frame\n", static_cast<unsigned long long>(sweeps));
            return 1;
        }
    }
    // By now the idle runs have been freed, but their space must remain
    // unavailable until the GPU submission retires. It is reusable afterwards.
    (void)d.renderer->read_back_buffer();  // submit and wait for its fence
    ++d.swaps;
    REQUIRE(stream(small_at, 16));
    REQUIRE(stream(live_at, 256));
    // Textures not drawn for long are dropped once their memory may hold
    // something else, or were read through a palette, and any after two
    // minutes; the others stay.
    {
        d.track.page_gen.assign(size_t(c.mem_size >> host::kTrackPageBits), 0);
        const auto add = [&](uint64_t key, uint32_t used, uint32_t seen, bool palettized) {
            host::Device::CachedTexture& e = host::cached_texture(d, key);
            gfx::TextureData t;
            t.width = t.height = 4, t.rgba.assign(64, 0x80);
            e.id = d.renderer->give_texture(0, std::move(t));
            e.texels.assign(64, 0x80);
            e.data = uint32_t(0xD00000 + key * 0x1000), e.used = used, e.seen = seen, e.palettized = palettized;
            return e.id != 0;
        };
        d.swaps = 5000;
        REQUIRE(add(1, 0, d.track.gen, false) && add(2, 0, 0, false) && add(3, 4900, d.track.gen, false) && add(4, 0, d.track.gen, true));
        const uint64_t dropped = d.textures_dropped;
        host::sweep_textures(d);
        REQUIRE(d.textures.contains(1) && !d.textures.contains(2) && d.textures.contains(3) && !d.textures.contains(4));
        REQUIRE(d.textures_dropped == dropped + 1 && host::cached_texture(d, 2).id == 0);  // made anew, not found through the small cache
        d.textures.erase(2);
        d.swaps = 8000;  // two minutes and more since 1 was drawn
        host::sweep_textures(d);
        REQUIRE(!d.textures.contains(1) && d.textures.contains(3));
        // A destroy ends another thread's writes to the memory: it's the
        // freed memory's from then on, until a resource there is locked.
        host::track_write(d, 0xE00000, 0x2000, false, true);
        REQUIRE(!d.track.foreign.empty());
        host::track_write(d, 0xE00000, 0x2000, true, false);
        REQUIRE(d.track.foreign.empty() && !d.track.freed.empty());
        host::track_write(d, 0xE00000, 0x2000, false, false);
        REQUIRE(d.track.freed.empty());
    }
    // A replacement larger than its texture ends at the same size as it, and
    // D3DTSS_MAXMIPLEVEL names the same size.
    {
        const uint32_t was = host::g_texture_state;
        host::g_texture_state = 0x800;
        std::memset(ram.get() + 0x800, 0, 128);
        for (const uint32_t state : {0u, 1u, 2u}) ram[0x800 + 4 * state] = 1;
        for (const uint32_t state : {3u, 4u, 5u}) ram[0x800 + 4 * state] = 2;
        host::Device::CachedTexture t;
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).max_level == 2);
        t.level_shift = 3;
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).max_level == 5);
        ram[0x800 + 4 * 7] = 1;  // MAXMIPLEVEL 1: the game's 128x128 of 256x256
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).min_level == 4);
        ram[0x800 + 4 * 7] = 0xFF, ram[0x800 + 4 * 7 + 3] = 0xFF;  // a value past every level: the last
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).min_level == 5);
        ram[0x800 + 4 * 7] = 0, ram[0x800 + 4 * 7 + 3] = 0;
        t.level_shift = -4;
        REQUIRE(host::stage_sampler(c, "test", 0, t, 3).max_level == 0);
        host::g_texture_state = was;
    }
    REQUIRE(d.renderer->validation_errors() == 0);
    std::puts("Vertex arena: runs admitted on a later frame; full: bounded sweeps, live runs retained, deferred space reused; idle textures swept");
    return 0;
}
