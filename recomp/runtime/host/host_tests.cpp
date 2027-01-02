// Tests for the runtime's host side; no game files needed.
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <thread>
#include <utility>
#include <vector>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <new>
#include <random>
#include <cstdio>
#include <string>

#if !defined(_WIN32)
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "clock.hpp"
#include "crypto.hpp"
#include "dds_read.hpp"
#include "disc_order.hpp"
#include "earlier_saves.hpp"
#include "path.hpp"
#include "short_memory.hpp"
#include "sched.hpp"
#include "surface_memory.hpp"
#include "test_crash.hpp"
#include "start_up.hpp"
#include "stop_notice.hpp"
#include "strf.hpp"
#include "time.hpp"
#include "build_line.hpp"
#include "host.hpp"
#include "held_save.hpp"
#include "input.hpp"
#include "found_files.hpp"
#include "mods.hpp"
#include "hud_placement.hpp"
#include "polygon_offset.hpp"
#include "scene_motion.hpp"
#include "texture_packs.hpp"

using namespace qilin;

namespace {
int failures = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        host::test::at_check(__LINE__, #cond);                                           \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

// A guest with 1 MB of RAM for the I/O manager's tests: a bump allocator for
// strings and structures, and stdcall calls into the kernel replacements.
struct Guest {
    std::unique_ptr<uint8_t[]> ram = std::make_unique<uint8_t[]>(0x100000);
    rt::Context c{};
    uint32_t next = 0x1000;
    Guest() {
        std::memset(ram.get(), 0, 0x100000);
        c.mem = ram.get();
        c.mem_size = 0x100000;
    }
    uint32_t alloc(uint32_t n) {
        const uint32_t at = next;
        next = (next + n + 15) & ~15u;
        return at;
    }
    uint32_t u32(uint32_t a) const {
        uint32_t v;
        std::memcpy(&v, ram.get() + a, 4);
        return v;
    }
    void put32(uint32_t a, uint32_t v) { std::memcpy(ram.get() + a, &v, 4); }
    uint32_t bytes(const void* p, uint32_t n) {
        const uint32_t at = alloc(n);
        std::memcpy(ram.get() + at, p, n);
        return at;
    }
    uint32_t object_string(const std::string& s) {  // Length, MaximumLength, Buffer
        const uint32_t buf = bytes(s.c_str(), uint32_t(s.size() + 1)), str = alloc(8);
        const uint16_t len = uint16_t(s.size()), max = uint16_t(s.size() + 1);
        std::memcpy(ram.get() + str, &len, 2);
        std::memcpy(ram.get() + str + 2, &max, 2);
        put32(str + 4, buf);
        return str;
    }
    uint32_t attributes(const std::string& name, uint32_t root = 0) {  // OBJECT_ATTRIBUTES
        const uint32_t oa = alloc(12);
        put32(oa, root);
        put32(oa + 4, object_string(name));
        put32(oa + 8, 0x40);  // OBJ_CASE_INSENSITIVE
        return oa;
    }
    uint32_t call_xdk(const char* fn, std::initializer_list<uint32_t> args) {
        const auto* symbol = host::xdk_symbol(fn);
        CHECK(symbol != nullptr);
        if (!symbol) return UINT32_MAX;
        c.esp = 0xF0000 - 4 * uint32_t(args.size() + 1);
        put32(c.esp, 0x5555);
        uint32_t k = 4;
        for (uint32_t a : args) put32(c.esp + (k += 4) - 4, a);
        rt::call_unlifted(c, symbol->address);
        CHECK(c.ret_to == 0x5555 && c.esp == 0xF0000);
        return c.eax;
    }
    uint32_t call(const char* fn, std::initializer_list<uint32_t> args) {
        const host::KernelExport* e = host::kernel_export(std::string_view(fn));
        c.esp = 0xF0000 - 4 * uint32_t(args.size() + 1);
        put32(c.esp, 0x5555);
        uint32_t k = 4;
        for (uint32_t a : args) put32(c.esp + (k += 4) - 4, a);
        rt::call_unlifted(c, host::kernel_addr(e->ordinal));
        CHECK(c.ret_to == 0x5555 && c.esp == 0xF0000);  // stdcall: every argument popped
        return c.eax;
    }
};

uint32_t g_seen = 0;
std::vector<uint32_t> g_io_completion;  // an I/O completion routine and its arguments, as the scheduler ran it
void fake_create_file(rt::Context& c) {  // stdcall, two arguments: returns their sum
    g_seen = host::arg(c, 0) + host::arg(c, 1);
    host::ret(c, g_seen, 8);
}
}  // namespace

int main(int argc, char** argv) {
    // Panels: tiles that share an edge and a box's contents are one, boxes that brush against each other aren't.
    {
        using qilin::host::hud::one_panel;
        const qilin::host::hud::Rect hearts{44, 226, 50, 102}, bar{225, 417, 50, 86}, number{100, 120, 60, 80}, gift{44, 226, 198, 250}, question{187, 453, 249, 440};
        CHECK(!one_panel(hearts, bar) && !one_panel(gift, question) && one_panel(hearts, number));
        CHECK(one_panel({100, 300, 50, 60}, {100, 300, 60, 200}) && one_panel({100, 200, 50, 60}, {200, 300, 50, 60}) && one_panel({100, 300, 50, 200}, {120, 280, 60, 190}));
        CHECK(!one_panel(hearts, {300, 400, 300, 320}));
        // The gifts' counter and the question beside it as the game draws them (21:9, the stables' gate): the frame's corner
        // lies in the counter's empty foot and is no part of it; frame, box and letters are one panel, counter, icon and number another.
        const qilin::host::hud::Rect counter{37, 229, 194, 258}, icon{51, 115, 194, 258}, zero{149, 160, 213, 238}, box{189, 453, 261, 451},
            corner{177, 209, 252, 268}, top{209, 241, 252, 268}, side{177, 209, 268, 284}, letter{212, 226, 309, 337};
        CHECK(!one_panel(counter, corner) && !one_panel(corner, counter) && !one_panel(counter, top) && !one_panel(counter, box));
        CHECK(one_panel(counter, icon) && one_panel(zero, counter) && one_panel(corner, top) && one_panel(corner, side) && one_panel(side, box) && one_panel(letter, box));
    }
    // The girl to choose in the mini games goes with her name; a player's half of the picture, or the whole of it, stays.
    {
        using qilin::host::hud::portrait_side, qilin::host::hud::portrait_shift;
        CHECK(portrait_side({0, 360, 189, 480}, 640, 480) == -1 && portrait_side({280, 640, 189, 480}, 640, 480) == 1);
        CHECK(!portrait_side({0, 640, 0, 480}, 640, 480) && !portrait_side({0, 320, 0, 480}, 640, 480) && !portrait_side({0, 640, 0, 240}, 640, 480) && !portrait_side({100, 300, 100, 300}, 640, 480));
        CHECK(portrait_shift({0, 360, 189, 480}, 0.5f, 0) == -90 && portrait_shift({280, 640, 189, 480}, 0.5f, 640) == 90 && portrait_shift({0, 360, 189, 480}, 1, 0) == 0);
    }
    // The title's name hangs from the left; the land behind it goes past both sides, the page's foot across.
    CHECK(qilin::host::hud::hangs_from(-34, 542, 640) == -1 && qilin::host::hud::hangs_from(98, 674, 640) == 1);
    CHECK(qilin::host::hud::hangs_from(-162, 734, 640) == 0 && qilin::host::hud::hangs_from(1, 641, 640) == 0);
    // And from the loading page on, until the horse goes: two seconds of it at most, as who arrives on foot has the HUD.
    {
        qilin::host::hud::RidingHud none;
        CHECK(!none(0.0, false, false) && !none(1.0, true, false) && none(1.1, false, false) && none(1.5, false, true) && !none(1.6, false, false));
        CHECK(!none(9.0, true, false) && none(9.5, false, false) && !none(11.1, false, false));
    }
    // Riding without the HUD: its pieces go, a fade over the picture (or a player's half) stays.
    CHECK(qilin::host::hud::riding_piece(520, 630, 80, 100, 640, 480));
    CHECK(qilin::host::hud::riding_piece(0, 640, 400, 430, 640, 480));
    CHECK(!qilin::host::hud::riding_piece(0, 640, 0, 480, 640, 480) && !qilin::host::hud::riding_piece(0, 320, 0, 480, 640, 480) &&
          !qilin::host::hud::riding_piece(NAN, 1, 0, 1, 640, 480));
    host::test::tell_crashes();
    if (argc > 1 && std::string_view(argv[1]) == "--fall") {  // (this program again: see below)
        if (argc > 2) host::keep_crash_report(argv[2]);
#if defined(_WIN32)
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);  // meant to fall: no box of Windows', and no wait for its report
#endif
        const volatile uintptr_t nowhere = 16;
        CHECK(nowhere == 16);
        *reinterpret_cast<volatile int*>(nowhere) = 1;
        std::_Exit(0);
    }
#if defined(_WIN32)
    // (This program again, for the game's own failed check: see below.)
    if (argc == 2 && std::string_view(argv[1]) == "--failed-check") {
        host::use_test_build_tables();
        host::register_kernel();
        Guest g;
        host::note_guest_message("a check failed");
        g.call("DbgBreakPoint", {});
        std::_Exit(0);
    }
#endif
#if !defined(QILIN_TEST_ASAN)  // (which reports falls itself)
    // A fall of this program names the check it had come to (test_crash.hpp).
    {
#if defined(_WIN32)
        std::FILE* const f = _popen((std::string("\"\"") + argv[0] + "\" --fall 2>&1\"").c_str(), "r");
#else
        std::FILE* const f = popen((std::string("'") + argv[0] + "' --fall 2>&1").c_str(), "r");
#endif
        std::string said;
        char part[256];
        while (f && std::fgets(part, sizeof part, f)) said += part;
        // Its report is kept for the next start, which takes it once.
        namespace fs = std::filesystem;
        const fs::path folder = fs::temp_directory_path() / ("qilin-crash-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(folder);
        CHECK(host::take_crash_report(folder).empty());
#if defined(_WIN32)
        (void)std::system((std::string("\"\"") + argv[0] + "\" --fall \"" + folder.string() + "\" >NUL 2>&1\"").c_str());
#else
        [[maybe_unused]] const int fell = std::system((std::string("'") + argv[0] + "' --fall '" + folder.string() + "' >/dev/null 2>&1").c_str());
#endif
        CHECK(host::take_crash_report(folder) == "crash-report.txt" && host::take_crash_report(folder).empty());
        {
            std::ifstream kept(folder / "crash-report.txt");
            const std::string report((std::istreambuf_iterator<char>(kept)), {});
            CHECK(report.find("crashed: ") != std::string::npos);
        }
        fs::remove_all(folder);
#if defined(_WIN32)
        CHECK(f && _pclose(f) != 0);
        CHECK(said.find("exception C0000005 on the tests' own thread") != std::string::npos);
#else
        CHECK(f && pclose(f) != 0);
#endif
        CHECK(said.find("the test fell at or after its checks in lines ") != std::string::npos && said.find(": nowhere == 16") != std::string::npos);
    }
#endif
    // No lifted build here: the replacements find made-up addresses for what they look up.
    host::use_test_build_tables();
    // The build's line (build_line.hpp), the log's first: the game, the
    // project's version, the system and processor; made by the first call.
    {
        host::announce_build("Test Game");
        const std::string line = std::string("Test Game QilinRecomp ") + QILIN_VERSION + " (" + qilin::kBuildSystem + " " +
                                 qilin::kBuildProcessor + ")";
        CHECK(qilin::g_build_line == line && qilin::g_build_line_size == line.size());
        CHECK(!line.contains("unknown"));
        host::announce_build("Another Game");
        CHECK(qilin::g_build_line == line);
    }
    {   // An allocation refused: tried again with the reserve given back; what is only made ahead fails at once.
        const std::new_handler before = std::get_new_handler();
        host::watch_memory();
        const std::new_handler refused = std::get_new_handler();
        const auto throws = [&] {
            try {
                refused();
                return false;
            } catch (const std::bad_alloc&) {
                return true;
            }
        };
        CHECK(refused != nullptr);
        if (refused) {
            {
                const host::MayFail ahead;
                CHECK(throws());
            }
            CHECK(!throws());
        }
        std::set_new_handler(before);
    }
    {  // disc_order.hpp: what the game opened first is read ahead first, from run to run
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / strf("qilin-disc-order-%u", unsigned(std::random_device{}()));
        const fs::path disc = root / "disc", list = root / "disc-order.txt";
        std::error_code ec;
        fs::create_directories(root, ec);
        host::DiscOrder order;
        order.opened(disc / "a", disc);
        order.keep();  // (no list: nothing kept)
        CHECK(!fs::exists(list));
        order.begin(list);
        for (const char* f : {"Levels/L2.rcf", "levels/l2.RCF", "menu.rcf"}) order.opened(disc / f, disc);
        order.keep();
        using Names = std::vector<std::string>;
        CHECK((host::DiscOrder::read(list) == Names{"levels/l2.rcf", "menu.rcf"}));
        order.begin(list);  // another run: its own first, then the earlier one's
        order.keep();
        CHECK((host::DiscOrder::read(list) == Names{"levels/l2.rcf", "menu.rcf"}));
        for (const char* f : {"intro", "menu.rcf"}) order.opened(disc / f, disc);
        order.keep();
        const Names names = host::DiscOrder::read(list);
        CHECK((names == Names{"intro", "menu.rcf", "levels/l2.rcf"}));
        std::vector<fs::path> files{disc / "z", disc / "MENU.rcf", disc / "b", disc / "Levels" / "L2.rcf"};
        CHECK(host::DiscOrder::arrange(files, disc, names) == 2);  // (as many as the list has)
        CHECK((files == std::vector<fs::path>{disc / "MENU.rcf", disc / "Levels" / "L2.rcf", disc / "b", disc / "z"}));
        fs::remove_all(root, ec);
    }
    // The earlier save picked in the menu, put back as the game starts; what was there goes into the history.
    {
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / ("qilin_host_tests_earlier-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        fs::remove_all(root, ec);
        const fs::path name = fs::path("UDATA") / "4541000d" / "1" / "game.sav";
        const fs::path save = root / "partition1" / name, history = root / "save-history" / "partition1" / name;
        fs::create_directories(save.parent_path());
        fs::create_directories(history);
        std::ofstream(save, std::ios::binary) << "new";
        std::ofstream(history / "1.bin", std::ios::binary) << "old";
        fs::last_write_time(history / "1.bin", fs::file_time_type::clock::now() - std::chrono::hours(2));
        const auto list = platform::earlier_saves(root);
        CHECK(list.size() == 1 && platform::ask_restore(root, list.at(0)));
        host::register_kernel_io({root, root});
        const auto bytes_of = [](const fs::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        CHECK(bytes_of(save) == "old" && bytes_of(history / "1.bin") == "new" && bytes_of(history / "2.bin") == "old");
        CHECK(!platform::restore_asked(root));
        host::register_kernel_io({root, root});
        CHECK(bytes_of(save) == "old");
        fs::remove_all(root, ec);
    }
    // Padded render surfaces track every pixel without consuming row padding.
    {
        const host::SurfaceMemory padded{17, 3, 128, true};
        CHECK(padded.bytes() == 324 && padded.fits(64, 388) && !padded.fits(64, 387));
        std::vector<uint8_t> pixels(324, 0xCC), expected;
        for (uint32_t row = 0; row < 3; ++row)
            for (uint32_t column = 0; column < 68; ++column) {
                const uint8_t value = uint8_t(row * 68 + column);
                pixels[row * 128 + column] = value;
                expected.push_back(value);
            }
        const auto read_pixels = [&] {
            std::vector<uint8_t> result;
            padded.rows(pixels.data(), [&](const uint8_t* row, size_t count) { result.insert(result.end(), row, row + count); });
            return result;
        };
        CHECK(read_pixels() == expected);
        pixels[100] ^= 0xFF;  // padding is not a CPU pixel update
        CHECK(read_pixels() == expected);
        pixels[323] ^= 0xFF;  // the final pixel was beyond the old tightly packed span
        CHECK(read_pixels() != expected);
        const host::SurfaceMemory tightly_packed{17, 3, 68, true}, swizzled{16, 4, 0, false};
        CHECK(tightly_packed.bytes() == 204 && tightly_packed.fits(0, 204));
        CHECK(swizzled.bytes() == 256 && swizzled.fits(0, 256));
        CHECK((!host::SurfaceMemory{17, 3, 64, true}.fits(0, 1024)));
        CHECK((!host::SurfaceMemory{0, 3, 64, true}.fits(0, UINT64_MAX)));
        CHECK((!host::SurfaceMemory{0x40000000, 1, 0, false}.fits(0, UINT64_MAX)));
    }
    // NT time arithmetic (time.hpp): relative and absolute due times, the
    // extremes saturating, a periodic timer's missed expirations run together.
    {
        namespace t = host::time;
        CHECK(t::interval_ticks(-7, 100) == 7);
        CHECK(t::interval_ticks(INT64_MIN, 100) == (uint64_t{1} << 63));
        CHECK(t::interval_ticks(99, 100) == 0);   // an absolute time already past
        CHECK(t::interval_ticks(107, 100) == 7);  // and one to come
        CHECK(t::add(UINT64_MAX - 1, 10) == UINT64_MAX);
        const auto now = t::Clock::time_point{} + std::chrono::seconds(1);
        CHECK(t::deadline(now, 0) == now);
        CHECK(t::deadline(now, 10) == now + std::chrono::nanoseconds(1000));
        CHECK(t::deadline(now, uint64_t{1} << 63) == t::Clock::time_point::max());
        CHECK(t::deadline(t::Clock::time_point::max() - std::chrono::nanoseconds(50), 1) == t::Clock::time_point::max());
        CHECK(t::next_period(100, 100, 1550) == 1600);  // the phase kept, 14 missed run together
        CHECK(t::next_period(100, 100, 100) == 200);
        CHECK(t::next_period(100, 100, 50) == 100);
        CHECK(t::next_period(UINT64_MAX - 10, 100, UINT64_MAX - 5) == UINT64_MAX);
    }
    // KeSetTimer on a guest KTIMER, without the scheduler's clock thread: an
    // absolute due time (a system time) becomes the interrupt clock's, and
    // INT64_MIN neither wraps nor stops.
    {
        Guest guest;
        const uint32_t timer = guest.alloc(0x28);
        const uint64_t before = host::sched::interrupt_time();
        const int64_t due = host::clock::system_time() + 10000000;  // a second from now
        CHECK(host::sched::set_timer(guest.c, timer, due, 0, 0) == 0);
        const uint64_t stored = uint64_t(guest.u32(timer + 0x10)) | (uint64_t(guest.u32(timer + 0x14)) << 32);
        CHECK(stored >= before && stored <= host::sched::interrupt_time() + 10000000);
        CHECK(guest.ram[timer + 3] == 1);  // inserted
        CHECK(host::sched::cancel_timer(guest.c, timer));
        CHECK(guest.ram[timer + 3] == 0 && !host::sched::cancel_timer(guest.c, timer));
        CHECK(host::sched::set_timer(guest.c, timer, INT64_MIN, 0, 0) == 0);
        CHECK(host::sched::cancel_timer(guest.c, timer));
    }

    // The kernel export table: names, argument sizes, data exports, fastcall.
    const host::KernelExport* e = host::kernel_export(190);
    CHECK(e && std::string(e->name) == "NtCreateFile" && e->arg_bytes == 36 && !e->data);
    e = host::kernel_export(156);
    CHECK(e && std::string(e->name) == "KeTickCount" && e->data);
    e = host::kernel_export(160);
    CHECK(e && std::string(e->name) == "KfRaiseIrql" && e->fastcall);
    CHECK(host::kernel_export(0) == nullptr && host::kernel_export(4000) == nullptr);
    CHECK(host::describe(host::kernel_addr(190)) == "kernel NtCreateFile (ordinal 190)");
    // qilin_run --press: scripted controller presses.
    {
        std::string why;
        CHECK(host::set_input_script("2300:start/10,2700:a+up,10:rt/1,20:lu+rl/30", &why));
        CHECK(!host::set_input_script("2300:jump", &why) && why.find("jump") != std::string::npos);
        CHECK(!host::set_input_script("start", &why));
        CHECK(!host::set_input_script("5:a/0", &why));
        CHECK(!host::set_input_script("5:", &why));
        CHECK(!host::set_input_script("5:a,", &why) && !why.empty());
        CHECK(!host::set_input_script("5:a+/2", &why) && !why.empty());
        CHECK(!host::set_input_script("5:unknown", nullptr));
        CHECK(host::set_input_script("5:a+up/2", &why) && why.empty());
        CHECK(host::set_input_script("", &why));  // none: no scripted controller
    }

    {
        uint32_t w = 0, h = 0;
        uint64_t hash = 0;
        // DDS: DXT1 with a clear texel, DXT5's alpha, 32-bit BGRX, and what can't be read says why.
        {
            const auto dds = [](uint32_t dw, uint32_t dh, const char* code, std::initializer_list<uint8_t> body) {
                std::vector<uint8_t> f(128);
                const auto put = [&](size_t at, uint32_t given) { std::memcpy(&f[at], &given, 4); };
                std::memcpy(f.data(), "DDS ", 4), put(4, 124), put(12, dh), put(16, dw);
                if (*code) put(80, 4), std::memcpy(&f[84], code, 4);
                else put(80, 0x40), put(88, 32), put(92, 0xFF0000), put(96, 0xFF00), put(100, 0xFF);
                f.insert(f.end(), body);
                return f;
            };
            std::vector<uint32_t> rgba;
            std::string why;
            // c0 (0) <= c1 (red): texels 0, 1, 2, 3 of the first row take each of the four; 3 is clear.
            CHECK(host::dds_pixels(dds(3, 1, "DXT1", {0, 0, 0x00, 0xF8, 0xE4, 0, 0, 0}), w, h, rgba, why) && w == 3 && h == 1);
            CHECK(rgba == std::vector<uint32_t>({0xFF000000u, 0xFF0000FFu, 0xFF00007Fu}));
            CHECK(host::dds_pixels(dds(4, 1, "DXT1", {0, 0, 0x00, 0xF8, 0xE4, 0, 0, 0}), w, h, rgba, why) && rgba[3] == 0);
            // DXT5: alpha 255 and 0, texel 1 the second, texel 2 a seventh down; blue throughout.
            CHECK(host::dds_pixels(dds(3, 1, "DXT5", {255, 0, 0x88, 0, 0, 0, 0, 0, 0x1F, 0, 0x1F, 0, 0, 0, 0, 0}), w, h, rgba, why));
            CHECK(rgba == std::vector<uint32_t>({0xFFFF0000u, 0x00FF0000u, 0xDAFF0000u}));
            {   // BC7 (DXGI 98), mode 6 with both its ends the same: one plain red; and one it can't read.
                std::vector<uint8_t> f = dds(3, 2, "DX10", {98, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0});
                const uint64_t low = 0x40 | uint64_t(0x3FFF) << 7 | uint64_t(0x3FFF) << 49 | uint64_t(1) << 63;
                for (int k = 0; k < 8; ++k) f.push_back(uint8_t(low >> (8 * k)));
                f.push_back(1), f.resize(f.size() + 7);
                CHECK(host::dds_pixels(f, w, h, rgba, why) && rgba == std::vector<uint32_t>(6, 0xFF0101FFu));
                f[128] = 95;
                CHECK(!host::dds_pixels(f, w, h, rgba, why) && why.contains("BC7"));
            }
            CHECK(host::dds_pixels(dds(1, 1, "", {1, 2, 3, 0}), w, h, rgba, why) && rgba == std::vector<uint32_t>({0xFF010203u}));
            CHECK(!host::dds_pixels(dds(8, 8, "DXT1", {0, 0, 0, 0, 0, 0, 0, 0}), w, h, rgba, why) && why == "it is cut short");
            CHECK(!host::dds_pixels(dds(4, 4, "ATI2", {}), w, h, rgba, why) && why.contains("DXT5"));
            CHECK(!host::dds_pixels(std::vector<uint8_t>(200), w, h, rgba, why) && why.contains("isn't a DDS"));
            CHECK(host::pack_hash("64x32_0123456789abcdef.dds", w, h, hash) && w == 64);
        }

    }
    {   // A save's trouble is told by the name the player gave it: the file is "save.dat" whichever it is.
        const auto fs_scratch = std::filesystem::temp_directory_path() / ("qilin-" + std::to_string(std::random_device{}()));
        (void)qilin::saves::unread_saves().take_note();
            {  // An Xbox save's file is "save.dat" whichever save it is: it is told by the name the player gave it.
                const std::filesystem::path of = fs_scratch / "qilin_host_tests_named";
                std::filesystem::create_directories(of);
                std::ofstream(of / "SaveMeta.xbx", std::ios::binary) << std::string("\xFF\xFEN\0a\0m\0e\0=\0B\0a\0r\0t\0\r\0\n\0", 24);
                qilin::saves::unread_saves().failed(of / "save.dat", "the disk is full");
                qilin::saves::unread_saves().failed(of / "SaveMeta.xbx", "the disk is full");
                CHECK(qilin::saves::unread_saves().take_note().starts_with("\"Bart\" couldn't be saved (the disk is full)."));
                std::error_code gone;
                std::filesystem::remove_all(of, gone);
            }
        std::error_code gone_too;
        std::filesystem::remove_all(fs_scratch, gone_too);
    }
    // Mods: a folder's files in the place of the disc's, whatever the case, the first by name before the next;
    // one switched off, the program and hidden files don't count; the disc's are back without them.
    {
        namespace fs = std::filesystem;
        const fs::path root = std::filesystem::temp_directory_path() / ("qilin_host_tests_mods-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        fs::remove_all(root, ec);
        const auto put = [&](const fs::path& name, const char* text) {
            fs::create_directories((root / name).parent_path());
            std::ofstream(root / name, std::ios::binary) << text;
        };
        put("disc/Sound/Music.rcf", "disc"), put("disc/Sound/Talk.rcf", "disc"), put("disc/default.xbe", "disc"), put("disc/fe.rcf", "disc");
        put("mods/b second/sound/MUSIC.rcf", "second!"), put("mods/b second/SOUND/talk.rcf", "second!");
        put("mods/A first/sound/music.rcf", "first"), put("mods/A first/default.xbe", "first"), put("mods/A first/.git/fe.rcf", "first");
        put("mods/A first/sound/new.rcf", "first");
        put("mods/off/fe.rcf", "off"), put("mods/off/off.txt", "");
        const auto read = [&](const char* name) -> std::string {
            Guest g;
            const uint32_t handle = g.alloc(4), iosb = g.alloc(8), buf = g.alloc(64);
            const std::string full = std::string("\\Device\\CdRom0\\") + name;
            if (g.call("NtOpenFile", {handle, 0x80100000, g.attributes(full.c_str()), iosb, 1, 0x60})) return "none";
            CHECK(g.call("NtReadFile", {g.u32(handle), 0, 0, 0, iosb, buf, 64, 0}) == 0);
            const std::string text(reinterpret_cast<const char*>(g.ram.get() + buf), g.u32(iosb + 4));
            CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
            return text;
        };
        host::register_kernel_io({.disc = root / "disc", .data = root / "hdd", .mods = root / "mods"});
        CHECK(read("SOUND\\music.RCF") == "first" && read("sound\\Talk.rcf") == "second!" && read("sound\\new.rcf") == "first");
        CHECK(read("default.xbe") == "disc" && read("fe.rcf") == "disc");
        auto mods = platform::mods_in(root / "mods");
        CHECK(mods.size() == 3 && mods[0].name == "A first" && mods[0].on && mods[2].name == "off" && !mods[2].on);
        CHECK(platform::switch_mod(mods[0], false) && platform::switch_mod(mods[2], true));
        host::register_kernel_io({.disc = root / "disc", .data = root / "hdd", .mods = root / "mods"});
        CHECK(read("sound\\music.rcf") == "second!" && read("fe.rcf") == "off" && read("sound\\new.rcf") == "none");
        // A mod in a folder of its own inside (as archives are packed) is found; one that replaces nothing, and an archive, are told.
        CHECK(platform::switch_mod(mods[2], false) && platform::switch_mod(mods[1], false));
        put("mods/packed/My pack v2/fe.rcf", "inner"), put("mods/packed/read me.txt", "hello"), put("mods/strange/other/thing.bin", "x"), put("mods/New.ZIP", "");
        host::register_kernel_io({.disc = root / "disc", .data = root / "hdd", .mods = root / "mods"});
        CHECK(read("fe.rcf") == "inner" && read("sound\\music.rcf") == "disc");
        CHECK(!platform::found_files().mod_does_nothing("packed") && platform::found_files().mod_does_nothing("strange") && !platform::found_files().mod_does_nothing("off"));
        CHECK(platform::archives_in(root / "mods") == std::vector<std::string>{"New.ZIP"});
        host::register_kernel_io({root / "disc", root / "hdd"});
        CHECK(read("sound\\music.rcf") == "disc" && read("fe.rcf") == "disc");
        fs::remove_all(root, ec);
    }

    // The picture's shape (aspect.cpp): the engine's projection at 0x28F5B0
    // widened after each build by k = (4/3)/A about the viewport's centre
    // (x column: k*x + (1-k)*tx*w, tx the viewport matrix's x offset at
    // 0x28F830 + 48), the other columns untouched; 4:3 leaves it exactly as
    // built, a change between frames rewrites the last build, and the shape
    // asked for is clamped to 4:3-4:1 (none: 16:9).
    {
        constexpr uint32_t kProjection = 0x28F5B0, kViewportX = 0x28F830 + 48;
        std::vector<uint8_t> memory(0x290000);
        rt::Context pc{};
        pc.mem = memory.data();
        pc.mem_size = uint32_t(memory.size());
        const rt::Mem pm{pc.mem, pc.mem_size};
        const auto put = [&](uint32_t a, float v) { const uint32_t u = std::bit_cast<uint32_t>(v); std::memcpy(memory.data() + a, &u, 4); };
        const auto get = [&](uint32_t a) { uint32_t u; std::memcpy(&u, memory.data() + a, 4); return std::bit_cast<float>(u); };
        float built[16];
        for (uint32_t i = 0; i < 16; ++i) put(kProjection + 4 * i, built[i] = 0.25f * float(i + 1));
        put(kViewportX, 0.5f);
        CHECK(host::game_aspect_ratio(0.0f) == 16.0f / 9.0f && host::game_aspect_ratio(1.0f) == 4.0f / 3.0f);
        CHECK(host::game_aspect_ratio(10.0f) == host::kMaxGameAspect && host::game_aspect_ratio(64.0f / 27.0f) == 64.0f / 27.0f);
        host::set_game_aspect(pm, 4.0f / 3.0f, false);
        host::projection_built(pc);
        for (uint32_t i = 0; i < 16; ++i) CHECK(get(kProjection + 4 * i) == built[i]);
        const auto widened = [&](float aspect) {
            const float k = (4.0f / 3.0f) / aspect;
            bool ok = true;
            for (uint32_t i = 0; i < 16; ++i) {
                const float want = i % 4 ? built[i] : k * built[i] + (1.0f - k) * 0.5f * built[i + 3];
                ok = ok && std::fabs(get(kProjection + 4 * i) - want) <= 1e-5f;
            }
            return ok;
        };
        host::set_game_aspect(pm, 16.0f / 9.0f, true);  // between frames: the last build, widened
        CHECK(widened(16.0f / 9.0f));
        for (uint32_t i = 0; i < 16; ++i) put(kProjection + 4 * i, built[i] = 0.5f * float(i) - 1.0f);  // the engine builds again
        host::projection_built(pc);
        CHECK(widened(16.0f / 9.0f));
        host::set_game_aspect(pm, 0.0f, true);  // none asked: 16:9, so nothing changes
        CHECK(widened(16.0f / 9.0f));
        host::set_game_aspect(pm, 32.0f / 9.0f, true);
        CHECK(widened(32.0f / 9.0f));
        host::set_game_aspect(pm, 4.0f / 3.0f, true);  // back to 4:3: the build exactly
        for (uint32_t i = 0; i < 16; ++i) CHECK(get(kProjection + 4 * i) == built[i]);
        // The field of view: both ways about the viewport's middle, at any shape, and back whole.
        put(kViewportX + 4, 0.5f);
        for (const float aspect : {4.0f / 3.0f, 21.0f / 9.0f}) {
            host::set_game_aspect(pm, aspect, true);
            host::set_field_of_view(pm, 125, true);
            const float across = (4.0f / 3.0f) / aspect * 0.8f, down = 0.8f;
            for (uint32_t i = 0; i < 16; i += 4) {
                CHECK(std::fabs(get(kProjection + 4 * i) - (across * built[i] + (1.0f - across) * 0.5f * built[i + 3])) <= 1e-5f);
                CHECK(std::fabs(get(kProjection + 4 * i + 4) - (down * built[i + 1] + (1.0f - down) * 0.5f * built[i + 3])) <= 1e-5f);
                CHECK(get(kProjection + 4 * i + 8) == built[i + 2] && get(kProjection + 4 * i + 12) == built[i + 3]);
            }
        }
        host::set_field_of_view(pm, 100, true);
        host::set_game_aspect(pm, 4.0f / 3.0f, true);
        for (uint32_t i = 0; i < 16; ++i) CHECK(get(kProjection + 4 * i) == built[i]);
    }
    {
        constexpr uint32_t near_addr = 0x28F884, far_addr = 0x28F888;
        constexpr uint32_t projection = 0x28F5B0, viewport_z = 0x28F830 + 40;
        std::vector<uint8_t> memory(0x290000);
        rt::Context pc{};
        pc.mem = memory.data();
        pc.mem_size = uint32_t(memory.size());
        const rt::Mem pm{pc.mem, pc.mem_size};
        const auto put = [&](uint32_t a, float v) { rt::st32(pm, a, std::bit_cast<uint32_t>(v), 0); };
        const auto get = [&](uint32_t a) { return std::bit_cast<float>(rt::ld32(pm, a, 0)); };
        const auto make_projection = [&](float clip_far) {
            const float q = clip_far / (clip_far - 40.0f);
            put(projection + 40, q);
            put(projection + 56, -q * 40.0f);
            host::projection_built(pc);
        };
        put(viewport_z, 1.0f);
        put(near_addr, 40.0f);
        put(far_addr, 10000.0f);
        make_projection(10000.0f);
        host::set_game_draw_distance(pm, 16, true);
        CHECK(get(far_addr) == 160000.0f && get(near_addr) == 40.0f);
        CHECK(std::fabs(get(projection + 40) - 160000.0f / 159960.0f) < 1e-6f);
        make_projection(160000.0f);
        CHECK(get(far_addr) == 160000.0f);
        host::set_game_draw_distance(pm, 1, true);
        CHECK(get(far_addr) == 10000.0f && std::fabs(get(projection + 40) - 10000.0f / 9960.0f) < 1e-6f);
    }
    host::set_regions({{0x11000, 0x14A840, "game"}});
    CHECK(host::describe(0x12345) == "game code at 00012345");

    // A registered replacement runs through rt::call_unlifted with stdcall
    // conventions: arguments from the stack, ret pops them and the return address.
    auto ram = std::make_unique<uint8_t[]>(0x10000);
    rt::Context c{};
    c.mem = ram.get();
    c.mem_size = 0x10000;
    c.esp = 0x8000 - 12;
    const uint32_t frame[3] = {0x1234u, 40u, 2u};  // return address, then the arguments
    std::memcpy(ram.get() + c.esp, frame, sizeof frame);
    // (The kernel's own may be registered already, by the earlier save's test above.)
    host::register_hle(host::kernel_addr(190), "NtCreateFile", fake_create_file);
    CHECK(host::hle_count() >= 1);
    rt::call_unlifted(c, host::kernel_addr(190));
    CHECK(g_seen == 42 && c.eax == 42 && c.ret_to == 0x1234u && c.esp == 0x8000);

    // Virtual memory: 64 KB reservations, committed pages zeroed, queries.
    host::VirtualMemory v;
    auto vram = std::make_unique<uint8_t[]>(0x100000);
    std::memset(vram.get(), 0xAB, 0x100000);
    v.init(vram.get(), 0x10000, 0x100000);
    const uint32_t r1 = v.reserve(0, 0x3000, 4, false), r2 = v.reserve(0, 0x1000, 4, false), r3 = v.reserve(0, 0x1000, 4, true);
    CHECK(r1 == 0x10000 && r2 == 0x20000 && r3 == 0xFF000 - 0xF000);  // granularity 64 KB; top down from the end
    CHECK(v.reserve(0x20000, 0x1000, 4, false) == 0);                 // taken
    CHECK(v.commit(r1 + 0x1800, 0x10, 4) && vram[r1 + 0x1000] == 0 && vram[r1] == 0xAB);  // only the touched page, zeroed
    auto q = v.query(r1 + 0x1004);
    CHECK(q && q->base == r1 + 0x1000 && q->size == 0x1000 && q->state == host::VirtualMemory::kMemCommit && q->allocation_base == r1);
    q = v.query(r1);
    CHECK(q && q->state == host::VirtualMemory::kMemReserve && q->size == 0x1000);
    q = v.query(0x30000);
    CHECK(q && q->state == host::VirtualMemory::kMemFree && q->size == r3 - 0x30000);
    CHECK(!v.commit(r1 + 0x2000, 0x2000, 4));  // runs past the reservation
    CHECK(v.committed_bytes() == 0x1000 && v.reserved_bytes() == 0x5000);
    vram[r1 + 0x1000] = 7;
    CHECK(v.decommit(r1 + 0x1000, 0x1000) && v.commit(r1 + 0x1000, 1, 4) && vram[r1 + 0x1000] == 0);  // recommitted: zero again
    CHECK(v.release(r1) && !v.release(r1) && v.reserve(0, 0x1000, 4, false) == 0x10000);

    // A fixed base's reservation covers the whole range asked for, not just
    // `size` bytes from the base rounded down; what's refused changes nothing.
    {
        host::VirtualMemory ranges;
        ranges.init(vram.get(), 0x10000, 0x100000);
        const uint32_t at = ranges.reserve(0x51001, 0x1000, 4, false);
        CHECK(at == 0x50000 && ranges.region_size(at) == 0x3000);
        CHECK(ranges.commit(0x51001, 0x1000, 4));
        CHECK(ranges.query(0x52000)->state == host::VirtualMemory::kMemCommit);
        vram[0x52000] = 0x77;
        CHECK(ranges.commit(0x52000, 1, 4) && vram[0x52000] == 0x77);  // already committed: kept
        CHECK(!ranges.commit(0x52001, 0, 4));                           // nothing to commit
        const uint64_t committed = ranges.committed_bytes();
        CHECK(!ranges.decommit(0x51000, 0) && ranges.committed_bytes() == committed);  // size 0 only from the base
        CHECK(!ranges.commit(0xFFFFFFF0u, 0x100, 4));
        CHECK(!ranges.decommit(at, 0xFFFFFFFFu));
        CHECK(ranges.committed_bytes() == committed);
        CHECK(ranges.decommit(at, 0) && ranges.committed_bytes() == 0);
        CHECK(ranges.commit(0x52000, 1, 4) && vram[0x52000] == 0);
        CHECK(!ranges.reserve(0xFFFFF000u, 0x2000, 4, false));
        CHECK(!ranges.reserve(0x50001, 0, 4, false));
        CHECK(!ranges.reserve(0, 0x1000, 4, false, 3));
        CHECK(!ranges.reserve(0, 0x1000, 4, false, 0x1000, 0x90000, 0x80000));  // lowest above highest
        CHECK(ranges.region_size(at) == 0x3000 && ranges.reserved_bytes() == 0x3000);
        // A smaller alignment packs reservations without 64 KB gaps.
        host::VirtualMemory dense;
        dense.init(vram.get(), 0x10000, 0x100000);
        CHECK(dense.reserve(0, 0x1000, 4, false, 0x1000) == 0x10000);
        CHECK(dense.reserve(0, 0x1000, 4, false, 0x1000) == 0x11000);
    }

#if !defined(_WIN32)
    // Run before the parent's first mapping: retain a pre-existing handler
    // across two maps. A self-chained handler recurses instead of reaching it.
    for (const int sig : {SIGSEGV, SIGBUS}) {
        const pid_t child = fork();
        CHECK(child >= 0);
        if (child == 0) {
            alarm(5);  // a broken signal chain must not hang the suite
            struct sigaction previous{};
            previous.sa_flags = SA_SIGINFO;
            previous.sa_sigaction = [](int, siginfo_t*, void*) { std::_Exit(42); };
            sigemptyset(&previous.sa_mask);
            if (sigaction(sig, &previous, nullptr) != 0) std::_Exit(10);
            std::string error;
            if (!host::map_guest_ram(0x100000, &error) || !host::map_guest_ram(0x100000, &error)) std::_Exit(11);
            raise(sig);  // outside the guest reservation: forwarded exactly once
            std::_Exit(12);
        }
        if (child > 0) {
            int status = 0;
            CHECK(waitpid(child, &status, 0) == child);
            CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);
        }
    }
#endif

    // Guest RAM: the same pages at 0, 0x80000000 and 0xF0000000, zero to start.
    {
        std::string error;
        uint8_t* g = host::map_guest_ram(0x100000, &error);
        CHECK(g != nullptr);
        if (g) {
            CHECK(g[0x1234] == 0 && g[rt::kRamCachedAlias + 0xFFFFF] == 0);
            g[0x1234] = 0x5A;
            CHECK(g[rt::kRamCachedAlias + 0x1234] == 0x5A && g[rt::kRamWriteCombinedAlias + 0x1234] == 0x5A);
            g[rt::kRamWriteCombinedAlias + 0xFFFF0] = 0xA5;
            CHECK(g[0xFFFF0] == 0xA5);
            // The virtual memory above RAM, on the host's pages: committed
            // pages read zero, and again after a decommit (whose pages the
            // host side keeps, to give out again), a release, and a
            // commit across pages kept and pages never used.
            host::VirtualMemory hv;
            hv.init(g, 0x100000, 0x400000, true);
            const uint32_t a = hv.reserve(0, 0x40000, 4, false);
            CHECK(a == 0x100000 && hv.commit(a, 0x8000, 4));
            bool zero = true;
            for (uint32_t k = 0; k < 0x8000; ++k) zero = zero && g[a + k] == 0;
            CHECK(zero);
            std::memset(g + a, 0xEE, 0x8000);
            CHECK(hv.decommit(a + 0x2000, 0x4000) && g[a + 0x1FFF] == 0xEE && g[a + 0x6000] == 0xEE);
            CHECK(hv.commit(a + 0x1000, 0x20000, 4));  // some still committed, some kept, most new
            zero = g[a + 0x1000] == 0xEE && g[a + 0x7FFF] == 0xEE;
            for (uint32_t k = 0x2000; k < 0x6000; ++k) zero = zero && g[a + k] == 0;
            for (uint32_t k = 0x8000; k < 0x21000; ++k) zero = zero && g[a + k] == 0;
            CHECK(zero);
            std::memset(g + a, 0xDD, 0x21000);
            CHECK(hv.release(a));
            const uint32_t b = hv.reserve(0, 0x40000, 4, false);
            CHECK(b == a && hv.commit(b, 0x40000, 4));
            zero = true;
            for (uint32_t k = 0; k < 0x40000; ++k) zero = zero && g[b + k] == 0;
            CHECK(zero);
            CHECK(hv.release(b));
            // RAM's first 64 KB again at 4 GB: a register + displacement
            // that passes 4 GB reaches what the x86's wrapped sum does.
            uint8_t* const wrap = g + (uint64_t(1) << 32);
            wrap[0x10] = 0x3C;
            CHECK(g[0x10] == 0x3C);
            g[0xFFFF] = 0xC3;
            CHECK(wrap[0xFFFF] == 0xC3);
            const rt::Mem m{g, 0x100000};
            rt::st32(m, 0xFFFFFFF0u, 0x7FF0u, 0x11223344u, 0);  // eax = -16, [eax + 0x7FF0] = 0x7FE0
            uint32_t word = 0;
            std::memcpy(&word, g + 0x7FE0, 4);
            CHECK(word == 0x11223344u);
            std::memcpy(g + 0x20, "\x55\x66\x77\x88", 4);
            CHECK(rt::ld32(m, 0xFFFFFFFCu, 0x24u, 0) == 0x88776655u);
        } else {
            std::fprintf(stderr, "map_guest_ram: %s\n", error.c_str());
        }
        rt::g_ram_aliases = false;
    }

    // A guest RAM map failing part way gives back what it had reserved and
    // mapped (4 GB of address space a time, which a retry then lacked).
    {
        const auto address_space_used = []() -> uint64_t {
#if defined(_WIN32)
            uint64_t used = 0;
            MEMORY_BASIC_INFORMATION mbi{};
            for (uint8_t* p = nullptr; VirtualQuery(p, &mbi, sizeof mbi); p = static_cast<uint8_t*>(mbi.BaseAddress) + mbi.RegionSize)
                if (mbi.State != MEM_FREE) used += mbi.RegionSize;
            return used;
#elif defined(__linux__)
            unsigned long long pages = 0;
            if (FILE* f = std::fopen("/proc/self/statm", "r")) {
                if (std::fscanf(f, "%llu", &pages) != 1) pages = 0;
                std::fclose(f);
            }
            return pages * uint64_t(sysconf(_SC_PAGESIZE));
#else
            return 0;  // (nothing to read it from: the failure itself is checked)
#endif
        };
#if defined(_WIN32)
        const int steps = 5;  // the four views, then the virtual memory's reservation
#else
        const int steps = 4;
#endif
        for (int step = 0; step < steps; ++step) {
            const uint64_t before = address_space_used();
            host::fail_guest_ram_map_step_for_tests(step);
            std::string error;
            CHECK(host::map_guest_ram(0x100000, &error) == nullptr && !error.empty());
            host::fail_guest_ram_map_step_for_tests(-1);
            const uint64_t after = address_space_used();
            CHECK(after < before + (uint64_t(1) << 30));  // not the 4 GB reservation
        }
    }

    // NtAllocateVirtualMemory / NtFreeVirtualMemory: the extents given back
    // to the caller, and a failure (here more committed pages than the
    // console's memory) leaving no reservation behind.
    {
        Guest guest;
        host::register_kernel();
        host::vm().init(guest.ram.get(), 0x10000, 0x80000);
        host::virtual_memory().init(guest.ram.get(), 0x80000, 0x100000);
        const uint32_t base = guest.alloc(4), size = guest.alloc(4);
        guest.put32(base, 0x91001);
        guest.put32(size, 0x1000);
        CHECK(guest.call("NtAllocateVirtualMemory", {base, 0, size, 0x3000, 4}) == 0);  // MEM_COMMIT | MEM_RESERVE
        CHECK(guest.u32(base) == 0x90000 && guest.u32(size) == 0x3000);
        CHECK(host::virtual_memory().query(0x92000)->state == host::VirtualMemory::kMemCommit);
        guest.put32(base, 0x91001);
        guest.put32(size, 1);
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x4000}) == 0);  // MEM_DECOMMIT: its whole page
        CHECK(guest.u32(base) == 0x91000 && guest.u32(size) == 0x1000);
        guest.put32(base, 0x91000);
        guest.put32(size, 0);
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x4000}) == 0xC000009F);  // size 0 away from the base
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x8000}) == 0xC000009F);  // released away from it too
        CHECK(guest.u32(base) == 0x91000 && guest.u32(size) == 0);
        guest.put32(base, 0xA0000);
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x8000}) == 0xC00000A0);  // nothing there
        guest.put32(base, 0x91000);
        guest.put32(base, 0x90000);
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x4000}) == 0);
        CHECK(guest.u32(base) == 0x90000 && guest.u32(size) == 0x3000);
        guest.put32(size, 0);
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x8000}) == 0);  // MEM_RELEASE
        // Released with the size first asked for (rounded to pages, as NT does).
        guest.put32(base, 0);
        guest.put32(size, 0x1800);
        CHECK(guest.call("NtAllocateVirtualMemory", {base, 0, size, 0x3000, 4}) == 0 && guest.u32(size) == 0x2000);
        const uint32_t odd = guest.u32(base);
        guest.put32(size, 0x1800);
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x8000}) == 0 && guest.u32(size) == 0x2000);
        CHECK(!host::virtual_memory().query(odd) || host::virtual_memory().query(odd)->state == host::VirtualMemory::kMemFree);
        // The null page, below the image: free, not part of it.
        {
            const uint32_t info = guest.alloc(28);
            CHECK(guest.call("NtQueryVirtualMemory", {0x1000, info}) == 0);
            CHECK(guest.u32(info) == 0x1000 && guest.u32(info + 4) == 0 && guest.u32(info + 16) == 0x10000);
        }
        guest.put32(base, 0xFFFFF000u);
        guest.put32(size, 0x2000);
        CHECK(guest.call("NtAllocateVirtualMemory", {base, 0, size, 0x1000, 4}) == 0xC000000D);  // past 4 GB
        CHECK(guest.u32(base) == 0xFFFFF000u && guest.u32(size) == 0x2000);
        guest.put32(base, 0);
        guest.put32(size, 0x80000);
        CHECK(guest.call("NtAllocateVirtualMemory", {base, 0, size, 0x3000, 4}) == 0xC0000017);  // STATUS_NO_MEMORY
        CHECK(host::virtual_memory().reserved_bytes() == 0);
        CHECK(guest.u32(base) == 0 && guest.u32(size) == 0x80000);

        const uint32_t contiguous = guest.call("MmAllocateContiguousMemory", {0x1001});
        CHECK(contiguous != 0);
        CHECK(guest.call("MmQueryAllocationSize", {contiguous}) == 0x2000);
        CHECK(guest.call("MmQueryAllocationSize", {contiguous | rt::kRamCachedAlias}) == 0x2000);
        CHECK(guest.call("MmQueryAllocationSize", {contiguous | rt::kRamWriteCombinedAlias}) == 0x2000);
        const uint32_t physical = contiguous + 0x123;
        CHECK(guest.call("MmGetPhysicalAddress", {physical}) == physical);
        CHECK(guest.call("MmGetPhysicalAddress", {physical | rt::kRamCachedAlias}) == physical);
        CHECK(guest.call("MmGetPhysicalAddress", {physical | rt::kRamWriteCombinedAlias}) == physical);
        guest.call("MmFreeContiguousMemory", {contiguous});
        CHECK(guest.call("MmQueryAllocationSize", {contiguous}) == 0);
        CHECK(guest.call("MmGetPhysicalAddress", {physical}) == 0);
        const uint32_t sys = guest.call("MmAllocateSystemMemory", {0x2500, 4});
        CHECK(sys != 0 && guest.call("MmQueryAllocationSize", {sys}) == 0x3000);
        CHECK(guest.call("MmFreeSystemMemory", {sys, 0x2500}) == 3);

        CHECK(guest.call("MmCreateKernelStack", {0, 0}) == 0);
        CHECK(guest.call("MmCreateKernelStack", {0x3000, 1}) == 0);
        const uint32_t stack_top = guest.call("MmCreateKernelStack", {0x3000, 0});
        CHECK(stack_top > 0x3000);
        const uint32_t stack_limit = stack_top - 0x3000;
        CHECK(host::virtual_memory().query(stack_limit - 1)->state == host::VirtualMemory::kMemReserve);
        CHECK(host::virtual_memory().query(stack_limit)->state == host::VirtualMemory::kMemCommit);
        CHECK(host::virtual_memory().committed_bytes() == 0x3000);
        CHECK(guest.call("MmQueryAllocationSize", {stack_limit}) == 0x3000);
        guest.call("MmDeleteKernelStack", {stack_top, stack_limit});
        CHECK(guest.call("MmQueryAllocationSize", {stack_limit}) == 0);
        // A size that isn't whole pages: the top is the pages' top, aligned.
        const uint32_t odd_top = guest.call("MmCreateKernelStack", {0x3001, 0});
        CHECK(odd_top && odd_top % 0x1000 == 0 && guest.call("MmQueryAllocationSize", {odd_top - 0x4000}) == 0x4000);
        guest.call("MmDeleteKernelStack", {odd_top, odd_top - 0x4000});
        host::vm().init(nullptr, 0, 0);
        host::virtual_memory().init(nullptr, 0, 0);
    }

    // A run that ended partway through a save (its handles dropped here, as a
    // crash or a power cut drops them): the next start puts the save back if
    // it is cut off, and only then. In a data folder so long that the save
    // history's files pass Windows' 260 characters.
    {
        namespace fs = std::filesystem;
        const fs::path root = (fs::temp_directory_path() / "qilin_host_tests_cut").concat("-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        fs::remove_all(qilin::long_folder(root / std::string(90, 'a')).parent_path(), ec);
        const fs::path hdd = qilin::long_folder(root / std::string(90, 'a') / std::string(90, 'b'));
        fs::create_directories(hdd, ec);
        CHECK(!ec);
        const auto start = [&] { host::register_kernel_io({root, hdd}); };
        start();
        Guest g;
        const uint32_t handle = g.alloc(4), iosb = g.alloc(8);
        const uint32_t name = g.attributes("\\Device\\Harddisk0\\Partition1\\cut.dat");
        const fs::path save = hdd / "partition1" / "cut.dat", history = hdd / "save-history" / "partition1" / "cut.dat";
        const fs::path note = history / ".changing";
        const auto bytes_of = [](const fs::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        const auto note_of = [](std::string_view bytes, bool written) {
            uint64_t h = 14695981039346656037ull;
            for (const char b : bytes) h = (h ^ uint8_t(b)) * 1099511628211ull;
            char line[80];
            std::snprintf(line, sizeof line, "qilin change %s %llu %016llx\n", written ? "written" : "before", (unsigned long long)bytes.size(), (unsigned long long)h);
            return line + std::string(bytes);
        };
        const auto write = [&](std::string_view bytes) {  // opened over the old save, and not closed
            CHECK(g.call("NtCreateFile", {handle, 0xC0100000, name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            const uint32_t out = g.u32(handle);
            CHECK(g.call("NtWriteFile", {out, 0, 0, 0, iosb, g.bytes(bytes.data(), uint32_t(bytes.size())), uint32_t(bytes.size()), 0}) == 0);
            host::finish_file_work();
            return out;
        };
        CHECK(g.call("NtClose", {write("first save")}) == 0);
        host::finish_file_work();
        CHECK(!fs::exists(note));  // nothing there before it: nothing to put back
        const uint32_t second = write("second save");
        CHECK(fs::exists(note) && bytes_of(history / "1.bin") == "first save");
        CHECK(g.call("NtClose", {second}) == 0);
        host::finish_file_work();
        CHECK(!fs::exists(note) && bytes_of(save) == "second save");
        write("thi");
        (void)qilin::saves::unread_saves().take_note();  // (the checks' before this)
        start();
        CHECK(bytes_of(save) == "second save" && bytes_of(history / "cut-off.bin") == "thi" && !fs::exists(note));
        CHECK(qilin::saves::unread_saves().take_note() == "cut.dat was cut off as the game ended the last time. Its last whole state is back.");
        // As long as before, but never written: zeros.
        write("third save.");
        host::register_kernel_io({root, root / "elsewhere"});  // (the handle dropped; this folder not looked at)
        std::ofstream(save, std::ios::binary) << std::string(11, '\0');
        start();
        CHECK(bytes_of(save) == "second save" && !fs::exists(note));
        // All of it written, the file still open as the run ended; and a
        // shorter save the game had closed: both stay as they are.
        write("fourth save, whole");
        start();
        CHECK(bytes_of(save) == "fourth save, whole" && !fs::exists(note));
        std::ofstream(save, std::ios::binary) << "short";
        std::ofstream(note, std::ios::binary) << note_of("short", true);
        start();
        CHECK(bytes_of(save) == "short" && !fs::exists(note));
        // Cut off before the history had its copy (a power cut between the two).
        const std::string whole = "fifth save, whole";
        CHECK(g.call("NtClose", {write(whole)}) == 0);
        host::finish_file_work();
        write("six");
        for (int n = 1; n <= 5; ++n) fs::remove(history / (std::to_string(n) + ".bin"), ec);
        start();
        CHECK(bytes_of(save) == whole && !fs::exists(note));
        // Closed by the game, the disk without all of it: parts missing at its
        // end or in its middle, its size kept or not. Another whole save, of
        // any size, is left alone, and so is one with a note that is damaged.
        const std::string closed = "a save the game closed";
        const auto left = [&](const std::string& now, const std::string& noted) {
            std::ofstream(save, std::ios::binary) << now;
            std::ofstream(note, std::ios::binary) << noted;
            start();
            return fs::exists(note) ? std::string("(the note is there)") : bytes_of(save);
        };
        std::string holed = closed;
        for (size_t k = 7; k < 12; ++k) holed[k] = '\0';
        for (const std::string& now : {closed, holed, closed.substr(0, 9), std::string(), std::string(closed.size(), '\0')})
            CHECK(left(now, note_of(closed, true)) == closed);
        for (const std::string now : {"short", "the one that was before the other"}) CHECK(left(now, note_of(closed, true)) == now);
        CHECK(left("short", note_of(closed, true).substr(0, 40)) == "short");
        // A note left from before, and the game has made a new, shorter save
        // since: over the empty rest of the old one, or as that was gone.
        std::ofstream(save, std::ios::binary | std::ios::trunc).flush();
        std::ofstream(note, std::ios::binary) << note_of(closed, false);
        CHECK(g.call("NtClose", {write("new")}) == 0);
        host::finish_file_work();
        CHECK(!fs::exists(note) && bytes_of(save) == "new");
        fs::remove(save, ec);
        std::ofstream(note, std::ios::binary) << note_of(closed, false);
        write("n");
        start();
        CHECK(bytes_of(save) == "n" && !fs::exists(note));
        // Replaced by another file of the game's, shorter than it: that stays.
        {
            CHECK(g.call("NtClose", {write("a longer save than the next")}) == 0);
            const uint32_t other = g.attributes("\\Device\\Harddisk0\\Partition1\\cut.new");
            CHECK(g.call("NtCreateFile", {handle, 0xC0110000, other, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            const uint32_t out = g.u32(handle);
            CHECK(g.call("NtWriteFile", {out, 0, 0, 0, iosb, g.bytes("next", 4), 4, 0}) == 0);
            const uint32_t to = g.alloc(16), text = g.bytes("\\Device\\Harddisk0\\Partition1\\cut.dat", 36);
            g.put32(to, 1);
            g.put32(to + 4, 0);
            g.put32(to + 8, 36 | 36 << 16);
            g.put32(to + 12, text);
            CHECK(g.call("NtSetInformationFile", {out, iosb, to, 16, 10}) == 0);
            host::finish_file_work();
            start();
            CHECK(bytes_of(save) == "next" && !fs::exists(note));
        }
        // Deleted meanwhile: it isn't brought back.
        std::ofstream(note, std::ios::binary) << note_of(closed, false);
        fs::remove(save, ec);
        start();
        CHECK(!fs::exists(save) && !fs::exists(note));
        host::register_kernel_io({root, root / "elsewhere"});
        fs::remove_all(hdd.parent_path(), ec);
        fs::remove_all(root, ec);
    }

    // The I/O manager, over a disc and a hard disk in a scratch directory.
    {
        namespace fs = std::filesystem;
        const fs::path root = (fs::temp_directory_path() / "qilin_host_tests_io").concat("-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "disc" / "Bundles");
        std::ofstream(root / "disc" / "Bundles" / "Common.dat", std::ios::binary) << "hello disc";
        std::ofstream(root / "disc" / "Bundles" / "notes.txt", std::ios::binary) << "x";
        host::register_kernel_io({root / "disc", root / "hdd"});
        Guest g;
        constexpr uint32_t kDos = 0xFFFFFFFD;  // ObDosDevicesDirectory()
        const uint32_t handle = g.alloc(4), iosb = g.alloc(8), buf = g.alloc(0x1000), off = g.alloc(8);

        CHECK(g.call("IoCreateSymbolicLink", {g.object_string("\\??\\D:"), g.object_string("\\Device\\CdRom0")}) == 0);
        CHECK(g.call("IoCreateSymbolicLink", {g.object_string("\\??\\D:"), g.object_string("\\Device\\CdRom0")}) == 0xC0000035);
        // Opened by its full name, or as "D:" under ObDosDevicesDirectory().
        CHECK(g.call("NtOpenSymbolicLinkObject", {handle, g.attributes("\\??\\D:", 0)}) == 0 && g.u32(handle));
        CHECK(g.call("NtOpenSymbolicLinkObject", {handle, g.attributes("D:", kDos)}) == 0 && g.u32(handle));
        CHECK(g.call("NtOpenSymbolicLinkObject", {handle, g.attributes("Q:", kDos)}) == 0xC0000034);
        {
            // Its target, and a buffer too short for it: STATUS_BUFFER_TOO_SMALL
            // (an error) with the length needed.
            CHECK(g.call("NtOpenSymbolicLinkObject", {handle, g.attributes("D:", kDos)}) == 0);
            const uint32_t d_link = g.u32(handle), target = g.alloc(8), text = g.alloc(64), needed = g.alloc(4);
            g.put32(target, 64u << 16);
            g.put32(target + 4, text);
            CHECK(g.call("NtQuerySymbolicLinkObject", {d_link, target, needed}) == 0 && g.u32(needed) == 14);
            CHECK(std::memcmp(g.ram.get() + text, "\\Device\\CdRom0", 14) == 0 && g.u32(target) == ((64u << 16) | 14));
            g.put32(target, 4u << 16);
            CHECK(g.call("NtQuerySymbolicLinkObject", {d_link, target, needed}) == 0xC0000023 && g.u32(needed) == 14);
            CHECK(g.call("NtClose", {d_link}) == 0);
        }

        // A disc file through the drive letter, matched case-insensitively;
        // reads at an offset and then from the file position, to the end.
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\BUNDLES\\common.DAT", kDos), iosb, 1, 0x60}) == 0);
        const uint32_t h = g.u32(handle);
        CHECK(h != 0 && g.u32(iosb) == 0 && g.u32(iosb + 4) == 1);  // FILE_OPENED
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 4, 7}) == 0 && g.u32(buf) == 0);
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 4, 8}) == 0 && g.u32(buf) == 0x120089);
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 4, 16}) == 0 && g.u32(buf) == 0x20);
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 4, 17}) == 0 && g.u32(buf) == 0);
        // Classes and requests not known here are refused, as the kernel does. (They ended the game.)
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 64, 99}) == 0xC0000003 && g.u32(iosb) == 0xC0000003);
        CHECK(g.call("NtSetInformationFile", {h, iosb, buf, 64, 99}) == 0xC0000003);
        CHECK(g.call("NtFsControlFile", {h, 0, 0, 0, iosb, 0x90999, 0, 0, 0, 0}) == 0xC0000010);
        g.put32(off, 0);
        g.put32(off + 4, 0);
        CHECK(g.call("NtReadFile", {h, 0, 0, 0, iosb, buf, 5, off}) == 0 && g.u32(iosb + 4) == 5);
        CHECK(std::memcmp(g.ram.get() + buf, "hello", 5) == 0);
        CHECK(g.call("NtReadFile", {h, 0, 0, 0, iosb, buf, 100, 0}) == 0 && g.u32(iosb + 4) == 5);
        CHECK(std::memcmp(g.ram.get() + buf, " disc", 5) == 0);
        CHECK(g.call("NtReadFile", {h, 0, 0, 0, iosb, buf, 100, 0}) == 0xC0000011);  // STATUS_END_OF_FILE
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 24, 5}) == 0);           // FileStandardInformation
        CHECK(g.u32(buf + 8) == 10 && g.ram[buf + 21] == 0);                              // EndOfFile; not a directory
        // FileInternalInformation (GetFileInformationByHandle's file index):
        // the same for the file opened again by a name of another case, not
        // the same as another file's.
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 8, 6}) == 0 && g.u32(iosb + 4) == 8);
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 4, 6}) == 0xC0000004);  // STATUS_INFO_LENGTH_MISMATCH
        const uint64_t file_index = uint64_t(g.u32(buf + 4)) << 32 | g.u32(buf);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\COMMON.dat", kDos), iosb, 1, 0x60}) == 0);
        const uint32_t again = g.u32(handle);
        CHECK(g.call("NtQueryInformationFile", {again, iosb, buf, 8, 6}) == 0 && (uint64_t(g.u32(buf + 4)) << 32 | g.u32(buf)) == file_index);
        CHECK(g.call("NtClose", {again}) == 0);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\notes.txt", kDos), iosb, 1, 0x60}) == 0);
        const uint32_t other = g.u32(handle);
        CHECK(g.call("NtQueryInformationFile", {other, iosb, buf, 8, 6}) == 0 && (uint64_t(g.u32(buf + 4)) << 32 | g.u32(buf)) != file_index);
        CHECK(g.call("NtClose", {other}) == 0);
        CHECK(g.call("NtClose", {h}) == 0 && g.call("NtClose", {h}) == 0xC0000008);

        const uint32_t disc_existing = g.attributes("D:\\bundles\\common.dat", kDos);
        const uint32_t disc_missing = g.attributes("D:\\bundles\\new.dat", kDos);
        CHECK(g.call("NtCreateFile", {handle, 0x80100000, disc_existing, iosb, 0, 0, 1, 3, 0x60}) == 0);
        CHECK(g.u32(iosb + 4) == 1);
        CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
        CHECK(g.call("NtCreateFile", {handle, 0x80100000, disc_missing, iosb, 0, 0, 1, 3, 0x60}) == 0xC00000A2);

        // The disc is read-only; names can't climb out of a device.
        CHECK(g.call("NtOpenFile", {handle, 0x40100000, g.attributes("D:\\bundles\\common.dat", kDos), iosb, 0, 0x60}) == 0xC00000A2);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\..\\x", kDos), iosb, 1, 0x60}) == 0xC000003A);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\missing", kDos), iosb, 1, 0x60}) == 0xC0000034);
        // Nor through a host separator, a drive name, a NUL, a run of dots or
        // a ".." deeper in (STATUS_OBJECT_NAME_INVALID; not found for ".."):
        // "bundles/../../x" would leave the disc.
        fs::create_directories(root / "outside");
        std::ofstream(root / "outside" / "x", std::ios::binary) << "out";
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles/../../outside/x", kDos), iosb, 1, 0x60}) == 0xC0000033);
        CHECK(g.u32(iosb) == 0xC0000033);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\C:x", kDos), iosb, 1, 0x60}) == 0xC0000033);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\...", kDos), iosb, 1, 0x60}) == 0xC0000033);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\..\\..\\outside\\x", kDos), iosb, 1, 0x60}) == 0xC000003A);
        CHECK(g.call("NtQueryFullAttributesFile", {g.attributes("D:\\bundles/../../outside/x", kDos), buf}) == 0xC0000033);
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\a/../../../outside/y"), iosb, 0, 0x80, 0, 5, 0x60}) == 0xC0000033);
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\..\\..\\outside\\y"), iosb, 0, 0x80, 0, 5, 0x60}) == 0xC000003A);
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\D:y"), iosb, 0, 0x80, 0, 5, 0x60}) == 0xC0000033);
        CHECK(!fs::exists(root / "outside" / "y"));
        {
            const char with_nul[] = "D:\\bundles\\common.dat\0.txt";
            CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes(std::string(with_nul, sizeof with_nul - 1), kDos), iosb, 1, 0x60}) == 0xC0000033);
        }
#if defined(_WIN32)
        // A device name opens the device, not a file, on Windows.
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\nul.txt"), iosb, 0, 0x80, 0, 5, 0x60}) == 0xC0000033);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\COM1", kDos), iosb, 1, 0x60}) == 0xC0000033);
#endif

        // A directory, enumerated through a mask, one entry per call.
        CHECK(g.call("NtOpenFile", {handle, 0x80100001, g.attributes("\\Device\\CdRom0\\bundles"), iosb, 3, 0x21}) == 0);
        const uint32_t dir = g.u32(handle), mask = g.object_string("*.DAT");
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, mask, 0}) == 0);
        CHECK(g.u32(buf + 40) == 10 && g.u32(buf + 60) == 10 && std::memcmp(g.ram.get() + buf + 64, "Common.dat", 10) == 0);
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, 0, 0}) == 0x80000006);  // STATUS_NO_MORE_FILES
        // A buffer short of the name: what fitted, and its length; one short
        // of the fixed part: refused before anything is read.
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 64 + 4, 1, mask, 1}) == 0x80000005);
        CHECK(g.u32(buf + 60) == 4 && g.u32(iosb + 4) == 68);
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 63, 1, mask, 1}) == 0xC0000004);
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, 0, 0}) == 0x80000006);
        // A mask that matches nothing, in a directory that isn't empty, is no
        // such file (XAPI's FindFirstFile: ERROR_FILE_NOT_FOUND), on the
        // restarted scan and on the calls after it.
        const uint32_t none = g.object_string("*.xyz");
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, none, 1}) == 0xC000000F);  // STATUS_NO_SUCH_FILE
        CHECK(g.u32(iosb) == 0xC000000F);
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, 0, 0}) == 0xC000000F);
        // Restarting with the first mask finds its entry again, then no more.
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, mask, 1}) == 0);
        CHECK(std::memcmp(g.ram.get() + buf + 64, "Common.dat", 10) == 0);
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, 0, 0}) == 0x80000006);
        // Restarting without a mask keeps the one before.
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, 0, 1}) == 0);
        CHECK(std::memcmp(g.ram.get() + buf + 64, "Common.dat", 10) == 0);
        CHECK(g.call("NtClose", {dir}) == 0);
        // A fresh handle's first query, with a mask that matches nothing: no such file too.
        CHECK(g.call("NtOpenFile", {handle, 0x80100001, g.attributes("\\Device\\CdRom0\\bundles"), iosb, 3, 0x21}) == 0);
        const uint32_t fresh = g.u32(handle);
        CHECK(g.call("NtQueryDirectoryFile", {fresh, 0, 0, 0, iosb, buf, 0x200, 1, none, 0}) == 0xC000000F);
        CHECK(g.call("NtClose", {fresh}) == 0);

        // The hard disk: create, write, close, and the file is on the host.
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\save.dat"), iosb, 0, 0x80, 0, 5, 0x60}) == 0);
        CHECK(g.u32(iosb + 4) == 2);  // FILE_CREATED
        const uint32_t w = g.u32(handle), text = g.bytes("abc", 3);
        CHECK(g.call("NtWriteFile", {w, 0, 0, 0, iosb, text, 3, 0}) == 0 && g.u32(iosb + 4) == 3);
        // FILE_WRITE_TO_END_OF_FILE, then the maintained file position.
        g.put32(off, 0xFFFFFFFFu);
        g.put32(off + 4, 0xFFFFFFFFu);
        CHECK(g.call("NtWriteFile", {w, 0, 0, 0, iosb, text, 3, off}) == 0 && g.u32(iosb + 4) == 3);
        CHECK(g.call("NtWriteFile", {w, 0, 0, 0, iosb, text, 3, 0}) == 0 && g.u32(iosb + 4) == 3);
        CHECK(g.call("NtFlushBuffersFile", {w, iosb}) == 0 && g.u32(iosb) == 0);
        CHECK(g.call("NtFlushBuffersFile", {0xFFFFFFFFu, iosb}) == 0xC0000008u && g.u32(iosb) == 0xC0000008u);
        CHECK(g.call("NtClose", {w}) == 0);
        std::string saved;
        std::getline(std::ifstream(root / "hdd" / "partition1" / "save.dat", std::ios::binary), saved);
        CHECK(saved == "abcabcabc");
        CHECK(g.call("NtQueryFullAttributesFile", {g.attributes("\\Device\\Harddisk0\\Partition1\\SAVE.DAT"), buf}) == 0);
        CHECK(g.u32(buf + 40) == 9 && g.u32(buf + 48) == 0x80);  // EndOfFile; FILE_ATTRIBUTE_NORMAL

        // The save history: five copies from before each change, one per
        // handle however many writes it makes, the newest 1.bin.
        const uint32_t save_name = g.attributes("\\Device\\Harddisk0\\Partition1\\save.dat");
        const fs::path history = root / "hdd" / "save-history" / "partition1" / "save.dat";
        for (uint32_t version = 1; version <= 6; ++version) {
            CHECK(g.call("NtCreateFile", {handle, 0xC0100000, save_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            const uint32_t out = g.u32(handle);
            g.ram[text] = uint8_t('0' + version);
            CHECK(g.call("NtWriteFile", {out, 0, 0, 0, iosb, text, 1, 0}) == 0);
            CHECK(g.call("NtWriteFile", {out, 0, 0, 0, iosb, text, 1, 0}) == 0);
            CHECK(g.call("NtFlushBuffersFile", {out, iosb}) == 0);
            CHECK(g.call("NtClose", {out}) == 0);
        }
        host::finish_file_work();  // the history's copies are written on a thread of their own
        std::string kept;
        std::getline(std::ifstream(history / "1.bin", std::ios::binary), kept);
        CHECK(kept == "55");
        std::getline(std::ifstream(history / "5.bin", std::ios::binary), kept);
        CHECK(kept == "11");  // "abcabcabc", before 1, dropped off the end
        CHECK(!fs::exists(history / "6.bin"));
        // A save marked read-only (copied from a disc) can still be saved.
        fs::permissions(root / "hdd" / "partition1" / "save.dat", fs::perms::owner_write, fs::perm_options::remove);
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, save_name, iosb, 0, 0x60}) == 0);
        CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
        // A cache partition keeps no history.
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition3\\c.bin"), iosb, 0, 0x80, 0, 5, 0x60}) == 0);
        CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition3\\c.bin"), iosb, 0, 0x80, 0, 5, 0x60}) == 0);
        CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
        CHECK(!fs::exists(root / "hdd" / "save-history" / "partition3"));
        // A history that can't be written refuses the change: the save stays.
        host::finish_file_work();
        fs::remove_all(root / "hdd" / "save-history");
        std::ofstream(root / "hdd" / "save-history", std::ios::binary) << "blocked";
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, save_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0xC0000022);
        CHECK(fs::file_size(root / "hdd" / "partition1" / "save.dat") == 2);
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t guarded = g.u32(handle);
        CHECK(g.call("NtWriteFile", {guarded, 0, 0, 0, iosb, text, 3, 0}) == 0xC0000022 && g.u32(iosb + 4) == 0);
        const uint32_t size_in = g.alloc(8);
        g.put32(size_in, 0);
        g.put32(size_in + 4, 0);
        CHECK(g.call("NtSetInformationFile", {guarded, iosb, size_in, 8, 20}) == 0xC0000022);  // truncating it: refused too
        CHECK(g.call("NtClose", {guarded}) == 0);
        CHECK(fs::file_size(root / "hdd" / "partition1" / "save.dat") == 2);
        fs::remove(root / "hdd" / "save-history");
        // A copy the closer's thread couldn't publish (1.bin not a file): that
        // change went ahead; the next save's copy is made before its change,
        // which is refused while it can't be, and the thread takes over again
        // once one is published.
        fs::create_directories(history / "1.bin");
        const auto change_save = [&](uint32_t expected) {
            CHECK(g.call("NtOpenFile", {handle, 0xC0100000, save_name, iosb, 0, 0x60}) == 0);
            const uint32_t changer = g.u32(handle);
            CHECK(g.call("NtWriteFile", {changer, 0, 0, 0, iosb, text, 1, 0}) == expected);
            CHECK(g.call("NtClose", {changer}) == 0);
        };
        change_save(0);
        host::finish_file_work();
        CHECK(fs::is_directory(history / "1.bin") && !fs::exists(history / "2.bin"));
        change_save(0xC0000022);
        fs::remove(history / "1.bin");
        change_save(0);
        CHECK(fs::file_size(history / "1.bin") == 2);  // made before the change, with no wait for the thread
        change_save(0);
        host::finish_file_work();
        // The same bytes again make no new copy: the older, different ones
        // aren't pushed out by five copies of one save.
        CHECK(fs::file_size(history / "1.bin") == 2 && !fs::exists(history / "2.bin"));
        // What a publication cut short left (its staged copy) is put back in
        // the history at the next save, before that save's own copy.
        fs::create_directories(history / ".history-1-0");
        std::ofstream(history / ".history-1-0" / "incoming.bin", std::ios::binary) << "77";
        // (Later than 1.bin beyond doubt: a file system can date a write some milliseconds back.)
        fs::last_write_time(history / ".history-1-0" / "incoming.bin", fs::last_write_time(history / "1.bin") + std::chrono::seconds(1));
        change_save(0);
        host::finish_file_work();
        CHECK(!fs::exists(history / ".history-1-0"));
        std::getline(std::ifstream(history / "2.bin", std::ios::binary), kept);
        CHECK(kept == "77");
        std::getline(std::ifstream(history / "1.bin", std::ios::binary), kept);
        CHECK(kept == "66");
        // A staged copy that can't be published just now is still there afterwards.
        fs::remove(history / "1.bin");
        fs::create_directories(history / "1.bin");
        fs::create_directories(history / ".history-1-0");
        std::ofstream(history / ".history-1-0" / "incoming.bin", std::ios::binary) << "88";
        change_save(0);
        host::finish_file_work();
        {
            bool kept_stage = false;
            for (const auto& entry : fs::recursive_directory_iterator(history)) {
                std::string bytes;
                if (entry.path().filename() == "incoming.bin" || entry.path().extension() == ".bin")
                    if (entry.is_regular_file()) std::getline(std::ifstream(entry.path(), std::ios::binary), bytes);
                kept_stage |= bytes == "88";
            }
            CHECK(kept_stage);
        }
        fs::remove(history / "1.bin");
        change_save(0);
        host::finish_file_work();
        fs::remove_all(root / "hdd" / "save-history");

        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t rw = g.u32(handle);
        // Negative offsets and short structures are refused, the position kept.
        g.put32(off, 0);
        g.put32(off + 4, 0x80000000u);
        CHECK(g.call("NtReadFile", {rw, 0, 0, 0, iosb, buf, 1, off}) == 0xC000000D && g.u32(iosb + 4) == 0);
        CHECK(g.call("NtWriteFile", {rw, 0, 0, 0, iosb, text, 1, off}) == 0xC000000D);
        CHECK(g.call("NtSetInformationFile", {rw, iosb, off, 8, 14}) == 0xC000000D);
        CHECK(g.call("NtSetInformationFile", {rw, iosb, off, 1, 20}) == 0xC0000004);
        CHECK(g.call("NtSetInformationFile", {rw, iosb, off, 0, 13}) == 0xC0000004);
        CHECK(g.call("NtQueryInformationFile", {rw, iosb, buf, 8, 14}) == 0 && g.u32(buf) == 0 && g.u32(buf + 4) == 0);
        // A handle that isn't one: its IO_STATUS_BLOCK says so too.
        CHECK(g.call("NtReadFile", {0xFFFCu, 0, 0, 0, iosb, buf, 1, 0}) == 0xC0000008 && g.u32(iosb) == 0xC0000008);
        // FILE_WRITE_TO_END_OF_FILE is the NT sentinel, not a negative seek.
        g.put32(off, 0xFFFFFFFFu);
        g.put32(off + 4, 0xFFFFFFFFu);
        CHECK(g.call("NtWriteFile", {rw, 0, 0, 0, iosb, text, 1, off}) == 0);
        CHECK(fs::file_size(root / "hdd" / "partition1" / "save.dat") == 3);
        g.put32(off, 0);
        g.put32(off + 4, 0);
        CHECK(g.call("NtReadFile", {rw, 0, 0, 0, iosb, buf, 8, off}) == 0 && g.u32(iosb + 4) == 3);
        CHECK(g.call("NtFlushBuffersFile", {rw, iosb}) == 0);  // a read's EOF on a read/write handle is no failure
        CHECK(g.call("NtClose", {rw}) == 0);
        // A read-only handle on a writable partition sees another's growth.
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t reader = g.u32(handle);
        CHECK(g.call("NtReadFile", {reader, 0, 0, 0, iosb, buf, 8, 0}) == 0 && g.u32(iosb + 4) == 3);
        {
            std::ofstream grow(root / "hdd" / "partition1" / "save.dat", std::ios::binary | std::ios::app);
            grow << "more";
        }
        CHECK(g.call("NtReadFile", {reader, 0, 0, 0, iosb, buf, 8, 0}) == 0 && g.u32(iosb + 4) == 4);
        CHECK(g.call("NtReadFile", {reader, 0, 0, 0, iosb, buf, 8, 0}) == 0xC0000011);
        CHECK(g.call("NtClose", {reader}) == 0);
        const uint32_t permission_file = g.attributes("\\Device\\Harddisk0\\Partition3\\permission.dat");
        CHECK(g.call("NtCreateFile", {handle, 0x80100000, permission_file, iosb, 0, 0, 1, 3, 0x60}) == 0);
        const uint32_t created_for_reading = g.u32(handle);
        CHECK(g.call("NtWriteFile", {created_for_reading, 0, 0, 0, iosb, text, 1, off}) == 0xC0000022);
        CHECK(g.call("NtClose", {created_for_reading}) == 0);
        // Deleting a save keeps it in the history first.
        CHECK(g.call("NtOpenFile", {handle, 0xC0110000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t doomed = g.u32(handle), yes = g.alloc(4);
        g.ram[yes] = 1;
        CHECK(g.call("NtSetInformationFile", {doomed, iosb, yes, 1, 13}) == 0);
        CHECK(g.call("NtClose", {doomed}) == 0);
        host::finish_file_work();  // (its last write may still be synced to the disk: only then is it gone)
        CHECK(!fs::exists(root / "hdd" / "partition1" / "save.dat"));
        CHECK(fs::file_size(history / "1.bin") == 7);
#if defined(_WIN32)
        {   // A save another program holds without sharing it (a virus scanner, a cloud folder): waited for;
            // held for longer it is refused, and neither made anew nor deleted before the game has read it.
            const fs::path held_file = root / "hdd" / "partition1" / "held.dat";
            std::ofstream(held_file, std::ios::binary) << "progress";
            const auto hold = [&] { return CreateFileW(held_file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr); };
            const uint32_t held_name = g.attributes("\\Device\\Harddisk0\\Partition1\\held.dat");
            (void)qilin::saves::unread_saves().take_note();  // (the checks' before this)
            HANDLE scanner = hold();
            CHECK(scanner != INVALID_HANDLE_VALUE);
            std::thread lets_go([scanner] {
                std::this_thread::sleep_for(std::chrono::milliseconds(800));
                CloseHandle(scanner);
            });
            CHECK(g.call("NtOpenFile", {handle, 0x80100000, held_name, iosb, 1, 0x60}) == 0);
            lets_go.join();
            CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
            CHECK(qilin::saves::unread_saves().take_note().empty());
            qilin::saves::held_wait_ms = 50;
            scanner = hold();
            CHECK(g.call("NtOpenFile", {handle, 0x80100000, held_name, iosb, 1, 0x60}) == 0xC0000022);
            CHECK(qilin::saves::unread_saves().take_note().find("held.dat") != std::string::npos);
            CloseHandle(scanner);
            CHECK(g.call("NtCreateFile", {handle, 0xC0100000, held_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0xC0000022);  // made anew
            CHECK(!qilin::saves::unread_saves().take_note().empty());
            qilin::saves::unread_saves().failed("saves/full.dat", "the disk is full");  // (the reason, on screen)
            CHECK(qilin::saves::unread_saves().take_note().starts_with("full.dat couldn't be saved (the disk is full)."));
            CHECK(qilin::saves::unread_saves().take_note().empty());
            CHECK(g.call("NtOpenFile", {handle, 0x00010000, held_name, iosb, 7, 0x40}) == 0);  // DELETE
            const uint32_t to_delete = g.u32(handle), set = g.alloc(4);
            g.ram[set] = 1;
            CHECK(g.call("NtSetInformationFile", {to_delete, iosb, set, 1, 13}) == 0xC0000022);
            CHECK(g.call("NtClose", {to_delete}) == 0);
            CHECK(fs::file_size(held_file) == 8);
            CHECK(g.call("NtOpenFile", {handle, 0x80100000, held_name, iosb, 1, 0x60}) == 0);  // read: the game's again
            CHECK(g.call("NtReadFile", {g.u32(handle), 0, 0, 0, iosb, buf, 8, 0}) == 0 && std::memcmp(g.ram.get() + buf, "progress", 8) == 0);
            CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
            CHECK(g.call("NtCreateFile", {handle, 0xC0100000, held_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
            host::finish_file_work();
            CHECK(fs::file_size(held_file) == 0);
            fs::remove(held_file);
            qilin::saves::held_wait_ms = 2000;
        }
#endif
        // Deleting needs DELETE access: FILE_DELETE_ON_CLOSE without it is
        // refused at the open, FileDispositionInformation on the handle.
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, save_name, iosb, 0, 0x80, 0, 5, 0x1060}) == 0xC0000022);
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, save_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
        const uint32_t kept_file = g.u32(handle);
        CHECK(g.call("NtSetInformationFile", {kept_file, iosb, yes, 1, 13}) == 0xC0000022);
        CHECK(g.call("NtClose", {kept_file}) == 0);
        CHECK(fs::exists(root / "hdd" / "partition1" / "save.dat"));
        {
            // MoveFile (FileRenameInformation), as the game moves a file it
            // has copied to the cache partition into place: the handle keeps
            // the file under its new name; a name taken is refused without
            // ReplaceIfExists and replaced with it; another device, no
            // DELETE access and a short structure are refused.
            const fs::path cache = root / "hdd" / "partition3";
            const auto rename_info = [&](const std::string& to, bool replace_existing) {
                const uint32_t info = g.alloc(16), name = g.object_string(to);
                g.ram[info] = replace_existing ? 1 : 0;
                g.put32(info + 4, 0);
                std::memcpy(g.ram.get() + info + 8, g.ram.get() + name, 8);
                return info;
            };
            const uint32_t temp_name = g.attributes("\\Device\\Harddisk0\\Partition3\\tempcopy.___");
            CHECK(g.call("NtCreateFile", {handle, 0xC0110000, temp_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            const uint32_t moving = g.u32(handle);
            CHECK(g.call("NtWriteFile", {moving, 0, 0, 0, iosb, text, 3, 0}) == 0);
            CHECK(g.call("NtSetInformationFile", {moving, iosb, rename_info("\\Device\\Harddisk0\\Partition3\\moved.bin", false), 15, 10}) ==
                  0xC0000004);
            CHECK(g.call("NtSetInformationFile", {moving, iosb, rename_info("\\Device\\Harddisk0\\Partition1\\moved.bin", false), 16, 10}) ==
                  0xC00000D4);
            CHECK(g.call("NtSetInformationFile", {moving, iosb, rename_info("\\Device\\Harddisk0\\Partition3\\moved.bin", false), 16, 10}) == 0);
            CHECK(g.u32(iosb) == 0 && !fs::exists(cache / "tempcopy.___") && fs::file_size(cache / "moved.bin") == 3);
            CHECK(g.call("NtWriteFile", {moving, 0, 0, 0, iosb, text, 3, 0}) == 0);  // on, at its position
            CHECK(g.call("NtClose", {moving}) == 0);
            host::finish_file_work();
            CHECK(fs::file_size(cache / "moved.bin") == 6);
            CHECK(g.call("NtCreateFile", {handle, 0xC0110000, temp_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            const uint32_t second = g.u32(handle);
            CHECK(g.call("NtSetInformationFile", {second, iosb, rename_info("\\Device\\Harddisk0\\Partition3\\MOVED.BIN", false), 16, 10}) ==
                  0xC0000035);
            CHECK(g.call("NtSetInformationFile", {second, iosb, rename_info("\\Device\\Harddisk0\\Partition3\\moved.bin", true), 16, 10}) == 0);
            CHECK(g.call("NtClose", {second}) == 0);
            CHECK(fs::file_size(cache / "moved.bin") == 0 && !fs::exists(cache / "tempcopy.___"));
            CHECK(g.call("NtOpenFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition3\\moved.bin"), iosb, 0, 0x60}) == 0);
            const uint32_t no_delete = g.u32(handle);
            CHECK(g.call("NtSetInformationFile", {no_delete, iosb, rename_info("\\Device\\Harddisk0\\Partition3\\kept.bin", false), 16, 10}) ==
                  0xC0000022);
            CHECK(g.call("NtClose", {no_delete}) == 0 && fs::exists(cache / "moved.bin"));
        }
#if !defined(_WIN32)
        // A real write failure is never success, and stays one through the
        // flush, another write and the close: /dev/full's ENOSPC is the
        // game's "disk full" (STATUS_DISK_FULL), as kernel_io.cpp reports it.
        if (fs::exists("/dev/full")) {
            fs::create_directories(root / "hdd" / "partition3");
            fs::create_symlink("/dev/full", root / "hdd" / "partition3" / "full", ec);
            CHECK(g.call("NtOpenFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition3\\full"), iosb, 0, 0x60}) == 0);
            const uint32_t full = g.u32(handle);
            CHECK(g.call("NtWriteFile", {full, 0, 0, 0, iosb, text, 1, 0}) == 0xC000007F && g.u32(iosb + 4) == 0);
            CHECK(g.call("NtFlushBuffersFile", {full, iosb}) == 0xC000007F);
            CHECK(g.call("NtWriteFile", {full, 0, 0, 0, iosb, text, 1, 0}) == 0xC000007F);
            CHECK(g.call("NtClose", {full}) == 0xC000007F);
        }
#endif
        g.put32(off, 0);
        g.put32(off + 4, 0);  // later raw-device tests use ordinary offsets

        // Formatting a cache partition: the FATX header empties it and sets
        // its cluster size, which the volume then reports.
        fs::create_directories(root / "hdd" / "partition3" / "old");
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition3"), iosb, 0, 0x18}) == 0);
        const uint32_t raw = g.u32(handle), geo = g.alloc(32);
        CHECK(g.call("NtDeviceIoControlFile", {raw, 0, 0, 0, iosb, 0x74004, 0, 0, geo, 32}) == 0);
        CHECK(g.u32(geo) == 0x80000 && g.u32(geo + 8) == 0x2EE00000 && g.u32(geo + 20) == 3);
        std::memset(g.ram.get() + buf, 0, 0x1000);
        std::memcpy(g.ram.get() + buf, "FATX", 4);
        g.put32(buf + 8, 128);  // SectorsPerCluster: 64 KB clusters
        CHECK(g.call("NtWriteFile", {raw, 0, 0, 0, iosb, buf, 0x1000, off}) == 0);
        CHECK(g.call("NtFsControlFile", {raw, 0, 0, 0, iosb, 0x90020, 0, 0, 0, 0}) == 0 && g.call("NtClose", {raw}) == 0);
        CHECK(!fs::exists(root / "hdd" / "partition3" / "old"));
        CHECK(g.call("NtOpenFile", {handle, 0x80100001, g.attributes("\\Device\\Harddisk0\\Partition3\\"), iosb, 3, 0x21}) == 0);
        CHECK(g.call("NtQueryVolumeInformationFile", {g.u32(handle), iosb, buf, 24, 3}) == 0);
        CHECK(g.call("NtQueryVolumeInformationFile", {g.u32(handle), iosb, buf, 64, 99}) == 0xC0000003);
        CHECK(g.u32(buf) == 0x2EE00000 / 0x10000 && g.u32(buf + 16) == 128 && g.u32(buf + 20) == 512);

        // The configuration area: sectors read back what was written, and zero before.
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\partition0"), iosb, 3, 0x10}) == 0);
        const uint32_t cfg = g.u32(handle);
        g.put32(off, 0x800);
        CHECK(g.call("NtReadFile", {cfg, 0, 0, 0, iosb, buf, 0x200, off}) == 0 && g.u32(buf) == 0);
        g.put32(buf, 0x97315286);
        CHECK(g.call("NtWriteFile", {cfg, 0, 0, 0, iosb, buf, 0x200, off}) == 0);
        g.put32(buf, 0);
        CHECK(g.call("NtReadFile", {cfg, 0, 0, 0, iosb, buf, 0x200, off}) == 0 && g.u32(buf) == 0x97315286);
        CHECK(g.call("NtClose", {cfg}) == 0);
        host::finish_file_work();
        fs::remove_all(root, ec);
    }

    // SHA-1 and HMAC-SHA1 (the kernel's XcSHA*, XcHMAC): FIPS 180 and RFC 2202 vectors.
    {
        auto hex = [](const std::array<uint8_t, 20>& d) {
            std::string s;
            for (uint8_t b : d) s += strf("%02x", b);
            return s;
        };
        host::Sha1 s;
        s.update(reinterpret_cast<const uint8_t*>("abc"), 3);
        CHECK(hex(s.final()) == "a9993e364706816aba3e25717850c26c9cd0d89d");
        host::Sha1 m;  // a million 'a's, in uneven pieces across block boundaries
        const std::string chunk(997, 'a');
        size_t left = 1000000;
        while (left) {
            const size_t n = std::min(left, chunk.size());
            m.update(reinterpret_cast<const uint8_t*>(chunk.data()), n);
            left -= n;
        }
        CHECK(hex(m.final()) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
        const uint8_t key[20] = {0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b,
                                 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b};
        CHECK(hex(host::hmac_sha1(key, 20, reinterpret_cast<const uint8_t*>("Hi "), 3, reinterpret_cast<const uint8_t*>("There"), 5)) ==
              "b617318655057264e28bc0b6fb378c8ef146be00");
        const std::string big(80, '\xaa');  // a key longer than a block is hashed first
        CHECK(hex(host::hmac_sha1(reinterpret_cast<const uint8_t*>(big.data()), 80,
                                  reinterpret_cast<const uint8_t*>("Test Using Larger Than Block-Size Key - Hash Key First"), 54)) ==
              "aa4ae5e15272d00e95705637ce8a3b55ed402112");
    }

    // The MMX helpers WMADEC's lifted code uses: arithmetic shifts (past the
    // width, the sign everywhere), saturating packs, pmaddwd.
    {
        namespace mmx = rt::mmx;
        CHECK(mmx::sar<int16_t>(0x8000'7FFF'FFFE'0004ull, 1) == 0xC000'3FFF'FFFF'0002ull);
        CHECK(mmx::sar<int16_t>(0x8000'7FFF'0001'F000ull, 15) == 0xFFFF'0000'0000'FFFFull);
        CHECK(mmx::sar<int16_t>(0x8000'7FFF'0001'F000ull, 40) == 0xFFFF'0000'0000'FFFFull);
        CHECK(mmx::sar<int32_t>(0x8000'0000'0000'0010ull, 4) == 0xF800'0000'0000'0001ull);
        CHECK(mmx::packssdw(0xFFFF'8000'0001'0000ull, 0x0000'0005'FFFF'FFFFull) == 0x0005'FFFF'8000'7FFFull);
        CHECK(mmx::packuswb(0x0100'FFFF'007F'0080ull, 0) == 0x00000000'FF00'7F80ull);
        CHECK(mmx::pmaddwd(0x0002'0003'FFFF'0004ull, 0x0005'0006'0007'0008ull) == (uint64_t(2 * 5 + 3 * 6) << 32 | uint32_t(-7 + 32)));
        CHECK(mmx::add<uint32_t>(0xFFFF'FFFF'0000'0001ull, 0x0000'0001'0000'0001ull) == 0x0000'0000'0000'0002ull);
        // pmaddwd: 0x8000 x 0x8000 twice is 0x80000000 (the sum wraps, as the CPU's), with no signed overflow on the host.
        CHECK(mmx::scalar::pmaddwd(0x8000'8000'8000'8000ull, 0x8000'8000'8000'8000ull) == 0x8000'0000'8000'0000ull);
        CHECK(mmx::pmaddwd(0x8000'8000'8000'8000ull, 0x8000'8000'8000'8000ull) == 0x8000'0000'8000'0000ull);
        // Each operation's host vector instruction against its definition:
        // the edges of every lane (the saturations, the signs) and 200,000
        // random pairs, with every shift count there is.
        {
            uint64_t x = 0x9E3779B97F4A7C15ull;
            auto next = [&] { return x ^= x << 13, x ^= x >> 7, x ^= x << 17; };
            static const uint16_t edges[] = {0, 1, 2, 0x7F, 0x80, 0xFF, 0x100, 0x7FFE, 0x7FFF, 0x8000, 0x8001, 0xFF7F, 0xFF80, 0xFFFE, 0xFFFF};
            auto same = [&](uint64_t a, uint64_t b) {
                namespace s = mmx::scalar;
                bool ok = mmx::paddw(a, b) == s::paddw(a, b) && mmx::paddsw(a, b) == s::paddsw(a, b) && mmx::psubusw(a, b) == s::psubusw(a, b) &&
                          mmx::psubsw(a, b) == s::psubsw(a, b) && mmx::pmullw(a, b) == s::pmullw(a, b) && mmx::pmulhw(a, b) == s::pmulhw(a, b) &&
                          mmx::pmaddwd(a, b) == s::pmaddwd(a, b) && mmx::packssdw(a, b) == s::packssdw(a, b) &&
                          mmx::packsswb(a, b) == s::packsswb(a, b) && mmx::packuswb(a, b) == s::packuswb(a, b) &&
                          mmx::pmulhuw(a, b) == s::pmulhuw(a, b);
                ok = ok && mmx::add<uint8_t>(a, b) == s::add<uint8_t>(a, b) && mmx::add<uint16_t>(a, b) == s::add<uint16_t>(a, b) &&
                     mmx::add<uint32_t>(a, b) == s::add<uint32_t>(a, b) && mmx::add<uint64_t>(a, b) == s::add<uint64_t>(a, b) &&
                     mmx::sub<uint8_t>(a, b) == s::sub<uint8_t>(a, b) && mmx::sub<uint16_t>(a, b) == s::sub<uint16_t>(a, b) &&
                     mmx::sub<uint32_t>(a, b) == s::sub<uint32_t>(a, b) && mmx::sub<uint64_t>(a, b) == s::sub<uint64_t>(a, b);
                // The operations this game's code has beyond GBTGhoulies': compares, averages, minimum and maximum, saturating bytes.
                ok = ok && mmx::cmpeq<uint8_t>(a, b) == s::cmpeq<uint8_t>(a, b) && mmx::cmpeq<uint16_t>(a, b) == s::cmpeq<uint16_t>(a, b) &&
                     mmx::cmpeq<uint32_t>(a, b) == s::cmpeq<uint32_t>(a, b) && mmx::cmpgt<int8_t>(a, b) == s::cmpgt<int8_t>(a, b) &&
                     mmx::cmpgt<int16_t>(a, b) == s::cmpgt<int16_t>(a, b) && mmx::cmpgt<int32_t>(a, b) == s::cmpgt<int32_t>(a, b) &&
                     mmx::avg<uint8_t>(a, b) == s::avg<uint8_t>(a, b) && mmx::avg<uint16_t>(a, b) == s::avg<uint16_t>(a, b) &&
                     mmx::min<uint8_t>(a, b) == s::min<uint8_t>(a, b) && mmx::max<uint8_t>(a, b) == s::max<uint8_t>(a, b) &&
                     mmx::min<int16_t>(a, b) == s::min<int16_t>(a, b) && mmx::max<int16_t>(a, b) == s::max<int16_t>(a, b);
                ok = ok && mmx::addsat<uint8_t>(a, b) == s::addsat<uint8_t>(a, b) && mmx::addsat<uint16_t>(a, b) == s::addsat<uint16_t>(a, b) &&
                     mmx::addsat<int8_t>(a, b) == s::addsat<int8_t>(a, b) && mmx::addsat<int16_t>(a, b) == s::addsat<int16_t>(a, b) &&
                     mmx::subsat<uint8_t>(a, b) == s::subsat<uint8_t>(a, b) && mmx::subsat<uint16_t>(a, b) == s::subsat<uint16_t>(a, b) &&
                     mmx::subsat<int8_t>(a, b) == s::subsat<int8_t>(a, b) && mmx::subsat<int16_t>(a, b) == s::subsat<int16_t>(a, b);
                for (const bool high : {false, true})
                    ok = ok && mmx::unpack<uint8_t>(a, b, high) == s::unpack<uint8_t>(a, b, high) &&
                         mmx::unpack<uint16_t>(a, b, high) == s::unpack<uint16_t>(a, b, high) &&
                         mmx::unpack<uint32_t>(a, b, high) == s::unpack<uint32_t>(a, b, high);
                return ok;
            };
            auto shifts = [&](uint64_t a, uint64_t n) {
                namespace s = mmx::scalar;
                return mmx::shl<uint16_t>(a, n) == s::shl<uint16_t>(a, n) && mmx::shl<uint32_t>(a, n) == s::shl<uint32_t>(a, n) &&
                       mmx::shl<uint64_t>(a, n) == s::shl<uint64_t>(a, n) && mmx::shr<uint16_t>(a, n) == s::shr<uint16_t>(a, n) &&
                       mmx::shr<uint32_t>(a, n) == s::shr<uint32_t>(a, n) && mmx::shr<uint64_t>(a, n) == s::shr<uint64_t>(a, n) &&
                       mmx::sar<int16_t>(a, n) == s::sar<int16_t>(a, n) && mmx::sar<int32_t>(a, n) == s::sar<int32_t>(a, n);
            };
            bool pairs = true, counts = true;
            for (const uint16_t e1 : edges)
                for (const uint16_t e2 : edges) {
                    const uint64_t a = uint64_t(e1) * 0x0001'0001'0001'0001ull, b = uint64_t(e2) | uint64_t(e2) << 16 | uint64_t(e1) << 32 | uint64_t(e2) << 48;
                    pairs = pairs && same(a, b) && same(b, a);
                }
            for (int k = 0; k < 200000; ++k) {
                const uint64_t a = next(), b = next();
                pairs = pairs && same(a, b);
                counts = counts && shifts(a, uint64_t(k) % 70) && shifts(b, k % 1000 == 0 ? next() : uint64_t(k) % 33);
            }
            CHECK(pairs);
            CHECK(counts);
        }
    }

    // The save signatures' hashes (XcSHAInit/Update/Final, XcHMAC), read in
    // place from guest memory: FIPS 180's "abc" and a two-block message fed
    // in uneven pieces, RFC 2202's HMAC-SHA1 case 2 with its data split in
    // XcHMAC's two parts. And RtlCompareMemoryUlong's whole-ULONG count.
    {
        host::register_kernel();
        Guest g;
        auto hex = [&](uint32_t at, uint32_t n) {
            std::string out;
            for (uint32_t k = 0; k < n; ++k) out += strf("%02x", unsigned(g.ram[at + k]));
            return out;
        };
        const uint32_t ctx = g.alloc(116), digest = g.alloc(20);
        const std::string abc = "abc";
        const uint32_t abc_at = g.bytes(abc.data(), uint32_t(abc.size()));
        g.call("XcSHAInit", {ctx});
        g.call("XcSHAUpdate", {ctx, abc_at, 3});
        g.call("XcSHAUpdate", {ctx, 0, 0});  // nothing, at no address: no change
        g.call("XcSHAFinal", {ctx, digest});
        CHECK(hex(digest, 20) == "a9993e364706816aba3e25717850c26c9cd0d89d");
        const std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        const uint32_t two_at = g.bytes(two.data(), uint32_t(two.size()));
        g.call("XcSHAInit", {ctx});
        g.call("XcSHAUpdate", {ctx, two_at, 5});
        g.call("XcSHAUpdate", {ctx, two_at + 5, 50});
        g.call("XcSHAUpdate", {ctx, two_at + 55, uint32_t(two.size()) - 55});
        g.call("XcSHAFinal", {ctx, digest});
        CHECK(hex(digest, 20) == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
        const std::string key = "Jefe", data = "what do ya want for nothing?";
        const uint32_t key_at = g.bytes(key.data(), 4), data_at = g.bytes(data.data(), uint32_t(data.size()));
        g.call("XcHMAC", {key_at, 4, data_at, 10, data_at + 10, uint32_t(data.size()) - 10, digest});
        CHECK(hex(digest, 20) == "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
        const uint32_t words = g.alloc(16);
        for (uint32_t k = 0; k < 3; ++k) g.put32(words + 4 * k, 0xA5A5A5A5u);
        g.put32(words + 12, 0);
        CHECK(g.call("RtlCompareMemoryUlong", {words, 16, 0xA5A5A5A5u}) == 12);
        CHECK(g.call("RtlCompareMemoryUlong", {words, 11, 0xA5A5A5A5u}) == 8);  // whole ULONGs only
        CHECK(g.call("RtlCompareMemoryUlong", {words, 16, 0}) == 0);
    }

    // Times and their fields (RtlTimeToTimeFields, RtlTimeFieldsToTime).
    {
        host::register_kernel();
        Guest g;
        // The drive's queue of requests, as CancelIo walks it: empty, so its head points at itself.
        const uint32_t channel = g.alloc(256), queue = channel + 0x28;
        host::init_kernel_data(g.c, 357, channel);
        CHECK(g.u32(queue) == queue && g.u32(queue + 4) == queue);
        // The game's own failed checks: the stop names the caller and what the game printed last.
        CHECK(host::failed_check_text(0x14FF9F) == "the game stopped itself at a failed check (DbgBreakPoint, called from 0014FF9F)");
        host::note_guest_message("out of memory: 1234 bytes");
        host::note_guest_message("");
        CHECK(host::failed_check_text(0x14FF9F).ends_with("; its last message: out of memory: 1234 bytes"));
        // DbgPrint: the message put together, the arguments left for the caller to take off (cdecl), and success; a
        // string that isn't there is no fault.
        {
            const auto print = [&](std::initializer_list<uint32_t> args) {
                const uint32_t at = 0xF0000 - 4 * uint32_t(args.size() + 1);
                g.c.esp = at;
                g.put32(at, 0x5555);
                uint32_t k = 4;
                for (const uint32_t a : args) g.put32(at + (k += 4) - 4, a);
                const std::string text = host::debug_print_text(g.c);
                g.c.eax = 0x1234;
                rt::call_unlifted(g.c, host::kernel_addr(8));
                CHECK(g.c.eax == 0 && g.c.ret_to == 0x5555 && g.c.esp == at + 4);
                return text;
            };
            const auto text = [&](const std::string& s) { return g.bytes(s.c_str(), uint32_t(s.size() + 1)); };
            CHECK(print({text("hello\n")}) == "hello\n");
            CHECK(print({text("%s: %d of %u, %04x %c 100%%\n"), text("pool"), uint32_t(-3), 7, 0xAB, 'z'}) == "pool: -3 of 7, ab z 100%\n");
            CHECK(print({text("a %f b %d"), 1, 2, 3}) == "a %f b %d");
            CHECK(print({0}).empty() && print({0x7FFE1230}).empty() && print({0xFFFFFFFC}).empty());
            CHECK(print({text("[%s] [%s]"), 0x7FFE1230, 0}) == "[] [(null)]");
            CHECK(print({text("%")}) == "%");
            print({text("a check failed\n")});
            CHECK(host::failed_check_text(0x14FF9F).ends_with("; its last message: a check failed"));
            for (int k = 0; k < 40; ++k) print({text("again")});
        }
        const uint32_t time = g.alloc(8), fields = g.alloc(16), back = g.alloc(8);
        auto put64 = [&](uint32_t a, uint64_t value) { std::memcpy(g.ram.get() + a, &value, 8); };
        auto get64 = [&](uint32_t a) { uint64_t value; std::memcpy(&value, g.ram.get() + a, 8); return value; };
        auto field = [&](uint32_t k) { uint16_t value; std::memcpy(&value, g.ram.get() + fields + 2 * k, 2); return unsigned(value); };
        auto is = [&](unsigned y, unsigned mo, unsigned d, unsigned h, unsigned mi, unsigned s, unsigned ms, unsigned wd) {
            return field(0) == y && field(1) == mo && field(2) == d && field(3) == h && field(4) == mi && field(5) == s && field(6) == ms && field(7) == wd;
        };
        put64(time, 0);
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(1601, 1, 1, 0, 0, 0, 0, 1));  // a Monday
        put64(time, ~uint64_t(0));  // before 1601 (an unset FILETIME): the earliest, not a stop
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(1601, 1, 1, 0, 0, 0, 0, 1));
        put64(time, 116444736000000000ull);    // the Unix epoch
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(1970, 1, 1, 0, 0, 0, 0, 4));  // a Thursday
        put64(time, 116444736000000000ull + 951782399ull * 10000000ull + 9990000ull);  // 2000-02-28 23:59:59.999
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(2000, 2, 28, 23, 59, 59, 999, 1));
        CHECK((g.call("RtlTimeFieldsToTime", {fields, back}) & 0xFF) == 1 && get64(back) == get64(time));
        put64(time, get64(time) + 10000);  // a millisecond later: the leap day of a year divisible by 400
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(2000, 2, 29, 0, 0, 0, 0, 2));
        CHECK((g.call("RtlTimeFieldsToTime", {fields, back}) & 0xFF) == 1 && get64(back) == get64(time));
        put64(time, 116444736000000000ull + 1064594583ull * 10000000ull);  // 2003-09-26 16:43:03, a Friday
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(2003, 9, 26, 16, 43, 3, 0, 5));
        // Not a date: 1900 had no 29 February; month 13.
        const uint16_t bad1[8] = {1900, 2, 29, 0, 0, 0, 0, 0}, bad2[8] = {2003, 13, 1, 0, 0, 0, 0, 0};
        put64(back, 0x1234);
        std::memcpy(g.ram.get() + fields, bad1, 16);
        CHECK((g.call("RtlTimeFieldsToTime", {fields, back}) & 0xFF) == 0 && get64(back) == 0x1234);
        std::memcpy(g.ram.get() + fields, bad2, 16);
        CHECK((g.call("RtlTimeFieldsToTime", {fields, back}) & 0xFF) == 0);
    }

    // The whole user section of the settings (XC_MAX_OS) agrees with the
    // single settings it holds: language, video, the parental controls, the
    // misc flags and the DVD region.
    {
        host::register_kernel();
        Guest g;
        const uint32_t type = g.alloc(4), section = g.alloc(0x60), one = g.alloc(4), length = g.alloc(4);
        std::memset(g.ram.get() + section, 0xCC, 0x60);
        CHECK(g.call("ExQueryNonVolatileSetting", {0xFF, type, section, 0x60, length}) == 0);
        CHECK(g.u32(type) == 3 && g.u32(length) == 0x60);
        const std::pair<uint32_t, uint32_t> fields[] = {{0x007, 0x30}, {0x008, 0x34}, {0x00A, 0x3C}, {0x00B, 0x40},
                                                        {0x00C, 0x44}, {0x011, 0x58}, {0x012, 0x5C}};
        for (const auto& [index, offset] : fields) {
            CHECK(g.call("ExQueryNonVolatileSetting", {index, type, one, 4, length}) == 0);
            CHECK(g.u32(section + offset) == g.u32(one));
        }
        CHECK(g.u32(section + 0x5C) == 1);  // DVD region 1, as the single setting says
    }

    // Virtual time (last: it can't be switched off): still until the guest
    // moves it, by work and by jumps, never back; the system time from
    // 2001-11-15 (100 ns since 1601); rdtsc's reads cost a little each.
    // A real DirectSound mixer starts on another thread and must be joined
    // before its guest RAM goes away. Shutdown finalises the capture, twice safely.
    {
        const auto wav_path = std::filesystem::temp_directory_path() / (std::to_string(std::random_device{}()) + "-wildhorse-mixer.wav");
        Guest guest;
        guest.ram = std::make_unique<uint8_t[]>(16 * 1024 * 1024);
        guest.c.mem = guest.ram.get(); guest.c.mem_size = 16 * 1024 * 1024;
        host::vm().init(guest.ram.get(), 0x10000, 0x80000);
        host::register_dsound(qilin::utf8_path(wav_path), nullptr);
        const auto* create = host::xdk_symbol("DirectSoundCreate");
        CHECK(create != nullptr);
        if (create) {
            const uint32_t device_out = guest.alloc(4);
            CHECK(guest.call_xdk("DirectSoundCreate", {0, device_out, 0}) == 0);
            const uint32_t device = guest.u32(device_out);
            const uint32_t desc = guest.alloc(24), format = guest.alloc(18), result = guest.alloc(4);

            guest.put32(format, 1 | (1u << 16));  // PCM, mono
            guest.put32(format + 4, 22050); guest.put32(format + 8, 22050);
            guest.put32(format + 12, 1 | (8u << 16));  // 8-bit, one byte per frame
            guest.put32(desc, 24); guest.put32(desc + 12, format);
            for (const uint32_t bytes : {1u, 2u, 3u, 5u, 6u, 7u, 4099u}) {
                guest.put32(desc + 8, bytes);
                uint32_t owned = 0;
                const auto reserved = host::vm().reserved_bytes();
                uint64_t after_first = 0;
                for (int reuse = 0; reuse < 2; ++reuse) {
                    std::vector<uint32_t> previous;
                    for (uint32_t at = 0x10000; at < 0x80000; at += 0x1000)
                        if (host::vm().region_size(at)) previous.push_back(at);
                    CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
                    const uint32_t handle = guest.u32(result);
                    uint32_t data = owned;
                    if (!reuse) {
                        unsigned added = 0;
                        for (uint32_t at = 0x10000; at < 0x80000; at += 0x1000)
                            if (host::vm().region_size(at) && std::find(previous.begin(), previous.end(), at) == previous.end()) { data = at; ++added; }
                        CHECK(added == 1);
                        owned = data; after_first = host::vm().reserved_bytes();
                    } else CHECK(host::vm().reserved_bytes() == after_first);
                    CHECK(data >= 0x10000 && uint64_t(data) + bytes <= 0x80000 && after_first >= reserved);
                    CHECK(std::all_of(guest.ram.get() + data, guest.ram.get() + data + bytes, [](uint8_t b) { return b == 0; }));
                    std::memset(guest.ram.get() + data, 0xA5, bytes);
                    CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {handle}) == 0);
                }
            }
            {
                // A playing buffer's notifications aren't changed: the
                // original's DSERR_INVALIDCALL, not a stop. A pitch past the
                // mixer's range reads back at its end, not wrapped.
                guest.put32(desc + 8, 4096);
                CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
                const uint32_t handle = guest.u32(result), props = guest.alloc(0x5C);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Play", {handle, 0, 0, 1}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetNotificationPositions", {handle, 0, 0}) == 0x88780032);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Stop", {handle}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetNotificationPositions", {handle, 0, 0}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetPitch", {handle, 40000}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_GetVoiceProperties", {handle, props}) == 0);
                CHECK(guest.u32(props + 0x44) == 32767);
                // On the default bins (none given), SetMixBinVolumes turns the front left and right down.
                const uint32_t volumes = guest.alloc(8), pairs = guest.alloc(16);
                guest.put32(volumes, 2);
                guest.put32(volumes + 4, pairs);
                guest.put32(pairs, 0); guest.put32(pairs + 4, uint32_t(-600));
                guest.put32(pairs + 8, 1); guest.put32(pairs + 12, uint32_t(-1200));
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetMixBinVolumes_8", {handle, volumes}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_GetVoiceProperties", {handle, props}) == 0);
                CHECK(guest.u32(props) == 2 && guest.u32(props + 4) == 0 && int32_t(guest.u32(props + 8)) < -500 &&
                      guest.u32(props + 12) == 1 && int32_t(guest.u32(props + 16)) < -1100);
                // DSBPLAY_FROMSTART on a playing buffer goes back to its play
                // region's start, not to the buffer's first byte.
                const uint32_t cursors = guest.alloc(8);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetPlayRegion", {handle, 2048, 0}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Play", {handle, 0, 0, 1}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Play", {handle, 0, 0, 3}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_GetCurrentPosition", {handle, cursors, cursors + 4}) == 0);
                CHECK(guest.u32(cursors) >= 2048 && guest.u32(cursors) < 4096);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Stop", {handle}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {handle}) == 0);
            }
            {
                // SetBufferData inside the buffer's own block (a Lock
                // pointer) keeps the block: the next buffer of that size
                // gets other memory, and the first's samples stay.
                guest.put32(desc + 8, 8192);
                CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
                const uint32_t first = guest.u32(result), locked = guest.alloc(16);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Lock", {first, 0, 0, locked, locked + 4, locked + 8, locked + 12, 2}) == 0);
                const uint32_t own = guest.u32(locked);
                CHECK(own != 0);
                std::memset(guest.ram.get() + own, 0x5A, 8192);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetBufferData", {first, own + 4096, 4096}) == 0);
                CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
                const uint32_t second = guest.u32(result);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Lock", {second, 0, 0, locked, locked + 4, locked + 8, locked + 12, 2}) == 0);
                CHECK(guest.u32(locked) != own && guest.ram[own + 4096] == 0x5A);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {second}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {first}) == 0);
            }
            {
                // Notifications fire only where the cursor went: stopped at a
                // play region's end (1000), not past it (3000); round a loop
                // of 1000..2000, not outside it (500, 3500).
                CHECK(host::notification_passed(900, 800, 1000, 0, 4000) && !host::notification_passed(3000, 800, 1000, 0, 4000));
                CHECK(host::notification_passed(1950, 1900, 1100, 1000, 2000) && host::notification_passed(1050, 1900, 1100, 1000, 2000));
                CHECK(!host::notification_passed(500, 1900, 1100, 1000, 2000) && !host::notification_passed(3500, 1900, 1100, 1000, 2000));
                CHECK(host::notification_passed(3900, 3800, 100, 0, 4000) && host::notification_passed(50, 3800, 100, 0, 4000));
            }
            {
                // A stream the game let go of at a raised IRQL is kept until its flushed packet can be reported. The
                // submix it fed is released meanwhile: the stream lets go of it (that stopped the game).
                const uint32_t kpcr = guest.alloc(0x100), stream_desc = guest.alloc(24), packet = guest.alloc(24), status = guest.alloc(4);
                guest.c.fs_base = kpcr;
                guest.put32(desc + 4, 0x2000); guest.put32(desc + 8, 0);  // DSBCAPS_MIXIN
                CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
                const uint32_t submix = guest.u32(result);
                guest.put32(stream_desc + 4, 2); guest.put32(stream_desc + 8, format);
                CHECK(guest.call_xdk("IDirectSound_CreateSoundStream", {device, stream_desc, result, 0}) == 0);
                const uint32_t stream = guest.u32(result);
                CHECK(guest.call_xdk("CDirectSoundStream_SetOutputBuffer", {stream, submix}) == 0);
                guest.put32(packet, guest.alloc(22050)); guest.put32(packet + 4, 22050); guest.put32(packet + 12, status);
                CHECK(guest.call_xdk("CDirectSoundStream_Process", {stream, packet, 0}) == 0);
                const uint32_t pending = guest.u32(status);
                guest.ram[kpcr + 0x24] = 2;  // DISPATCH_LEVEL: nothing is reported
                CHECK(guest.call_xdk("CDirectSoundStream_Release", {stream}) == 0);
                CHECK(guest.u32(status) == pending);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {submix}) == 0);
                guest.ram[kpcr + 0x24] = 0;
                host::pump_audio(guest.c);
                guest.call_xdk("DirectSoundDoWork", {});
                CHECK(guest.u32(status) != pending);
                guest.put32(desc + 4, 0);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            host::pump_audio(guest.c);
        }
        host::shutdown_dsound(); host::shutdown_dsound();
        CHECK(std::filesystem::file_size(wav_path) > 44);
        std::ifstream wave(wav_path, std::ios::binary);
        char riff[4]{}; wave.read(riff, 4);
        CHECK(std::memcmp(riff, "RIFF", 4) == 0);
        wave.close();
        std::filesystem::remove(wav_path);
    }

    // Another run in the same process has a device of its own, which plays from
    // its own guest's memory: it went on with the last one's, freed by then,
    // and would fall wherever the new guest's isn't given the same place.
    {
        Guest last, guest;  // (both there, so at two places)
        for (Guest* g : {&last, &guest}) {
            g->ram = std::make_unique<uint8_t[]>(16 * 1024 * 1024);
            g->c.mem = g->ram.get(); g->c.mem_size = 16 * 1024 * 1024;
        }
        const auto run = [&](Guest& g, uint8_t high, uint8_t low, const std::filesystem::path& wav) {
            host::vm().init(g.ram.get(), 0x10000, 0x80000);
            host::register_dsound(qilin::utf8_path(wav), nullptr);
            const uint32_t desc = g.alloc(24), format = g.alloc(18), result = g.alloc(4), samples = g.alloc(4096);
            for (uint32_t i = 0; i < 4096; ++i) g.ram[samples + i] = i & 32 ? high : low;
            g.put32(format, 1 | (1u << 16));  // PCM, mono, 8-bit
            g.put32(format + 4, 22050), g.put32(format + 8, 22050), g.put32(format + 12, 1 | (8u << 16));
            g.put32(desc, 24), g.put32(desc + 12, format);
            CHECK(g.call_xdk("DirectSoundCreate", {0, result, 0}) == 0);
            const uint32_t device = g.u32(result);
            CHECK(g.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
            const uint32_t sound = g.u32(result);
            CHECK(g.call_xdk("IDirectSoundBuffer_SetBufferData", {sound, samples, 4096}) == 0);
            CHECK(g.call_xdk("IDirectSoundBuffer_Play", {sound, 0, 0, 1}) == 0);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            host::pump_audio(g.c);
            CHECK(g.call_xdk("IDirectSound_Release", {device}) == 0);  // (its one reference)
            host::shutdown_dsound();
            host::pump_audio(g.c);  // nothing more is mixed
            if (&g == &guest) {
                // ... and the clock XACT reads goes on: the mix standing still
                // was taken for a program that had, and the clock held back.
                const uint32_t clock = rt::mmio_read32(0xFE80200C, 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(1300));
                CHECK(rt::mmio_read32(0xFE80200C, 0) - clock >= 1299 * 48);
            }
            std::ifstream in(wav, std::ios::binary);
            in.seekg(44);
            int loudest = 0;
            for (int16_t sample; in.read(reinterpret_cast<char*>(&sample), sizeof sample);) loudest = std::max(loudest, std::abs(int(sample)));
            in.close();
            std::error_code gone;
            CHECK(std::filesystem::remove(wav, gone));  // (each run has its capture)
            return loudest;
        };
        const auto folder = std::filesystem::temp_directory_path();
        const std::string own = std::to_string(std::random_device{}());
        CHECK(run(last, 0x80, 0x80, folder / (own + "-last-run.wav")) == 0);
        CHECK(run(guest, 0xC0, 0x40, folder / (own + "-this-run.wav")) > 1000);
        CHECK(run(last, 0x80, 0x80, folder / (own + "-next-run.wav")) == 0);  // (it began with the one before's last 1.5 ms, which the limiter held)
    }

    {
        host::clock::use_virtual();
        const auto t0 = host::clock::now();
        CHECK(host::clock::is_virtual() && host::clock::now() == t0);
        host::clock::spend(std::chrono::microseconds(3));
        CHECK(host::clock::now() - t0 == std::chrono::microseconds(3));
        host::clock::advance_to(t0 + std::chrono::milliseconds(10));
        host::clock::advance_to(t0 + std::chrono::milliseconds(5));  // no going back
        CHECK(host::clock::now() - t0 == std::chrono::milliseconds(10));
        CHECK(host::clock::system_time() == 126502560000000000LL + 10 * 10000);
        const uint64_t a = rt::rdtsc(0), b = rt::rdtsc(0);
        CHECK(b > a && b - a < 1000);  // 20 ns of work at 733 MHz: about 15 ticks
    }

#if defined(_WIN32)
    // The game's own failed check (DbgBreakPoint) stops the run with its caller and its last message.
    {
        std::string text;
        FILE* const child = _popen(("\"\"" + std::string(argv[0]) + "\" --failed-check 2>&1\"").c_str(), "r");
        CHECK(child != nullptr);
        char buf[256];
        while (child && std::fgets(buf, sizeof buf, child)) text += buf;
        const int status = child ? _pclose(child) : -1;
        const bool said = text.find("called from 00005555); its last message: a check failed") != std::string::npos;
        if (status != 3 || !said) std::printf("a failed check ended with %d and said: %s\n", status, text.c_str());
        CHECK(status == 3 && said);
    }
#endif
#if !defined(_WIN32)
    // A stop over a failed driver (the renderer's notify_stop) stops the
    // controllers' motors as rt::trap does, and only the first of the two.
    {
        int out[2];
        CHECK(pipe(out) == 0);
        const pid_t child = fork();
        if (child == 0) {
            dup2(out[1], 2);
            host::at_stop([] { std::fputs("motors stopped\n", stderr); });
            qilin::notify_stop("the driver failed");
            std::fputs("then ", stderr);
            rt::trap(0x1234, "a test's stop");
        }
        close(out[1]);
        std::string text;
        char buf[256];
        for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;) text.append(buf, size_t(n));
        close(out[0]);
        int status = 0;
        waitpid(child, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3);
        const size_t motors = text.find("motors stopped"), then = text.find("then ");
        CHECK(motors != std::string::npos && then != std::string::npos && motors < then);
        CHECK(text.find("motors stopped", then) == std::string::npos);
        CHECK(text.find("stopped at 00001234: a test's stop") != std::string::npos);
    }
    // The game's own failed check (DbgBreakPoint) stops the run with its caller and its last message.
    {
        int out[2];
        CHECK(pipe(out) == 0);
        const pid_t child = fork();
        if (child == 0) {
            dup2(out[1], 2);
            Guest g;
            host::note_guest_message("a check failed");
            g.call("DbgBreakPoint", {});
            std::_Exit(0);
        }
        close(out[1]);
        std::string text;
        char buf[256];
        for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;) text.append(buf, size_t(n));
        close(out[0]);
        int status = 0;
        waitpid(child, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3);
        CHECK(text.find("called from 00005555); its last message: a check failed") != std::string::npos);
    }
    // An access to guest memory that isn't mapped stops the runtime, naming
    // the guest address (guest_ram.cpp's fault handler), in a child process.
    {
        int out[2];
        CHECK(pipe(out) == 0);
        const pid_t child = fork();
        if (child == 0) {
            dup2(out[1], 2);
            std::string why;
            uint8_t* base = host::map_guest_ram(0x100000, &why);
            if (!base) std::_Exit(10);
            base[0x1234] = 1;                                  // RAM: fine
            volatile uint8_t* past = base + 0x7FFE1230u;       // the virtual memory, not committed
            *past = 1;
            std::_Exit(11);                                    // not reached
        }
        close(out[1]);
        std::string text;
        char buf[256];
        for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;) text.append(buf, size_t(n));
        close(out[0]);
        int status = 0;
        waitpid(child, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3);
        CHECK(text.find("guest memory access at 7FFE1230") != std::string::npos);
    }
    // A write to read-only data (protect_guest_pages: the XBE's read-only
    // sections) stops the runtime, naming the address as read-only data;
    // reading there is fine.
    {
        int out[2];
        CHECK(pipe(out) == 0);
        const pid_t child = fork();
        if (child == 0) {
            dup2(out[1], 2);
            std::string why;
            uint8_t* base = host::map_guest_ram(0x100000, &why);
            if (!base) std::_Exit(10);
            base[0x20010] = 7;
            if (!host::protect_guest_pages(0x1F800, 0x22000, &why)) std::_Exit(12);  // whole host pages only
            base[0x1F900] = 1;                                 // the partial page before stays writable
            if (base[0x20010] != 7) std::_Exit(13);            // reads still work
            volatile uint8_t* ro = base + 0x20010u;
            *ro = 1;
            std::_Exit(11);                                    // not reached
        }
        close(out[1]);
        std::string text;
        char buf[256];
        for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;) text.append(buf, size_t(n));
        close(out[0]);
        int status = 0;
        waitpid(child, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3);
        CHECK(text.find("wrote to read-only data at 00020010") != std::string::npos);
    }
    // A wrapped register + displacement that faults (here a write to a
    // read-only page in RAM's first 64 KB, protected in the wrap view too)
    // names the wrapped address and says it wrapped.
    {
        int out[2];
        CHECK(pipe(out) == 0);
        const pid_t child = fork();
        if (child == 0) {
            dup2(out[1], 2);
            std::string why;
            uint8_t* base = host::map_guest_ram(0x100000, &why);
            if (!base || !host::protect_guest_pages(0, 0x10000, &why)) std::_Exit(10);
            volatile uint8_t* wrapped = base + (uint64_t(1) << 32) + 0x1010;
            *wrapped = 1;
            std::_Exit(11);                                    // not reached
        }
        close(out[1]);
        std::string text;
        char buf[256];
        for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;) text.append(buf, size_t(n));
        close(out[0]);
        int status = 0;
        waitpid(child, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3);
        CHECK(text.find("guest memory access at 00001010 (register + displacement past 4 GB") != std::string::npos);
    }
#endif

    // Texture packs (texture_packs.hpp): names both ways, the hash a file
    // format (fixed values), the mip chain, and a dump read back as a
    // replacement through the worker.
    {
        CHECK(host::pack_name(64, 32, 0x0123456789abcdefull) == "64x32_0123456789abcdef.png");
        uint32_t w = 0, h = 0;
        uint64_t hash = 0;
        CHECK(host::pack_hash("64x32_0123456789ABCDEF.PNG", w, h, hash) && w == 64 && h == 32 && hash == 0x0123456789abcdefull);
        CHECK(!host::pack_hash("64x32_0123456789abcde.png", w, h, hash) && !host::pack_hash("64x32_0123456789abcdef.bmp", w, h, hash) &&
              !host::pack_hash("frame_00001.png", w, h, hash));
        uint8_t bytes[40];
        for (uint8_t i = 0; i < 40; ++i) bytes[i] = uint8_t(i + 1);
        // Names already in packs depend on these values: they must never change.
        CHECK(host::pack_bytes_hash(bytes, sizeof bytes) == 0x4d63b54a1debcf63ull);
        const uint64_t key = host::pack_key(host::pack_bytes_hash(bytes, sizeof bytes), 0x00062129, 0, 0);
        CHECK(key == 0x63fdebc7a435d53dull);
        CHECK(key != host::pack_key(host::pack_bytes_hash(bytes, sizeof bytes), 0x00062128, 0, 0));
        CHECK(key != host::pack_key(host::pack_bytes_hash(bytes, sizeof bytes), 0x00062129, 1, 0));
        CHECK(key != host::pack_key(host::pack_bytes_hash(bytes, sizeof bytes), 0x00062129, 0, 1));
        CHECK(host::pack_bytes_hash(bytes, sizeof bytes) != host::pack_bytes_hash(bytes, sizeof bytes - 1));
        std::vector<uint32_t> px = {0x000000FFu, 0x0000FF00u, 0x00FF0000u, 0xFF000000u, 0, 0, 0, 0};  // 4x2
        host::mip_chain(px, 4, 2, 3);
        CHECK(px.size() == 8 + 2 + 1);
        CHECK(px[8] == 0x00004040u && px[9] == 0x40400000u && px[10] == 0x20202020u);

        const std::filesystem::path dir = (std::filesystem::temp_directory_path() / "qilin_texture_packs_test").concat("-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        const std::string name = host::pack_name(4, 2, key);
        // A picture 6x3: every level down to one pixel too. (It had the largest alone, and glittered.)
        {
            std::filesystem::create_directories(dir);
            const std::string odd = host::pack_name(4, 4, 5);
            host::TexturePacks packs;
            packs.configure({}, dir);
            (void)packs.update();
            packs.dump(odd, 6, 3, std::vector<uint32_t>(18, 0xFF336699u));
            packs.wait_idle();
            packs.configure(dir, {});
            CHECK(packs.update() && !packs.replacement(odd, true));
            packs.wait_idle();
            (void)packs.update();  // (the folder's index)
            CHECK(!packs.replacement(odd, true));  // asked for
            packs.wait_idle();
            (void)packs.update();
            const host::PackImage* p = packs.replacement(odd, true);
            CHECK(p && p->width == 6 && p->levels == 3 && p->pixels == std::vector<uint32_t>(18 + 3 + 1, 0xFF336699u));
        }
        std::filesystem::remove_all(dir, ec);
        {
            host::TexturePacks packs;
            CHECK(!packs.update() && !packs.active());
            packs.configure({}, dir / "dump");
            CHECK(packs.update() && packs.active() && packs.dumping() && packs.generation() == 1);
            CHECK(packs.want_dump(name));
            packs.dump(name, 4, 2, std::vector<uint32_t>(px.begin(), px.begin() + 8));
            CHECK(!packs.want_dump(name));
            packs.wait_idle();
            CHECK(std::filesystem::is_regular_file(dir / "dump" / name));
            // The dump as a pack: in a folder in the load folder, read on the worker.
            std::filesystem::create_directories(dir / "load" / "sub", ec);
            std::filesystem::copy_file(dir / "dump" / name, dir / "load" / "sub" / name, ec);
            packs.configure(dir / "load", {});
            // The folder is indexed on the worker: nothing replaced until
            // its index is taken up, at an update after (a change: 3).
            CHECK(packs.update() && !packs.has(name) && !packs.dumping() && packs.generation() == 2);
            packs.wait_idle();
            CHECK(packs.update() && packs.has(name) && packs.generation() == 3);
            CHECK(!packs.update());
            CHECK(packs.replacement(name, true) == nullptr);  // asked for
            packs.wait_idle();
            CHECK(!packs.update() && packs.ready(name));
            const host::PackImage* p = packs.replacement(name, true);
            CHECK(p && p->width == 4 && p->height == 2 && p->levels == 3 && p->pixels == px);
            CHECK(packs.replaced() == 1);
            // The system short of memory: the picture drawn already is let go, and read again when asked for again.
            CHECK(packs.low_memory() == px.size() * sizeof(uint32_t) && packs.low_memory() == 0);
            CHECK(!packs.ready(name));  // (asks for it)
            packs.wait_idle();
            CHECK(!packs.update() && packs.low_memory() == 0 && packs.ready(name));  // (not drawn yet: it stays)
            // Reload: what was read is dropped, the folder read again.
            std::ofstream(dir / "load" / "pack.7z") << "packed";
            std::ofstream(dir / "load" / "grass.png") << "no name of a texture's";
            packs.reload();
            CHECK(packs.update() && !packs.has(name) && !packs.ready(name) && packs.generation() == 4);
            packs.wait_idle();
            {
                const auto found = platform::found_files().textures();
                CHECK(found.read && found.used == 1 && found.misnamed == 1 && found.archives == std::vector<std::string>{"pack.7z"});
            }
            packs.wait_idle();
            CHECK(packs.update() && packs.has(name) && !packs.ready(name) && packs.generation() == 5);
            // A file that isn't a PNG: said in the log, the game's own texture stays.
            std::filesystem::remove(dir / "load" / "sub" / name, ec);
            if (std::FILE* f = qilin::open_file(dir / "load" / name, "wb")) {
                std::fputs("not a picture", f);
                std::fclose(f);
            }
            packs.reload();
            CHECK(packs.update());
            packs.wait_idle();
            CHECK(packs.update() && packs.has(name));
            CHECK(packs.replacement(name, false) == nullptr);
            packs.wait_idle();
            CHECK(!packs.update() && !packs.ready(name) && packs.replacement(name, false) == nullptr);
            // Two reloads, the second before the first's index is taken up:
            // only the newer index is (the older dropped, or given up).
            const uint64_t before = packs.generation();
            packs.reload();
            CHECK(packs.update() && packs.generation() == before + 1);
            packs.reload();
            CHECK(packs.update() && !packs.has(name) && packs.generation() == before + 2);
            packs.wait_idle();
            CHECK(packs.update() && packs.has(name) && packs.generation() == before + 3);
            CHECK(!packs.update());
            packs.reload();
            CHECK(packs.update());  // and the program ending with an index queued or under way
        }
        std::filesystem::remove_all(dir, ec);
    }

    // Exercise guest dispatcher objects and thread exit on the virtual scheduler.
    {
        Guest g;
        const host::MemoryMap map{uint32_t(g.c.mem_size)};
        host::set_memory_map(map);
        host::vm().init(g.ram.get(), 0x10000, 0x80000);
        host::init_main_thread(g.c, map.kpcr(), map.kthread(), map.stack_top(), 0x10000, 0);
        constexpr uint32_t return_thread = 0x12340000, exit_thread = 0x12340004, abandon_mutants = 0x12340008, wait_event = 0x12340010;
        host::sched::init_main(g.c, map.kthread(),
            [](rt::Context& thread_context, uint32_t fn, std::initializer_list<uint32_t> args) {
                if (fn == return_thread) return;
                const rt::Mem mem{thread_context.mem, thread_context.mem_size};
                auto call_kernel = [&](const char* name, std::initializer_list<uint32_t> call_args) {
                    thread_context.esp -= 4 * uint32_t(call_args.size() + 1);
                    rt::st32(mem, thread_context.esp, 0x5555, 0);
                    uint32_t p = thread_context.esp + 4;
                    for (uint32_t arg : call_args) {
                        rt::st32(mem, p, arg, 0);
                        p += 4;
                    }
                    const auto* api = host::kernel_export(name);
                    rt::call_unlifted(thread_context, host::kernel_addr(api->ordinal));
                    return thread_context.eax;
                };
                if (fn == wait_event) {
                    CHECK(call_kernel("NtWaitForSingleObject", {*args.begin(), 0, 0}) == 0);
                    g_io_completion = {fn};
                    return;
                }
                if (fn == abandon_mutants) {
                    const uint32_t handles = *args.begin();
                    const uint32_t existing = rt::ld32(mem, handles + 4, 0);
                    CHECK(call_kernel("NtCreateMutant", {handles, 0, 1}) == 0);
                    CHECK(call_kernel("NtWaitForSingleObject", {existing, 0, 0}) == 0);
                    CHECK(call_kernel("NtWaitForSingleObject", {existing, 0, 0}) == 0);
                }
                if (fn == exit_thread || fn == abandon_mutants) {
                    call_kernel("PsTerminateSystemThread", {0});
                    CHECK(false);  // the thread exits without returning
                    return;
                }
                g_io_completion = {fn};
                g_io_completion.insert(g_io_completion.end(), args);
            });

        const uint32_t out = g.alloc(4), previous = g.alloc(4), immediate = g.alloc(8);
        // The scheduler has reserved its DPC stack, but has not allocated a pool chunk yet.
        const uint32_t occupied = host::vm().reserve(0, 0x60000, 4, false, 0x1000);
        CHECK(occupied != 0);
        const uint32_t event_name = g.attributes("RetriedEvent"), mutant_name = g.attributes("RetriedMutant");
        g.put32(0, 0xA5A5A5A5);
        g.put32(out, 0x1234);
        CHECK(g.call("NtCreateEvent", {out, event_name, 0, 0}) == 0xC0000017);
        CHECK(g.u32(out) == 0x1234 && g.u32(0) == 0xA5A5A5A5);
        CHECK(g.call("NtCreateMutant", {out, mutant_name, 1}) == 0xC0000017);
        CHECK(g.u32(out) == 0x1234 && g.u32(0) == 0xA5A5A5A5);
        CHECK(host::vm().release(occupied));
        CHECK(g.call("NtCreateEvent", {out, event_name, 0, 0}) == 0);
        const uint32_t retried_event = g.u32(out);
        CHECK(g.call("NtCreateMutant", {out, mutant_name, 1}) == 0);
        const uint32_t retried_mutant = g.u32(out);
        g.put32(previous, 0x5678);
        CHECK(g.call("NtReleaseMutant", {retried_event, previous}) == 0xC0000024);
        CHECK(g.call("NtSetEvent", {retried_mutant, previous}) == 0xC0000024);
        CHECK(g.u32(previous) == 0x5678);
        CHECK(g.call("NtReleaseMutant", {retried_mutant, previous}) == 0 && g.u32(previous) == 0);
        CHECK(g.call("NtSetEvent", {retried_event, previous}) == 0 && g.u32(previous) == 0);
        CHECK(g.call("NtWaitForSingleObject", {retried_event, 0, immediate}) == 0);

        CHECK(g.call("NtCreateSemaphore", {out, 0, 2, 1}) == 0xC000000D);
        CHECK(g.call("NtCreateSemaphore", {out, 0, 0, 1}) == 0);
        const uint32_t empty = g.u32(out);
        g.put32(previous, 0x5678);
        CHECK(g.call("NtSetEvent", {empty, previous}) == 0xC0000024);
        CHECK(g.u32(previous) == 0x5678);
        // A semaphore given to file I/O as its event: refused, its count
        // untouched (it was reset and set as an event's, a free count).
        {
            const uint32_t io_status = g.alloc(8), io_buf = g.alloc(16);
            CHECK(g.call("NtReadFile", {0xFFFCu, empty, 0, 0, io_status, io_buf, 1, 0}) == 0xC0000024);
            CHECK(g.call("NtWriteFile", {0xFFFCu, empty, 0, 0, io_status, io_buf, 1, 0}) == 0xC0000024);
            CHECK(g.call("NtWaitForSingleObject", {empty, 0, immediate}) == 0x102);  // STATUS_TIMEOUT: still empty
        }
        {
            constexpr uint32_t invalid = 0xC000000D, mismatch = 0xC0000024;
            const uint32_t snapshot = g.alloc(8), aliases = g.alloc(8), semaphore = g.alloc(20);
            CHECK(g.call("NtCreateEvent", {out, 0, 2, 0}) == invalid);
            CHECK(g.call("NtCreateEvent", {out, event_name, 1, 0}) == 0x40000000);
            const uint32_t re_event = g.u32(out);
            CHECK(host::sched::handle_object(re_event) == host::sched::handle_object(retried_event));
            CHECK(g.call("NtCreateEvent", {out, mutant_name, 0, 0}) == mismatch && g.u32(out) == re_event);
            CHECK(g.call("NtCreateMutant", {out, event_name, 0}) == mismatch && g.u32(out) == re_event);
            const uint32_t event_object = host::sched::handle_object(re_event);
            CHECK(g.call("KeResetEvent", {event_object}) == 1);
            CHECK(g.call("KeResetEvent", {event_object}) == 0);
            CHECK(g.call("NtSetEvent", {re_event, 0}) == 0);
            CHECK(g.call("NtQueryEvent", {re_event, snapshot}) == 0 && g.u32(snapshot) == 0 && g.u32(snapshot + 4) == 1);
            CHECK(g.call("NtPulseEvent", {re_event, previous}) == 0 && g.u32(previous) == 1);
            CHECK(g.call("NtWaitForSingleObject", {re_event, 0, immediate}) == 0x102);
            CHECK(g.call("NtQueryEvent", {empty, snapshot}) == mismatch && g.u32(snapshot + 4) == 1);
            CHECK(g.call("NtClose", {retried_event}) == 0);
            CHECK(g.call("NtCreateEvent", {out, event_name, 0, 1}) == 0x40000000);
            const uint32_t last_event = g.u32(out);
            CHECK(host::sched::handle_object(last_event) == event_object);
            CHECK(g.call("NtClose", {re_event}) == 0);
            CHECK(g.call("NtClose", {last_event}) == 0);
            CHECK(host::sched::handle_object(re_event) == 0 && host::sched::handle_object(last_event) == 0);
            CHECK(g.call("NtCreateEvent", {out, event_name, 1, 1}) == 0);
            const uint32_t new_event = g.u32(out);
            // The pool can reuse the address of the event whose last handle was closed.
            CHECK(host::sched::handle_object(new_event) != 0);
            CHECK(g.call("NtQueryEvent", {new_event, snapshot}) == 0 && g.u32(snapshot) == 1 && g.u32(snapshot + 4) == 1);
            CHECK(g.call("NtClose", {new_event}) == 0);

            CHECK(g.call("NtCreateMutant", {out, mutant_name, 1}) == 0x40000000);
            const uint32_t re_mutant = g.u32(out);
            CHECK(g.call("NtQueryMutant", {re_mutant, snapshot}) == 0 && g.u32(snapshot) == 1);
            CHECK(g.call("NtWaitForSingleObject", {re_mutant, 0, immediate}) == 0);
            CHECK(g.call("NtQueryMutant", {re_mutant, snapshot}) == 0 && g.u32(snapshot) == 0);
            CHECK(g.ram[snapshot + 4] == 1 && g.ram[snapshot + 5] == 0);
            CHECK(g.call("NtReleaseMutant", {re_mutant, 0}) == 0);
            CHECK(g.call("NtClose", {re_mutant}) == 0);
            CHECK(g.call("NtClose", {retried_mutant}) == 0);
            CHECK(g.call("NtCreateMutant", {out, mutant_name, 1}) == 0);
            const uint32_t new_mutant = g.u32(out);
            CHECK(g.call("NtQueryMutant", {new_mutant, snapshot}) == 0 && g.u32(snapshot) == 0 && g.ram[snapshot + 4] == 1);
            CHECK(g.call("NtReleaseMutant", {new_mutant, 0}) == 0);
            CHECK(g.call("NtClose", {new_mutant}) == 0);

            g.call("KeInitializeSemaphore", {semaphore, 1, 3});
            CHECK(g.u32(semaphore + 4) == 1 && g.u32(semaphore + 0x10) == 3);
            CHECK(g.call("KeWaitForSingleObject", {semaphore, 0, 0, 0, immediate}) == 0);
            CHECK(g.call("KeWaitForSingleObject", {semaphore, 0, 0, 0, immediate}) == 0x102);
            g.put32(aliases, empty);
            g.put32(aliases + 4, empty);
            CHECK(g.call("NtReleaseSemaphore", {empty, 1, 0}) == 0);
            CHECK(g.call("NtWaitForMultipleObjectsEx", {2, aliases, 2, 0, 0, immediate}) == invalid);
            CHECK(g.call("NtWaitForMultipleObjectsEx", {2, aliases, 0, 2, 0, immediate}) == invalid);
            CHECK(g.call("NtWaitForMultipleObjectsEx", {2, aliases, 0, 0, 0, immediate}) == invalid);
            CHECK(g.call("NtQuerySemaphore", {empty, snapshot}) == 0 && g.u32(snapshot) == 1 && g.u32(snapshot + 4) == 1);
            CHECK(g.call("NtWaitForMultipleObjectsEx", {2, aliases, 1, 0, 0, immediate}) == 0);
            CHECK(g.call("NtQuerySemaphore", {empty, snapshot}) == 0 && g.u32(snapshot) == 0);

            const uint64_t reserved = host::vm().reserved_bytes();
            CHECK(g.call("ExAllocatePoolWithTag", {UINT32_MAX, 0}) == 0);
            CHECK(g.call("PsCreateSystemThreadEx", {out, UINT32_MAX, 0, 0, 0, 0, 0, 0, 0, 0}) == 0xC0000017);
            CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0xFFFFF000, 0x1000, 0, 0, 0, 0, 0, 0}) == 0xC0000017);
            CHECK(host::vm().reserved_bytes() == reserved);
            const uint32_t large = g.call("ExAllocatePoolWithTag", {0x12300, 0});
            CHECK(large != 0 && host::vm().reserved_bytes() == reserved + 0x13000);
            g.call("ExFreePool", {large});
            CHECK(host::vm().reserved_bytes() == reserved);

            const uint16_t wide_text[] = {0x00E9, 0x010F, 0};
            const uint32_t wide = g.bytes(wide_text, sizeof(wide_text));
            const uint32_t source = g.alloc(8), destination = g.alloc(8);
            g.call("RtlInitUnicodeString", {source, wide});
            CHECK(g.u32(source) == 0x00060004 && g.u32(source + 4) == wide);
            CHECK(g.call("RtlUnicodeStringToAnsiString", {destination, source, 1}) == 0);
            const uint32_t ansi = g.u32(destination + 4);
            CHECK(ansi && g.u32(destination) == 0x00030002 && g.ram[ansi] == 0xE9 && g.ram[ansi + 1] == '?');
            CHECK(g.call("RtlAnsiStringToUnicodeString", {source, destination, 1}) == 0);
            const uint32_t allocated_wide = g.u32(source + 4);
            CHECK(allocated_wide && g.u32(source) == 0x00060004 && g.u32(allocated_wide) == 0x003F00E9);
            g.call("RtlFreeAnsiString", {destination});
            g.call("RtlFreeUnicodeString", {source});
            CHECK(g.u32(source) == 0 && g.u32(source + 4) == 0 && g.call("ExQueryPoolBlockSize", {allocated_wide}) == 0);
            CHECK(g.u32(destination) == 0 && g.u32(destination + 4) == 0 && g.call("ExQueryPoolBlockSize", {ansi}) == 0);
            {
                // Too short a destination: STATUS_BUFFER_OVERFLOW, and the length it needs set, as NT does.
                const uint32_t four = g.alloc(8), narrow = g.alloc(8), wide_out = g.alloc(8);
                std::memcpy(g.ram.get() + four, "abcd", 5);
                g.put32(narrow, 0x00050004);
                g.put32(narrow + 4, four);
                g.put32(wide_out, 0x0004BEEF);
                g.put32(wide_out + 4, g.alloc(4));
                CHECK(g.call("RtlAnsiStringToUnicodeString", {wide_out, narrow, 0}) == 0x80000005 && g.u32(wide_out) == 0x00040008);
            }

            {
                const uint32_t lhs = g.object_string("ab"), rhs = g.object_string("aB");
                CHECK(g.call("RtlCompareString", {lhs, rhs, 0}) > 0);
                CHECK(g.call("RtlCompareString", {lhs, rhs, 1}) == 0);
                CHECK((g.call("RtlEqualString", {lhs, rhs, 1}) & 0xFF) == 1);
                // Case folding is to upper case: "_" (0x5F) sorts after "A" (0x41), not before "a".
                const uint32_t underscore = g.object_string("_"), letter = g.object_string("a");
                CHECK(int32_t(g.call("RtlCompareString", {underscore, letter, 1})) > 0);
                CHECK(int32_t(g.call("RtlCompareString", {underscore, letter, 0})) < 0);

                const uint32_t work = g.alloc(16);
                g.put32(destination, 0x00020000);
                g.put32(destination + 4, work);
                g.put32(work, 0xCCCCCCCC);
                g.call("RtlCopyString", {destination, lhs});
                CHECK(g.u32(destination) == 0x00020002 && g.u32(work) == 0xCCCC6261);
                CHECK(g.call("RtlAppendStringToString", {destination, rhs}) == 0xC0000023);
                CHECK(g.u32(destination) == 0x00020002 && g.u32(work) == 0xCCCC6261);
                g.put32(destination, 0x00040002);
                CHECK(g.call("RtlAppendStringToString", {destination, destination}) == 0);
                CHECK(g.u32(destination) == 0x00040004 && g.u32(work) == 0x62616261);
                // With room past the copy, NT's RtlCopyString ends it with a NUL.
                g.put32(destination, 0x00040000);
                g.put32(work, 0xCCCCCCCC);
                g.call("RtlCopyString", {destination, lhs});
                CHECK(g.u32(destination) == 0x00040002 && g.u32(work) == 0xCC006261);
                g.call("RtlCopyString", {destination, 0});
                CHECK(g.u32(destination) == 0x00040000);

                const uint16_t glyphs[] = {'a', 'B', 0};
                const uint32_t letters = g.bytes(glyphs, sizeof(glyphs));
                g.call("RtlInitUnicodeString", {source, letters});
                g.put32(destination, 0x00100000);
                g.put32(work, 0xFFFFFFFF);
                g.put32(work + 4, 0xFFFFFFFF);
                g.call("RtlCopyUnicodeString", {destination, source});
                CHECK(g.u32(destination) == 0x00100004 && g.u32(work) == 0x00420061);
                CHECK((g.u32(work + 4) & 0xFFFF) == 0);
                CHECK(g.call("RtlAppendUnicodeStringToString", {destination, source}) == 0);
                CHECK(g.call("RtlAppendUnicodeToString", {destination, letters}) == 0);
                CHECK(g.u32(destination) == 0x0010000C && g.u32(work + 8) == 0x00420061);
                CHECK(int32_t(g.call("RtlCompareUnicodeString", {source, destination, 1})) < 0);
                CHECK((g.call("RtlEqualUnicodeString", {source, destination, 1}) & 0xFF) == 0);

                CHECK((g.call("RtlCreateUnicodeString", {destination, letters}) & 0xFF) == 1);
                const uint32_t owned = g.u32(destination + 4);
                CHECK(owned && owned != letters && g.u32(owned) == 0x00420061);
                g.call("RtlFreeUnicodeString", {destination});
                g.put32(destination, 0x00100000);
                g.put32(destination + 4, work);
                CHECK(g.call("RtlIntegerToUnicodeString", {0x2AB, 16, destination}) == 0);
                CHECK(g.u32(destination) == 0x00100006 && g.u32(work) == 0x00410032 && g.u32(work + 4) == 'B');
                CHECK(g.call("RtlUnicodeStringToInteger", {destination, 16, snapshot}) == 0 && g.u32(snapshot) == 0x2AB);

                const uint16_t signed_hex[] = {' ', '-', '0', 'x', '2', 'a', '?', 0};
                g.call("RtlInitUnicodeString", {source, g.bytes(signed_hex, sizeof(signed_hex))});
                CHECK(g.call("RtlUnicodeStringToInteger", {source, 0, snapshot}) == 0 && g.u32(snapshot) == uint32_t(-42));
                CHECK(g.call("RtlUnicodeStringToInteger", {source, 3, snapshot}) == invalid && g.u32(snapshot) == uint32_t(-42));
                g.put32(destination, 0x00040000);
                g.put32(work, 0xCCCCCCCC);
                CHECK(g.call("RtlIntegerToUnicodeString", {123, 10, destination}) == 0x80000005);
                CHECK(g.u32(destination) == 0x00040006 && g.u32(work) == 0xCCCCCCCC);
            }

            CHECK(g.call("RtlNtStatusToDosError", {0xC0000001}) == 31);
            CHECK(g.call("RtlNtStatusToDosError", {0xC000004B}) == 5);
            CHECK(g.call("RtlNtStatusToDosError", {0x102}) == 1460);
            CHECK(g.call("RtlNtStatusToDosError", {0xC0000056}) == 5);
            CHECK(g.call("RtlNtStatusToDosError", {0xD0000008}) == 6);
            CHECK(g.call("RtlNtStatusToDosError", {0x80070005}) == 5);
            CHECK(g.call("RtlNtStatusToDosError", {0xE0000001}) == 0xE0000001);

            const uint16_t late_date[] = {30827, 12, 31, 23, 59, 59, 999, 0};
            const uint32_t date = g.bytes(late_date, sizeof(late_date));
            const uint32_t ticks = g.alloc(8);
            CHECK(g.call("RtlTimeFieldsToTime", {date, ticks}) == 1);
            CHECK(g.u32(ticks) == 0xF06C58F0 && g.u32(ticks + 4) == 0x7FFF35F4);
            g.put32(date, 30828u | 1u << 16);
            CHECK(g.call("RtlTimeFieldsToTime", {date, ticks}) == 0);
            CHECK(g.u32(ticks) == 0xF06C58F0 && g.u32(ticks + 4) == 0x7FFF35F4);

            host::sched::queue_apc_self(0x12345, 1, 2, 3);
            CHECK(g.call("KeDelayExecutionThread", {1, 1, immediate}) == 0xC0);
            CHECK(g_io_completion == std::vector<uint32_t>({0x12345, 1, 2, 3}));
            g_io_completion.clear();

            const uint32_t far_timer = g.alloc(40), near_timer = g.alloc(40);
            g.call("KeInitializeTimerEx", {far_timer, 0});
            g.call("KeInitializeTimerEx", {near_timer, 1});
            CHECK(host::sched::set_timer(g.c, far_timer, INT64_MIN, 0, 0) == 0);
            CHECK(host::sched::set_timer(g.c, near_timer, -50, 0, 0) == 0);
            const auto start = host::clock::now();
            CHECK(g.call("KeWaitForSingleObject", {near_timer, 0, 0, 0, 0}) == 0);
            CHECK(host::clock::now() - start == std::chrono::microseconds(5));
            CHECK(host::sched::cancel_timer(g.c, far_timer));

            const uint32_t exec_info = g.alloc(16), due = g.alloc(8);
            CHECK(g.call("NtCreateTimer", {out, 0, 1}) == 0);
            const uint32_t executive = g.u32(out);
            const uint32_t executive_object = host::sched::handle_object(executive);
            CHECK(g.call("NtQueryTimer", {executive, exec_info}) == 0);
            CHECK(g.u32(exec_info) == 0 && g.u32(exec_info + 4) == 0 && g.ram[exec_info + 8] == 0);
            g.put32(due, uint32_t(-50));
            g.put32(due + 4, UINT32_MAX);
            g.put32(previous, 0xBABABA23);
            CHECK(g.call("NtSetTimerEx", {executive, due, 0x13579, 1, 0x2468, 0, 0, previous}) == 0);
            CHECK(g.u32(previous) == 0xBABABA00);
            CHECK(g.call("NtQueryTimer", {executive, exec_info}) == 0 && g.u32(exec_info) == 50);
            CHECK(g.call("NtWaitForSingleObject", {empty, 1, 0}) == 0xC0);
            CHECK(g_io_completion.size() == 4 && g_io_completion.front() == 0x13579 && g_io_completion[1] == 0x2468);
            g_io_completion.clear();
            CHECK(g.call("NtQueryTimer", {executive, exec_info}) == 0 && g.ram[exec_info + 8] == 1);
            CHECK(g.call("NtCancelTimer", {executive, previous}) == 0 && g.u32(previous) == 0xBABABA01);
            CHECK(g.call("NtWaitForSingleObject", {executive, 0, immediate}) == 0);
            CHECK(g.call("NtWaitForSingleObject", {executive, 0, immediate}) == 0x102);
            CHECK(g.call("NtClose", {executive}) == 0);
            CHECK(g.call("ExQueryPoolBlockSize", {executive_object}) == 0);
        }

        CHECK(g.call("NtSuspendThread", {empty, previous}) == 0xC0000024);
        CHECK(g.call("NtResumeThread", {empty, previous}) == 0xC0000024);
        const uint64_t thread_baseline = host::vm().reserved_bytes();
        for (uint32_t routine : {return_thread, exit_thread, return_thread, exit_thread}) {
            CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 32, 0, routine, 0, 0, 0, 0}) == 0);
            const uint32_t thread = g.u32(out);
            CHECK(host::vm().reserved_bytes() == thread_baseline + 0x5000);
            CHECK(g.call("NtWaitForSingleObject", {thread, 0, 0}) == 0);
            CHECK(host::vm().reserved_bytes() == thread_baseline);
            CHECK(g.call("NtWaitForSingleObject", {thread, 0, immediate}) == 0);
            CHECK(g.call("NtSuspendThread", {thread, previous}) == 0xC000004B);
            CHECK(g.call("NtQueueApcThread", {thread, 1, 2, 3, 4}) == 0xC0000001);
            CHECK(g.call("NtClose", {thread}) == 0);
        }
        {
            // NtYieldExecution gives way to a ready thread below the caller's
            // priority too (SwitchToThread waiting on a lower one's work).
            constexpr uint32_t lower_work = 0x1234000C;
            g_io_completion.clear();
            CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, lower_work, 0, 0, 0, 0}) == 0);
            const uint32_t worker = g.u32(out);
            g.call("KeSetBasePriorityThread", {map.kthread(), 2});
            CHECK(g_io_completion.empty());
            CHECK(g.call("NtYieldExecution", {}) == 0);
            CHECK(!g_io_completion.empty() && g_io_completion.front() == lower_work);
            g.call("KeSetBasePriorityThread", {map.kthread(), 0});
            CHECK(g.call("NtWaitForSingleObject", {worker, 0, 0}) == 0 && g.call("NtClose", {worker}) == 0);
            CHECK(g.call("NtYieldExecution", {}) == 0x40000024);  // nothing ready: STATUS_NO_YIELD_PERFORMED
            g_io_completion.clear();
        }
        {
            // A thread a higher priority takes the processor from, its
            // quantum not over, goes first of its own priority again (NT's
            // dispatcher): the one of its priority already waiting runs
            // after it, not in its place.
            constexpr uint32_t same_work = 0x12340014, high_work = 0x12340018;
            g_io_completion.clear();
            CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, same_work, 0, 0, 0, 0}) == 0);
            const uint32_t same = g.u32(out);
            CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, high_work, 0, 1, 0, 0}) == 0);
            const uint32_t high = g.u32(out);
            g.call("KeSetBasePriorityThread", {host::sched::handle_object(high), 4});
            CHECK(g.call("NtResumeThread", {high, previous}) == 0 && g_io_completion.empty());
            rt::preempt();  // the higher one runs, then this thread again
            CHECK(!g_io_completion.empty() && g_io_completion.front() == high_work);
            CHECK(g.call("NtWaitForSingleObject", {same, 0, 0}) == 0);
            CHECK(!g_io_completion.empty() && g_io_completion.front() == same_work);
            CHECK(g.call("NtWaitForSingleObject", {high, 0, 0}) == 0);
            CHECK(g.call("NtClose", {same}) == 0 && g.call("NtClose", {high}) == 0);
            g_io_completion.clear();
        }
        {
            // A suspended waiter takes nothing: the sync event set meanwhile
            // stays set, and goes to it when it's resumed.
            const uint32_t snapshot = g.alloc(8);
            CHECK(g.call("NtCreateEvent", {out, 0, 1, 0}) == 0);
            const uint32_t sync_event = g.u32(out);
            CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, wait_event, sync_event, 0, 0, 0}) == 0);
            const uint32_t waiter = g.u32(out);
            CHECK(g.call("KeDelayExecutionThread", {0, 0, immediate}) == 0);  // it runs, and waits
            CHECK(g.call("NtSuspendThread", {waiter, previous}) == 0 && g.u32(previous) == 0);
            CHECK(g.call("NtSetEvent", {sync_event, previous}) == 0);
            CHECK(g.call("NtQueryEvent", {sync_event, snapshot}) == 0 && g.u32(snapshot + 4) == 1 && g_io_completion.empty());
            CHECK(g.call("NtResumeThread", {waiter, previous}) == 0 && g.u32(previous) == 1);
            CHECK(g.call("NtQueryEvent", {sync_event, snapshot}) == 0 && g.u32(snapshot + 4) == 0);
            CHECK(g.call("NtWaitForSingleObject", {waiter, 0, 0}) == 0);
            CHECK(g_io_completion == std::vector<uint32_t>({wait_event}));
            g_io_completion.clear();
            CHECK(g.call("NtClose", {waiter}) == 0 && g.call("NtClose", {sync_event}) == 0);
        }
        const uint32_t mutant_handles = g.alloc(8);
        CHECK(g.call("NtCreateMutant", {mutant_handles + 4, 0, 0}) == 0);
        CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, abandon_mutants, mutant_handles, 0, 0, 0}) == 0);
        const uint32_t owner = g.u32(out);
        CHECK(g.call("NtWaitForSingleObject", {owner, 0, 0}) == 0);
        CHECK(g.call("NtClose", {owner}) == 0);
        const uint32_t abandoned_wait = g.alloc(8);
        g.put32(abandoned_wait, empty);
        for (uint32_t slot : {mutant_handles, mutant_handles + 4}) {
            const uint32_t mutant = g.u32(slot);
            g.put32(abandoned_wait + 4, mutant);
            CHECK(g.call("NtWaitForMultipleObjectsEx", {2, abandoned_wait, 1, 0, 0, immediate}) == 0x81);
            CHECK(g.call("NtReleaseMutant", {mutant, previous}) == 0 && g.u32(previous) == 0);
            CHECK(g.call("NtWaitForSingleObject", {mutant, 0, immediate}) == 0);
            CHECK(g.call("NtReleaseMutant", {mutant, 0}) == 0);
            CHECK(g.call("NtClose", {mutant}) == 0);
        }
        CHECK(g.call("NtCreateEvent", {out, 0, 0, 1}) == 0);
        const uint32_t event = g.u32(out);
        CHECK(g.call("NtWaitForSingleObject", {event, 0, immediate}) == 0);
        CHECK(g.call("NtClearEvent", {event}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {event, 0, immediate}) == 0x102);
        CHECK(g.call("NtClearEvent", {empty}) == 0xC0000024);
        CHECK(g.call("NtClose", {event}) == 0);
        CHECK(g.call("NtClearEvent", {event}) == 0xC0000008);
        CHECK(g.call("NtCreateSemaphore", {out, g.attributes("SemaphoreTest"), 1, 2}) == 0);
        const uint32_t handle = g.u32(out);
        CHECK(g.call("NtCreateSemaphore", {out, g.attributes("semaphoretest"), 0, 1}) == 0x40000000);
        const uint32_t reopened = g.u32(out);
        CHECK(reopened != handle);

        const uint32_t handles = g.alloc(8);
        g.put32(handles, handle);
        g.put32(handles + 4, empty);
        CHECK(g.call("NtWaitForMultipleObjectsEx", {2, handles, 0, 0, 0, immediate}) == 0x102);
        CHECK(g.call("NtWaitForSingleObject", {reopened, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {handle, 0, immediate}) == 0x102);

        CHECK(g.call("NtReleaseSemaphore", {reopened, 2, previous}) == 0);
        CHECK(g.u32(previous) == 0);
        g.put32(previous, 0x1234);
        CHECK(g.call("NtReleaseSemaphore", {handle, 0x7FFFFFFF, previous}) == 0xC0000047);
        CHECK(g.u32(previous) == 0x1234);
        CHECK(g.call("NtReleaseSemaphore", {handle, 0, 0}) == 0xC000000D);
        CHECK(g.call("NtWaitForSingleObject", {handle, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {reopened, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {handle, 0, immediate}) == 0x102);
        const uint32_t objects = g.alloc(8);
        g.put32(objects, host::sched::handle_object(empty));
        g.put32(objects + 4, host::sched::handle_object(handle));
        CHECK(g.call("KeWaitForMultipleObjects", {2, objects, 1, 6, 1, 0, immediate, 0}) == 0x102);
        CHECK(g.call("NtReleaseSemaphore", {handle, 1, 0}) == 0);
        CHECK(g.call("KeWaitForMultipleObjects", {2, objects, 0, 6, 1, 0, immediate, 0}) == 0x102);
        CHECK(g.call("KeWaitForMultipleObjects", {2, objects, 1, 6, 1, 0, immediate, 0}) == 1);
        CHECK(g.call("NtReleaseSemaphore", {empty, 1, 0}) == 0);
        CHECK(g.call("NtReleaseSemaphore", {handle, 1, 0}) == 0);
        CHECK(g.call("KeWaitForMultipleObjects", {2, objects, 0, 6, 1, 0, immediate, 0}) == 0);
        CHECK(g.call("KeWaitForMultipleObjects", {4, objects, 1, 6, 1, 0, immediate, 0}) == 0xC000000D);
        CHECK(g.call("NtClose", {reopened}) == 0);
        CHECK(g.call("NtReleaseSemaphore", {reopened, 1, 0}) == 0xC0000008);
        CHECK(g.call("NtReleaseSemaphore", {handle, 1, 0}) == 0);
        CHECK(g.call("NtClose", {handle}) == 0);
        CHECK(g.call("NtClose", {empty}) == 0);

        // Exercise the title's recompiled XInput entry points with a headless pad.
        {
            host::register_xinput(nullptr);
            const uint32_t gamepad = host::xdk_symbol("g_DeviceType_Gamepad")->address;
            const uint32_t inserted = g.alloc(4), removed = g.alloc(4), state = g.alloc(24), feedback = g.alloc(72);
            CHECK(g.call_xdk("XGetDevices", {gamepad}) == 0);
            const auto input_frame = static_cast<unsigned long long>(host::frames_shown());
            CHECK(host::set_input_script(strf("%llu:a/2", input_frame), nullptr, 3));
            CHECK(g.call_xdk("XGetDeviceChanges", {gamepad, 0, removed}) == 0);
            CHECK(g.call_xdk("XGetDeviceChanges", {gamepad, inserted, removed}) == 1);
            CHECK(g.u32(inserted) == 8 && g.u32(removed) == 0);
            const uint32_t controller = g.call_xdk("XInputOpen", {gamepad, 3, 0, 0});
            CHECK(controller);
            CHECK(g.call_xdk("XInputGetState", {controller, state}) == 0 && g.u32(state) == 1 && g.ram[state + 6] == 255);
            CHECK(g.call_xdk("XInputGetState", {controller, state}) == 0 && g.u32(state) == 1);

            CHECK(g.call("NtCreateEvent", {out, 0, 1, 0}) == 0);
            const uint32_t feedback_event = g.u32(out);
            g.put32(feedback + 4, feedback_event);
            CHECK(g.call_xdk("XInputSetState", {controller, feedback}) == 997 && g.u32(feedback) == 0);
            CHECK(g.u32(feedback + 4) == feedback_event);
            CHECK(g.call("NtWaitForSingleObject", {feedback_event, 0, immediate}) == 0);
            CHECK(g.call("NtWaitForSingleObject", {feedback_event, 0, immediate}) == 0x102);
            CHECK(g.call("NtClose", {feedback_event}) == 0);

            CHECK(host::set_input_script("", nullptr, 3));
            CHECK(host::set_input_script(strf("%llu:b/2", input_frame), nullptr, 3));
            CHECK(g.call_xdk("XGetDeviceChanges", {gamepad, inserted, removed}) == 1);
            CHECK(g.u32(inserted) == 8 && g.u32(removed) == 8);
            CHECK(g.call_xdk("XInputGetState", {controller, state}) == 1167);
            g.call_xdk("XInputClose", {controller});
            CHECK(g.call_xdk("XInputGetState", {controller, state}) == 6);
            CHECK(host::set_input_script("", nullptr, 3));
        }

        // Directory and device completions signal events immediately and
        // deliver their callbacks only when the calling thread waits alertably.
        namespace fs = std::filesystem;
        const auto root = (fs::temp_directory_path() / "qilin_io_completion_tests").concat("-" + std::to_string(std::random_device{}()));
        fs::create_directories(root / "disc");
        std::ofstream(root / "disc" / "entry.dat") << "test";
        host::register_kernel_io({root / "disc", root / "disk"});
        const uint32_t file_handle = g.alloc(4), iosb = g.alloc(8), buffer = g.alloc(128);
        CHECK(g.call("NtOpenFile", {file_handle, 0x80100001, g.attributes("\\Device\\CdRom0\\"), iosb, 3, 0x21}) == 0);
        const uint32_t directory = g.u32(file_handle), mask = g.object_string("*.dat");
        CHECK(g.call("NtCreateEvent", {out, 0, 0, 0}) == 0);
        const uint32_t completion_event = g.u32(out);
        CHECK(g.call("NtQueryDirectoryFile", {directory, 0xFFFFFFFF, 0, 0, iosb, buffer, 128, 1, mask, 0}) == 0xC0000008);
        CHECK(g.call("NtQueryDirectoryFile", {directory, completion_event, 0x12345, 0x54321, iosb, buffer, 128, 1, mask, 0}) == 0);
        CHECK(g.u32(iosb + 4) == 73 && g_io_completion.empty());
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 1, immediate}) == 0 && g_io_completion.empty());  // the set event first
        CHECK(g.call("KeDelayExecutionThread", {1, 1, immediate}) == 0xC0);
        CHECK(g_io_completion == std::vector<uint32_t>({0x12345, 0x54321, iosb, 0}));
        CHECK(g.call("NtClearEvent", {completion_event}) == 0);
        CHECK(g.call("NtQueryDirectoryFile", {directory, completion_event, 0, 0, iosb, buffer, 128, 1, 0, 0}) == 0x80000006);
        CHECK(g.u32(iosb) == 0x80000006 && g.u32(iosb + 4) == 0);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 0, immediate}) == 0);
        CHECK(g.call("NtClose", {directory}) == 0);
        CHECK(g.call("NtOpenFile", {file_handle, 0x80100000, g.attributes("\\Device\\Harddisk0\\Partition3"), iosb, 0, 0x18}) == 0);
        const uint32_t device = g.u32(file_handle);
        CHECK(g.call("NtClearEvent", {completion_event}) == 0);
        g_io_completion.clear();
        CHECK(g.call("NtDeviceIoControlFile", {device, completion_event, 0x12345, 0x54321, iosb, 0x74004, 0, 0, buffer, 32}) == 0);
        CHECK(g.u32(iosb + 4) == 32);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 1, immediate}) == 0 && g_io_completion.empty());  // the set event first
        // The processor mode is a CCHAR: UserMode (1) pushed with other bytes above it is still alertable.
        CHECK(g.call("KeDelayExecutionThread", {0xFFFFFF01u, 1, immediate}) == 0xC0);
        CHECK(g_io_completion == std::vector<uint32_t>({0x12345, 0x54321, iosb, 0}));
        CHECK(g.call("NtClearEvent", {completion_event}) == 0);
        CHECK(g.call("NtFsControlFile", {device, completion_event, 0, 0, iosb, 0x90020, 0, 0, 0, 0}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 0, immediate}) == 0);
        CHECK(g.call("NtClose", {device}) == 0);
        CHECK(g.call("NtOpenFile", {file_handle, 0x80100000, g.attributes("\\Device\\Harddisk0\\Partition0"), iosb, 0, 0x18}) == 0);
        const uint32_t raw = g.u32(file_handle), offset = g.alloc(8), sector = g.alloc(512);
        CHECK(g.call("NtClearEvent", {completion_event}) == 0);
        g_io_completion.clear();
        CHECK(g.call("NtReadFile", {raw, completion_event, 0x12345, 0x54321, iosb, sector, 512, offset}) == 0);
        CHECK(g.u32(iosb + 4) == 512);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 1, immediate}) == 0 && g_io_completion.empty());  // the set event first
        CHECK(g.call("KeDelayExecutionThread", {1, 1, immediate}) == 0xC0);
        CHECK(g_io_completion == std::vector<uint32_t>({0x12345, 0x54321, iosb, 0}));
        CHECK(g.call("NtClose", {raw}) == 0);
        CHECK(g.call("NtClose", {completion_event}) == 0);
        host::finish_file_work();
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    // The HUD's custom placement (hud_placement.hpp): a corner group squeezed
    // about its own side, all its pieces moved alike to the insets; nothing
    // outside the corners moves.
    {
        using host::hud::Rect;
        host::hud::Placement placed, twin;
        const std::array<Rect, 2> timer = {{{40, 80, 30, 50}, {82, 120, 30, 50}}};
        for (const float k : {1.0f, 0.75f, 0.5f}) {
            CHECK(host::hud::corner_placement(timer[0], timer, 640, 480, k, 5, 10, &placed));
            CHECK(host::hud::corner_placement(timer[1], timer, 640, 480, k, 5, 10, &twin));
            CHECK(placed.about == 0 && std::fabs(40 * k + placed.offset.x - 32) < 1e-4f && std::fabs(30 + placed.offset.y - 48) < 1e-4f);
            CHECK(twin.about == placed.about && twin.offset.x == placed.offset.x && twin.offset.y == placed.offset.y);
        }
        CHECK(host::hud::corner_placement({560, 620, 420, 450}, {}, 640, 480, 0.75f, 0, 0, &placed));
        CHECK(placed.about == 640 && std::fabs(640 + (620 - 640) * 0.75f + placed.offset.x - 638) < 1e-4f && 450 + placed.offset.y == 478);
        CHECK(!host::hud::corner_placement({280, 360, 200, 240}, {}, 640, 480, 0.75f, 5, 5, &placed));  // a message in the middle
        CHECK(!host::hud::corner_placement({20, 60, 220, 260}, {}, 640, 480, 0.75f, 5, 5, &placed));    // the left side's middle
        CHECK(!host::hud::corner_placement({0, 640, 0, 480}, {}, 640, 480, 0.75f, 5, 5, &placed));      // a fill
        // A timer and the score well under it: one corner, moved together.
        const std::array<Rect, 2> rows = {{{30, 100, 50, 80}, {30, 80, 100, 125}}};
        CHECK(host::hud::corner_placement(rows[0], rows, 640, 480, 1, 10, 10, &placed));
        CHECK(host::hud::corner_placement(rows[1], rows, 640, 480, 1, 10, 10, &twin));
        CHECK(placed.offset.x == twin.offset.x && placed.offset.y == twin.offset.y && 50 + placed.offset.y == 48);
        // Button prompts down the right side, a bar in the middle beside them:
        // the prompts move together, the bar isn't part of their corner.
        const std::array<Rect, 3> prompts = {{{420, 625, 72, 123}, {420, 625, 148, 199}, {224, 416, 42, 90}}};
        CHECK(host::hud::corner_placement(prompts[0], prompts, 640, 480, 1, 10, 10, &placed));
        CHECK(host::hud::corner_placement(prompts[1], prompts, 640, 480, 1, 10, 10, &twin));
        CHECK(placed.about == 640 && 625 + placed.offset.x == 576 && 72 + placed.offset.y == 48);
        CHECK(twin.offset.x == placed.offset.x && twin.offset.y == placed.offset.y);
        CHECK(!host::hud::corner_placement(prompts[2], prompts, 640, 480, 1, 10, 10, &placed));
        const auto edge = host::hud::corner_inset({486, 586, 320, 440}, {}, 720, 480, 1, 0, 0);
        CHECK(586 + edge.x == 718 && 440 + edge.y == 478);
    }


    // Signing out of Windows: a hidden window hears of it, asks for the
    // game's own quit and holds the system until the saves are written.
#if defined(_WIN32)
    {
        using namespace std::chrono;
        host::watch_session_end(milliseconds(20000));
        for (int k = 0; k < 500 && !host::session_window(); ++k) std::this_thread::sleep_for(milliseconds(10));
        const HWND window = static_cast<HWND>(host::session_window());
        CHECK(window && !IsWindowVisible(window));
        if (window) {
            CHECK(SendMessageW(window, WM_QUERYENDSESSION, 0, 0) == TRUE);
            SendMessageW(window, WM_ENDSESSION, FALSE, 0);  // cancelled
            SendMessageW(window, WM_CLOSE, 0, 0);
            CHECK(!host::quit_asked() && IsWindow(window));
            const auto start = steady_clock::now();
            std::atomic<long long> let_go{-1};
            std::thread system([&] {
                SendMessageW(window, WM_ENDSESSION, TRUE, 0);
                let_go = duration_cast<milliseconds>(steady_clock::now() - start).count();
            });
            std::this_thread::sleep_for(milliseconds(300));
            CHECK(let_go < 0 && host::quit_asked());
            host::quit_done();
            system.join();
            CHECK(let_go >= 290 && let_go < 10000);
            host::quit_done();  // (twice: nothing)
        }
    }
#else
    host::watch_session_end(std::chrono::milliseconds(1));
    host::quit_done();
    CHECK(!host::session_window() && !host::quit_asked());
#endif

    // Real-time input routes must not depend on the number of frames.
    {
        host::clock::use_virtual();
        std::string why;
        CHECK(host::set_input_script("ms:100:a/200", &why, 3));
        CHECK(host::with_script(3, {}).analog[0] == 0);
        host::frame_shown();
        host::clock::spend(std::chrono::milliseconds(100));
        CHECK(host::with_script(3, {}).analog[0] == 255);
        host::clock::spend(std::chrono::milliseconds(199));
        CHECK(host::with_script(3, {}).analog[0] == 255);
        host::clock::spend(std::chrono::milliseconds(1));
        CHECK(host::with_script(3, {}).analog[0] == 0);
        CHECK(host::set_input_script("ms:10:b", &why, 3));
        CHECK(host::with_script(3, {}).analog[1] == 0);  // epoch reset
        host::clock::spend(std::chrono::milliseconds(10));
        CHECK(host::with_script(3, {}).analog[1] == 255);
        CHECK(!host::set_input_script("ms:", &why, 3) && host::with_script(3, {}).analog[1] == 255);
        CHECK(!host::set_input_script("ms:invalid", &why, 3));
        CHECK(why.find("MS:BUTTONS") != std::string::npos);
        CHECK(!host::set_input_script("ms:18446744073709551615:a/1", &why, 3));
        CHECK(why.find("millisecond") != std::string::npos);
        host::clock::spend(std::chrono::milliseconds(99));
        CHECK(host::with_script(3, {}).analog[1] == 255);  // rejected routes preserve the old epoch
        host::clock::spend(std::chrono::milliseconds(1));
        CHECK(host::with_script(3, {}).analog[1] == 0);
        CHECK(host::set_input_script("", &why, 3));
        CHECK(!(host::scripted_ports() & 8));
    }

    // FSR 3's camera motion (scene_motion.hpp): a D3D perspective camera
    // moved and turned a little; a point of the world on this frame's screen
    // is carried to where it was on the last frame's, its lens found again,
    // and a turn by half the view is a cut.
    {
        namespace sm = host::scene_motion;
        const double fov = 1.0, zn = 0.5, zf = 500, qz = zf / (zf - zn), cot = 1 / std::tan(fov / 2), aspect = 4.0 / 3;
        auto camera = [&](double x, double yaw) {  // view (turned about y, moved along x) then projection: rows
            const double cy = std::cos(yaw), sy = std::sin(yaw);
            const sm::Mat view = {cy, 0, -sy, -cy * x, 0, 1, 0, 0, sy, 0, cy, -sy * x, 0, 0, 0, 1};
            const sm::Mat proj = {cot / aspect, 0, 0, 0, 0, cot, 0, 0, 0, 0, qz, -qz * zn, 0, 0, 1, 0};
            return sm::mul(proj, view);
        };
        const float scale[3] = {320, -240, 1}, offset[3] = {320, 240, 0};
        auto screen = [&](const sm::Mat& clip) {
            float f[16];
            for (int k = 0; k < 16; ++k) f[k] = float(clip[size_t(k)]);
            return sm::screen_matrix(f, scale, offset, 1.0f);
        };
        const sm::Mat before = camera(0, 0), now = camera(0.3, 0.05);
        const sm::Camera cam = sm::find_camera(screen(before), screen(now), now, 640, 480);
        CHECK(cam.found && !cam.cut);
        CHECK(std::abs(cam.fov_y - 1.0f) < 1e-3f && std::abs(cam.near_plane - 0.5f) < 1e-2f && std::abs(cam.far_plane - 500.0f) < 5.0f);
        const double world[4] = {1, 2, 10, 1};
        auto project = [&](const sm::Mat& m, double* x, double* y, double* z) {
            double pv[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 4; ++k) pv[r] += m[size_t(r * 4 + k)] * world[k];
            *x = pv[0] / pv[3], *y = pv[1] / pv[3], *z = pv[2] / pv[3];
        };
        double x0, y0, z0, x1, y1, z1, rx = 0, ry = 0;
        project(screen(before), &x0, &y0, &z0);
        project(screen(now), &x1, &y1, &z1);
        CHECK(sm::carry(cam.reproject, x1, y1, z1, &rx, &ry));
        CHECK(std::abs(rx - x0) < 0.01 && std::abs(ry - y0) < 0.01 && std::abs(x1 - x0) > 5);
        CHECK(sm::find_camera(screen(before), screen(camera(0, 0.8)), before, 640, 480).cut);
    }

    // What a program's position depends on (scene_motion.hpp): the world's
    // row and the camera's, not a constant only a colour reads; all of them
    // through a0.
    {
        namespace vsh = gfx::vsh;
        vsh::Program p;
        vsh::Instruction world, colour, place;
        world.mac = vsh::Mac::Dp4, world.a.kind = vsh::Src::Input, world.b.kind = vsh::Src::Const, world.constant = 2;
        world.temp = 1, world.mac_temp_mask = 8;
        colour.mac = vsh::Mac::Mov, colour.a.kind = vsh::Src::Const, colour.constant = 40, colour.out_mask = 15, colour.out_address = vsh::kD0;
        place.mac = vsh::Mac::Dph, place.a.kind = vsh::Src::Temp, place.a.index = 1, place.b.kind = vsh::Src::Const, place.constant = 70;
        place.out_mask = 8, place.out_address = vsh::kPos, place.final = true;
        p.code = {world, colour, place};
        const auto used = host::scene_motion::position_constants(p);
        CHECK(used[0] == (uint64_t(1) << 2) && used[1] == (uint64_t(1) << 6) && used[2] == 0 && used[3] == 0);
        p.code[0].relative = true;
        CHECK(host::scene_motion::position_constants(p)[3] == ~0ull);
    }

    // A draw's polygon offset (polygon_offset.hpp): ZBias for every
    // primitive; else the simple states' slope and units, for polygons only,
    // through the enable their fill mode names.
    {
        namespace po = host::polygon_offset;
        const uint32_t slope = std::bit_cast<uint32_t>(-1.5f), units = std::bit_cast<uint32_t>(-4.0f);
        constexpr uint32_t kSolid = 0x1B02, kWire = 0x1B01, kPoint = 0x1B00, kTriangles = 5, kLines = 2;
        auto o = po::for_draw(8, slope, units, 1, 1, 1, kSolid, kLines);
        CHECK(o.bias == -8.0f && o.slope == -2.0f);
        o = po::for_draw(0, slope, units, 0, 0, 1, kSolid, kTriangles);
        CHECK(o.bias == -4.0f && o.slope == -1.5f);
        o = po::for_draw(0, slope, units, 0, 0, 0, kSolid, kTriangles);  // not enabled
        CHECK(o.bias == 0 && o.slope == 0);
        o = po::for_draw(0, slope, units, 1, 1, 1, kSolid, kLines);  // a line isn't a polygon
        CHECK(o.bias == 0 && o.slope == 0);
        o = po::for_draw(0, slope, units, 0, 1, 0, kWire, kTriangles);
        CHECK(o.bias == -4.0f && o.slope == -1.5f);
        o = po::for_draw(0, slope, units, 0, 0, 1, kPoint, kTriangles);  // point fill: POINTOFFSETENABLE's
        CHECK(o.bias == 0 && o.slope == 0);
        o = po::for_draw(0, 0x7FC00000u, units, 0, 0, 1, kSolid, 8);  // a NaN slope left out
        CHECK(o.bias == -4.0f && o.slope == 0);
    }

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::printf("all host tests passed\n");
    return failures != 0;
}

