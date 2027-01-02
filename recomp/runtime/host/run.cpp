// qilin_run: loads the game's executable into guest memory and runs its
// lifted entry point until it returns or reaches something the runtime
// doesn't provide yet, which it names. Built with the generated code
// (-DQILIN_GEN_DIR=..., or qilin_add_program in CMakeLists.txt).
//
// The XBE's entry point is XAPI's start-up code, lifted like the rest: it
// creates the title's main thread through the kernel, and the kernel is the
// runtime's (kernel.cpp, sched.cpp, kernel_io.cpp). What the runtime does
// itself is what the console's kernel does before the entry point runs:
// guest RAM with the image in it, the sections not preloaded held back, the
// kernel's thunk table, the first thread with its stack and TLS block.
//
// Direct3D, DirectSound and the controller library are registered here when
// they arrive (they depend on the game's XDK build: docs/roadmap...md step 3).
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "qilin/host/thread_priority.hpp"
#include "start_began.hpp"
#include "audio.hpp"
#include "audio_out.hpp"
#include "build.hpp"
#include "clock.hpp"
#include "command_line.hpp"
#include "file_store.hpp"
#include <SDL3/SDL_messagebox.h>
#include "game_file.hpp"
#include "gfx.hpp"
#include "host.hpp"
#include "input.hpp"
#include "player_language.hpp"
#include "sched.hpp"
#include "start_up.hpp"
#include "short_memory.hpp"
#include "settings.hpp"
#include "sha256.hpp"
#include "window.hpp"
#include "xbe.hpp"
#include "save_box.hpp"
#include "log.hpp"
#include "menu_language.hpp"
#include "menu_text.hpp"

#if defined(__ANDROID__)
#include <SDL3/SDL_main.h>
#include <unistd.h>
#endif

#if defined(QILIN_IOS)
// iPadOS and iOS: SDL's own main starts UIKit and calls this file's main
// (renamed SDL_main) on the main thread; the desktops' main is
// qilin_run_main, which it calls with the game's folder from Documents.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <exception>
#include "gfx.hpp"
#include "ios.hpp"
#include "path.hpp"
int qilin_run_main(int argc, char** argv);
#endif

using namespace qilin;

namespace {

void push(rt::Context& c, uint32_t v) {
    c.esp -= 4;
    rt::st32(rt::Mem{c.mem, c.mem_size}, c.esp, v, 0);
}

// The XBE's TLS directory (header +0x12C): StartAddressOfRawData,
// EndAddressOfRawData, AddressOfIndex, AddressOfCallBacks, SizeOfZeroFill.
// A thread's TLS block is a pointer to its data, then the data: the template
// and the zero fill, rounded up to 16 bytes.
uint32_t tls_size(const rt::Mem& m, uint32_t dir) {
    if (!dir) return 0;
    auto ld = [&](uint32_t a) { return rt::ld32(m, a, 0); };
    return ((ld(dir + 16) - ld(dir) + ld(dir + 4) + 15) & ~15u) + 4;
}

// --prepare-shaders: past the logos and the film, a new adventure, the dressing
// room, the stables, Blossom, and out into the yard on her, in virtual time. What
// is drawn on the way is then in the pipeline library and the driver's cache.
constexpr uint64_t kPrepareFrames = 2300;
constexpr const char* kPrepareInput =
    "60:start/6,120:start/6,180:start/6,240:start/6,300:start/6,360:start/6,420:start/6,640:a/8,790:a/8,940:a/8,"
    "1100:down/6,1140:down/6,1180:down/6,1220:down/6,1260:down/6,1330:a/8,1480:a/8,1630:a/8,1780:a/8,1930:b/8,2050:lu/200";
// Said in the log, and in a box where there's a screen: the player started
// the game from an icon and sees no log.
// (The log has it in English, the box in the player's language: main has chosen it.)
void tell_player(const std::string& text, bool headless) {
    qilin::log_error("qilin_run: %s\n", text.c_str());
    if (!headless) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, std::string(game::kTitle).c_str(), qilin::text::say(text).c_str(), nullptr);
}

// For a crash's report (host::g_lifted_function_at): the lifted function
// starting nearest at or before a host code address. Past 256 KB it's some
// other code, linked after the game's. No locks, no allocation: a fault
// handler calls it.
uint32_t lifted_function_at(uintptr_t pc, uintptr_t* offset) {
    uintptr_t best = 0;
    uint32_t function = 0;
    for (size_t k = 0; k < gen::kFunctionCount; ++k)
        if (const auto at = reinterpret_cast<uintptr_t>(gen::kFunctions[k].fn); at <= pc && at > best) best = at, function = gen::kFunctions[k].addr;
    *offset = pc - best;
    return best && pc - best < 0x40000 ? function : 0;
}

}  // namespace

// Its arguments are UTF-8 everywhere (command_line.hpp: on Windows, read
// from the UTF-16 command line), so a disc folder with any name opens.
#if defined(QILIN_IOS)
int qilin_run_main(int argc, char** argv) {
#else
int main(int argc, char** argv) {
    qilin::start_began();
#endif
#if defined(__ANDROID__)
    // An app's output goes nowhere on Android: it goes to the data folder's
    // wildhorserescue.log (the run before's kept as wildhorserescue.old.log),
    // which the launcher's "Save troubleshooting log" saves. There was no
    // such file, so a report had only the build's log.
    {
        const std::filesystem::path data = platform::default_data_folder();
        std::error_code ec;
        std::filesystem::create_directories(data, ec);
        std::filesystem::rename(data / "wildhorserescue.log", data / "wildhorserescue.old.log", ec);
        if (std::FILE* f = std::fopen((data / "wildhorserescue.log").c_str(), "w")) {
            std::fflush(nullptr);
            dup2(fileno(f), 1);
            dup2(fileno(f), 2);
            std::fclose(f);
            std::setvbuf(stdout, nullptr, _IOLBF, 0);
            std::setvbuf(stderr, nullptr, _IONBF, 0);
        }
    }
#endif
    host::announce_build(std::string(game::kTitle).c_str());  // the log's first line (iPadOS: made already)
#if !defined(QILIN_IOS)
    host::report_crashes();  // (the iPad has its own: platform/ios.cpp)
#endif
    host::watch_memory();
    host::g_lifted_function_at = lifted_function_at;
    const qilin::CommandLine command_line(argc, argv);
    argc = command_line.count();
    argv = command_line.values();
    host::raise_through_desktop();  // (Linux: where the player has no right to one)
    host::sched::run_above_background();
    const char* path = nullptr;
    const char* game_dir = nullptr;
    const char* data_dir = nullptr;
    const char* prepare_disk = nullptr;  // --prepare-shaders
    host::save_box::Command saves_command;
    bool any_build = false, mute = false, headless = false, fullscreen = false;
    host::D3dConfig d3d;
    std::string dump_audio;
    uint32_t audio_channels = 0;  // the device's own
    uint32_t ram_mb = host::kRetailRamMb;
    // Strict: an unknown option, a missing value or a number with anything
    // after it is refused, not taken for the game's path or read as zero.
    // After "--", everything is the path.
    bool options = true;
    std::vector<std::string_view> given;  // the options seen, each allowed once
    std::array<bool, 4> pressed{};        // the ports a --press script was given for
    const auto number = [](const char* text, auto& value) {
        const std::string_view input(text);
        const auto [end, error] = std::from_chars(input.data(), input.data() + input.size(), value);
        return !input.empty() && error == std::errc{} && end == input.data() + input.size();
    };
    for (int k = 1; k < argc; ++k) {
        const std::string_view a = argv[k];
        if (options && a == "--") {
            options = false;
            continue;
        }
        if (!options) {
            if (path || a.empty()) {
                std::fprintf(stderr, "qilin_run: expected one game path\n");
                return 2;
            }
            path = argv[k];
            continue;
        }
        constexpr std::array valued = {"--ram-mb", "--game-dir", "--data-dir", "--prepare-shaders", "--dump-audio", "--audio-channels",
                                       "--press", "--press-port", "--dump-frames", "--dump-every", "--frames", "--gpu", "--refresh", "--dump-ms",
                                       "--until-ms", "--export-saves", "--import-saves", "--restore-saves"};
        constexpr std::array switches = {"--mute", "--headless", "--virtual-time", "--fullscreen", "--any-build", "--list-saves"};
        if (a.starts_with('-') && !std::ranges::contains(valued, a) && !std::ranges::contains(switches, a)) {
            std::fprintf(stderr, "qilin_run: unknown option %s\n", argv[k]);
            return 2;
        }
        if (std::ranges::contains(valued, a) &&
            (k + 1 >= argc || std::string_view(argv[k + 1]).starts_with("--") || std::string_view(argv[k + 1]).empty())) {
            // (--press "" too: an empty variable in a script would run with no presses, unsaid.)
            std::fprintf(stderr, "qilin_run: missing value for %s\n", argv[k]);
            return 2;
        }
        // An option given twice: the second used to replace the first, unsaid
        // (--press twice on one port, --frames twice).
        if (a != "--press" && a != "--press-port" && (std::ranges::contains(valued, a) || std::ranges::contains(switches, a))) {
            if (std::ranges::contains(given, a)) {
                std::fprintf(stderr, "qilin_run: %s given twice\n", argv[k]);
                return 2;
            }
            given.push_back(a);
        }
        if (a.empty()) {
            std::fprintf(stderr, "qilin_run: empty game path\n");
            return 2;
        }
        if (a == "--ram-mb" && k + 1 < argc) {
            if (!number(argv[++k], ram_mb) || ram_mb < host::kRetailRamMb || ram_mb > host::kMaxRamMb || ram_mb % 4) {
                std::fprintf(stderr, "qilin_run: --ram-mb takes a multiple of 4 from %u to %u\n", host::kRetailRamMb, host::kMaxRamMb);
                return 2;
            }
        } else if (a == "--game-dir" && k + 1 < argc) {
            game_dir = argv[++k];
        } else if (a == "--data-dir" && k + 1 < argc) {
            data_dir = argv[++k];
        } else if (a == "--prepare-shaders" && k + 1 < argc) {
            prepare_disk = argv[++k];
        } else if (a == "--dump-audio" && k + 1 < argc) {
            dump_audio = argv[++k];
        } else if (a == "--mute") {
            mute = true;
        } else if (a == "--audio-channels" && k + 1 < argc) {
            if (!number(argv[++k], audio_channels) || (audio_channels != 2 && audio_channels != 6)) {
                std::fprintf(stderr, "qilin_run: --audio-channels takes 2 or 6\n");
                return 2;
            }
        } else if (a == "--press" || a == "--press-port") {
            uint32_t port = 0;
            if (a == "--press-port") {
                const std::string_view value = k + 1 < argc ? std::string_view(argv[++k]) : std::string_view();
                if (value.size() != 1 || value.front() < '1' || value.front() > '4') {
                    std::fprintf(stderr, "qilin_run: --press-port takes a controller port from 1 to 4\n");
                    return 2;
                }
                port = uint32_t(value.front() - '1');
            }
            if (k + 1 >= argc || !*argv[k + 1]) {
                std::fprintf(stderr, "qilin_run: controller presses need a script\n");
                return 2;
            }
            if (std::exchange(pressed[port], true)) {
                std::fprintf(stderr, "qilin_run: two scripts for controller port %u: give one\n", port + 1);
                return 2;
            }
            std::string why;
            if (!host::set_input_script(argv[++k], &why, port)) {
                std::fprintf(stderr, "qilin_run: controller script on port %u: %s\n", port + 1, why.c_str());
                return 2;
            }
        } else if (a == "--headless") {
            headless = true;
        } else if (a == "--virtual-time") {
            host::clock::use_virtual();
            mute = true;  // a sound device plays in real time
        } else if (a == "--fullscreen") {
            fullscreen = true;
        } else if (a == "--dump-frames" && k + 1 < argc) {
            d3d.dump_dir = argv[++k];
        } else if (a == "--dump-every" && k + 1 < argc) {
            if (!number(argv[++k], d3d.dump_every) || !d3d.dump_every) {
                std::fprintf(stderr, "qilin_run: --dump-every takes a positive whole number\n");
                return 2;
            }
        } else if (a == "--frames" && k + 1 < argc) {
            if (!number(argv[++k], d3d.max_frames) || !d3d.max_frames) {  // (0 would mean never stopping)
                std::fprintf(stderr, "qilin_run: --frames takes a positive whole number\n");
                return 2;
            }
        } else if (a == "--refresh" && k + 1 < argc) {
            uint32_t hz = 0;
            if (!number(argv[++k], hz) || hz < 24 || hz > 1000) {
                std::fprintf(stderr, "qilin_run: --refresh takes a refresh rate from 24 to 1000 Hz\n");
                return 2;
            }
            d3d.refresh_hz = float(hz);
        } else if (a == "--dump-ms" && k + 1 < argc) {
            if (!number(argv[++k], d3d.dump_ms) || !d3d.dump_ms) {
                std::fprintf(stderr, "qilin_run: --dump-ms takes a positive whole number of milliseconds\n");
                return 2;
            }
        } else if (a == "--until-ms" && k + 1 < argc) {
            if (!number(argv[++k], d3d.until_ms) || !d3d.until_ms) {
                std::fprintf(stderr, "qilin_run: --until-ms takes a positive whole number of milliseconds\n");
                return 2;
            }
        } else if (a == "--gpu" && k + 1 < argc) {
            if (!number(argv[++k], d3d.gpu) || d3d.gpu < 0) {
                std::fprintf(stderr, "qilin_run: --gpu takes a device index (0 or more)\n");
                return 2;
            }
        } else if (a == "--any-build") {
            any_build = true;
        } else if (a == "--list-saves" || a == "--export-saves" || a == "--import-saves" || a == "--restore-saves") {
            using What = host::save_box::Command::What;
            if (saves_command.what != What::None) { qilin::log_error("qilin_run: one of the saves' options at a time\n"); return 2; }
            saves_command.what = a == "--list-saves" ? What::List : a == "--export-saves" ? What::Export : a == "--import-saves" ? What::Import : What::Restore;
            if (saves_command.what != What::List) saves_command.value = argv[++k];
        } else if (!path) {
            path = argv[k];
        } else {
            std::fprintf(stderr, "qilin_run: two game paths, %s and %s: give one (an extracted disc's folder, or its default.xbe)\n", path,
                         argv[k]);
            return 2;
        }
    }
    if (d3d.dump_every > 1 && d3d.dump_dir.empty()) {
        std::fprintf(stderr, "qilin_run: --dump-every goes with --dump-frames DIR\n");
        return 2;
    }
    if (d3d.dump_ms && (d3d.dump_dir.empty() || d3d.dump_every > 1)) {
        std::fprintf(stderr, "qilin_run: --dump-ms goes with --dump-frames DIR, without --dump-every\n");
        return 2;
    }
    host::save_box::set_title(0x5655002A, "wild-horse-rescue");
    if (saves_command.what != host::save_box::Command::What::None)
        return host::save_box::run(saves_command, qilin::long_folder(data_dir ? qilin::native_path(data_dir) : platform::default_data_folder()));
    if (!path) {
        std::fprintf(stderr,
                     "usage: qilin_run [--ram-mb N] [--game-dir DIR] [--data-dir DIR] [--dump-audio FILE.wav] [--mute] [--audio-channels 2|6]\n"
                     "                 [--headless] [--fullscreen] [--dump-frames DIR [--dump-every N]] [--frames N] [--press SCRIPT] [--press-port N SCRIPT] [--virtual-time] [--gpu N] [--any-build] <game>\n"
                     "                 [--refresh HZ] [--dump-ms MS] [--until-ms MS]\n"
                     "       qilin_run --list-saves | --export-saves FILE | --import-saves FILE | --restore-saves N  [--data-dir DIR]\n"
                     "  <game>           an extracted disc's folder, or its default.xbe\n"
                     "  --ram-mb N       guest RAM in MB (%u by default, as the retail Xbox)\n"
                     "  --game-dir DIR   the extracted disc (default: default.xbe's directory)\n"
                     "  --data-dir DIR   the hard disk: saves and caches (default: %s)\n"
                     "  --prepare-shaders DIR  play the start by itself, without a window or sound and on the empty folder DIR as the\n"
                     "                   hard disk, so that a first start finds its shaders made: for 14 seconds at the most (the\n"
                     "                   launcher's, after a build)\n"
                     "  --dump-audio FILE.wav  write everything the mixer plays there\n"
                     "  --mute           no sound output (--dump-audio still writes)\n"
                     "  --audio-channels 2 or 6 (5.1); by default 5.1 where the sound device has six or more speakers\n"
                     "  --headless       no window and no sound device (frames are still drawn, for --dump-frames)\n"
                     "  --fullscreen     start full screen\n"
                     "  --dump-frames DIR  write each frame shown there as frame_NNNNN.png\n"
                     "  --dump-every N   with --dump-frames, only every Nth frame\n"
                     "  --frames N       stop after N frames\n"
                     "  --press SCRIPT   controller presses on port 1 by frame: FRAME:BUTTONS[/FRAMES],... (e.g. 2100:start/8,2400:lu/60);\n"
                     "                   ms:TIME:BUTTONS[/MS],... times them in milliseconds instead\n"
                     "  --press-port N SCRIPT  the same for controller port N (1 to 4)\n"
                     "  --virtual-time   time moves as the game runs, not by the host's clock: a run goes the same way\n"
                     "                   every time, however fast the host (for --press scripts; no sound device)\n"
                     "  --refresh HZ     the display's refresh rate (24 to 1000) where there is no window, and in virtual time,\n"
                     "                   which then paces by the frame rate setting at it (else the console's 60 Hz)\n"
                     "  --dump-ms MS     with --dump-frames, the first frame shown at or after each MS of the run's clock,\n"
                     "                   as frame_tNNNNNNNms.png at the render resolution: runs at different frame rates compare\n"
                     "                   picture for picture\n"
                     "  --until-ms MS    stop after MS of the run's clock (from the first frame)\n"
                     "  --gpu N          the Vulkan device to draw with, by index (default: the best)\n"
                     "  --any-build      run an executable that is not the supported build\n"
                     "  --list-saves     the saves, and the backups made of them\n"
                     "  --export-saves FILE.zip  all of them in one file, to keep or to take to another computer\n"
                     "  --import-saves FILE.zip  put in place the saves of such a file, or of a folder; the ones there are backed up first\n"
                     "  --restore-saves N  the same from backup N of --list-saves\n",
                     host::kRetailRamMb, qilin::utf8_path(platform::default_data_folder()).c_str());
        return 2;
    }
    // The hard disk of --prepare-shaders: an empty folder that isn't the player's data folder.
    if (prepare_disk) {
        const std::filesystem::path player = data_dir ? qilin::native_path(data_dir) : platform::default_data_folder();
        const std::filesystem::path disk = qilin::native_path(prepare_disk);
        std::error_code ec;
        if (!std::filesystem::is_directory(disk, ec) || !std::filesystem::is_empty(disk, ec) || ec || std::filesystem::equivalent(disk, player, ec)) {
            std::fprintf(stderr, "qilin_run: --prepare-shaders takes an empty folder that isn't the data folder\n");
            return 2;
        }
        if (std::ranges::contains(pressed, true) || d3d.max_frames || d3d.until_ms || !d3d.dump_dir.empty()) {
            std::fprintf(stderr, "qilin_run: --prepare-shaders goes without --press, --frames, --until-ms and --dump-frames\n");
            return 2;
        }
        if (std::filesystem::exists(player / "selftest.txt", ec)) {
            std::printf("qilin_run: a test run waits in the data folder: nothing is made ready before it\n");
            return 0;
        }
        std::string why;
        if (!host::set_input_script(kPrepareInput, &why, 0)) {
            std::fprintf(stderr, "qilin_run: --prepare-shaders: %s\n", why.c_str());
            return 2;
        }
        headless = mute = true;
        host::clock::use_virtual();
        d3d.max_frames = kPrepareFrames;
        // (Of the launcher's 18 seconds, with time left to write the caches.)
        try {
            std::thread([] {
                std::this_thread::sleep_for(std::chrono::seconds(14));
                host::ask_quit();
            }).detach();
        } catch (const std::system_error&) {  // (no thread to be had: the launcher ends it)
        }
    }
    // The executable, and that it is the one the lifted code was made from.
    if (is_disc_image(path)) {
        std::fprintf(stderr, "qilin_run: %s is a disc image: the runtime reads an extracted disc (qilin extract <image> --out <folder>)\n", path);
        return 2;
    }
    auto file = load_game_executable(path);
    qilin::start_step("the game's program read");
    if (!file) {
        std::fprintf(stderr, "qilin_run: %s\n", file.error().c_str());
        return 2;
    }
    // The lift records the SHA-256 of what it lifted (gen/build.cpp): the
    // pinned USA build, or a release lifted unchecked (build.hpp's kBuilds,
    // named in kBuildName). A lift made with --any-build (no name) runs only
    // with --any-build here too, without the game's replacements.
    const std::string hash = sha256_hex(*file);
    const bool supported = gen::kBuildName[0] && hash == gen::kBuildSha256;
    if (!supported && !any_build) {
        const std::string lifted =
            gen::kBuildName[0] ? std::string(game::kTitle) + " (" + gen::kBuildName + ")" : std::string("an executable lifted with --any-build");
        std::fprintf(stderr,
                     "qilin_run: this is not the build the game was made from, %s: its SHA-256 is %s, not %s "
                     "(give that release's disc folder, build the game again from this one, or --any-build to run it anyway, for "
                     "testing: without this game's replacements, window or sound)\n",
                     lifted.c_str(), hash.c_str(), gen::kBuildSha256);
        return 4;
    }
    std::filesystem::path disc = game_dir ? qilin::native_path(game_dir)
                                 : std::filesystem::is_directory(qilin::native_path(path)) ? qilin::native_path(path)
                                                                                       : qilin::native_path(path).parent_path();
    if (disc.empty()) disc = ".";
    // A --game-dir that isn't a folder would only show when the game first
    // opens a file from it, as that file missing: said here instead, before
    // the window and the sound device are opened.
    if (std::error_code ec; !std::filesystem::is_directory(disc, ec)) {
        std::fprintf(stderr, "qilin_run: the disc folder %s isn't a folder%s%s\n", qilin::utf8_path(disc).c_str(), ec ? ": " : "",
                     ec ? ec.message().c_str() : "");
        return 2;
    }
    if (!d3d.dump_dir.empty()) {
        std::error_code error;
        std::filesystem::create_directories(qilin::native_path(d3d.dump_dir), error);
        if (error) {
            std::fprintf(stderr, "qilin_run: can't make the frame folder: %s\n", error.message().c_str());
            return 2;
        }
    }
    auto loaded = Xbe::parse(*file);
    if (!loaded) {
        std::fprintf(stderr, "qilin_run: %s: %s\n", path, loaded.error().c_str());
        return 2;
    }
    const Xbe& xbe = *loaded;
    // What the lift found in this build: its XDK symbols and the addresses
    // the runtime hooks or calls by name (gen/build.cpp), before anything
    // registers by them.
    {
        std::vector<host::XdkSymbol> symbols;
        for (size_t k = 0; k < gen::kXdkSymbolCount; ++k)
            symbols.push_back({gen::kXdkSymbols[k].address, gen::kXdkSymbols[k].library, gen::kXdkSymbols[k].name});
        std::vector<host::BuildAddress> addresses;
        for (size_t k = 0; k < gen::kBuildAddressCount; ++k) addresses.push_back({gen::kBuildAddresses[k].name, gen::kBuildAddresses[k].address});
        host::set_build_tables(std::move(symbols), std::move(addresses));
    }
    host::set_memory_map(host::MemoryMap{ram_mb << 20});
    const host::MemoryMap& mm = host::memory_map();
    if (xbe.image_end() > mm.stack_bottom()) {
        std::fprintf(stderr, "qilin_run: the image ends at %08X, inside the stack\n", xbe.image_end());
        return 2;
    }

    // Guest RAM, with the image at its base address.
    // Mapped at 0 and at the kernel's two windows onto it; pages the guest
    // never touches cost nothing. The mapping lasts until the process exits.
    std::string ram_error;
    uint8_t* const ram_base = host::map_guest_ram(mm.ram_size, &ram_error);
    if (!ram_base) {
        std::fprintf(stderr, "qilin_run: can't set up %u MB of guest RAM: %s\n", ram_mb, ram_error.c_str());
        return 2;
    }
    struct {
        uint8_t* p;
        uint8_t* get() const { return p; }
    } ram{ram_base};
    std::memcpy(ram.get() + xbe.base, xbe.image().data(), xbe.image().size());
    rt::Context c{};
    c.mem = ram.get();
    c.mem_size = rt::kVirtualLimit;  // RAM, then the title's virtual memory
    const rt::Mem m{c.mem, c.mem_size};
    // Sections not marked preload stay unloaded until XeLoadSection, as the
    // kernel's loader leaves them: keep their file data and clear their memory.
    {
        std::vector<host::DemandSection> demand;
        const uint32_t headers = xbe.u32(xbe.base + 0x120);
        for (size_t i = 0; i < xbe.sections.size(); ++i) {
            const XbeSection& s = xbe.sections[i];
            host::DemandSection d{headers + 56 * uint32_t(i), s.va, s.vsize, {}};
            if (s.preload()) {
                // Loaded at boot: the kernel's loader counts it loaded once, and its first and last pages shared.
                host::preload_section(c, d.header);
            } else {
                d.bytes.assign(ram.get() + s.va, ram.get() + s.va + s.rsize);
                std::memset(ram.get() + s.va, 0, s.vsize);
            }
            demand.push_back(std::move(d));
        }
        host::set_demand_sections(std::move(demand));
    }

    // Kernel imports: a function's thunk slot keeps 0x80000000 | ordinal, which
    // rt::call_unlifted recognises; a variable's slot gets the address of a
    // zeroed 256-byte object in the kernel data area.
    uint32_t data_slot = mm.kernel_data();
    for (size_t i = 0; i < xbe.kernel_imports.size(); ++i) {
        const uint32_t ordinal = xbe.kernel_imports[i];
        const host::KernelExport* e = host::kernel_export(ordinal);
        const uint32_t slot = xbe.kthunk + 4 * uint32_t(i);
        if (e && e->data) {
            rt::st32(m, slot, data_slot, 0);
            host::init_kernel_data(c, ordinal, data_slot);
            data_slot += 256;
        } else {
            rt::st32(m, slot, host::kernel_addr(ordinal), 0);
        }
    }
    // Read-only data (.rdata with the thunks just filled, DOLBY): read-only
    // from now on. `qilin lift` folds the x87 constants it reads there
    // (lifter.cpp, read_only: preloaded, neither writable nor code), so a
    // write would leave the lifted code out of step with memory; the
    // console has no such protection, so if the game ever wrote there, the
    // run stops at the write, naming it, rather than going on wrong.
    for (const XbeSection& s : xbe.sections) {
        if (!s.preload() || s.writable() || s.code) continue;
        std::string why;
        if (!host::protect_guest_pages(s.va, s.vsize, &why)) {
            std::fprintf(stderr, "qilin_run: can't make %s read-only: %s\n", s.name.c_str(), why.c_str());
            return 2;
        }
    }

    // Code regions, for naming what the game calls: .text's as the lift found them.
    std::vector<host::Region> regions;
    for (size_t k = 0; k < gen::kBuildRegionCount; ++k)
        regions.push_back({gen::kBuildRegions[k].lo, gen::kBuildRegions[k].hi, gen::kBuildRegions[k].name});
    for (const auto& s : xbe.sections)
        if (s.code && (s.name != ".text" || gen::kBuildRegionCount == 0)) regions.push_back({s.va, s.va + s.vsize, s.name});
    host::set_regions(std::move(regions));

    // RAM between the image and the main stack, for contiguous memory.
    host::vm().init(c.mem, (xbe.image_end() + 0xFFFFu) & ~0xFFFFu, mm.stack_bottom() & ~0xFFFFu);
    // And the title's virtual memory, above it.
    host::virtual_memory().init(c.mem, mm.ram_size, rt::kVirtualLimit, true);

    host::register_kernel();
    if (supported) {
        host::register_game_natives();
        // The settings (wildhorserescue.ini in the data folder): written with the defaults the first time.
        const std::filesystem::path data_folder = data_dir ? qilin::native_path(data_dir) : platform::default_data_folder();
        // (Before the first start none are written: that start would not be known for one.)
        std::error_code first_ec;
        // What may have to be said before the menu is there, or as the game stops, in the player's language.
        if (!headless) qilin::text::choose_language(platform::menu_language_in(data_folder));
        static platform::Settings settings =
            prepare_disk && std::filesystem::symlink_status(platform::settings_file(data_folder), first_ec).type() == std::filesystem::file_type::not_found
                ? platform::default_settings()
                : platform::load_settings(data_folder);
        // One copy of the game at a time on the data folder (a second
        // double-click, a shortcut while the launcher's copy runs): two would
        // write over each other's saves and settings.
        if (std::string note; !platform::lock_folder(data_folder, "qilin_run.lock", 3000, &note)) {
            std::error_code note_ec;
            tell_player("Barbie Horse Adventures: Wild Horse Rescue is already running with the data folder " +
                            qilin::utf8_path(std::filesystem::absolute(data_folder, note_ec)) +
                            ". Close it first: two copies would write over each other's saves and settings.", headless);
            return 5;
        } else if (!note.empty()) {
            std::printf("qilin_run: %s\n", note.c_str());
        }
        // What a crash or a power cut in the middle of a write left (the
        // settings, the pipeline cache): the folder is this run's alone now.
        if (const size_t stale = platform::remove_stale_temporaries(data_folder))
            std::printf("qilin_run: removed %zu unfinished temporary file%s left in the data folder by an earlier run\n", stale,
                        stale == 1 ? "" : "s");
        // A run the player looks at (not a test's).
        if (!headless && !d3d.max_frames && !d3d.until_ms) {
            host::begin_start(data_folder);
            if (const std::string report = host::take_crash_report(data_folder); !report.empty()) {
                qilin::log_out("qilin_run: the run before this one crashed or stopped: its report is %s in the data folder\n", report.c_str());
                d3d.first_notice = "The game stopped by itself the last time. Its report, for the project's page: crash-report.txt in the data folder.";
            }
            host::keep_crash_report(data_folder);
        }
        if (!headless || qilin::start_steps()) gfx::load_driver_ahead();  // (while the game is read and the window made)
        host::log_computer();
        // No settings yet: the game's text in the computer's own language (the disc has these six).
        if (settings.first_start && !headless && !d3d.max_frames && !d3d.until_ms) {
            const int own = qilin::host::players_language({"", "en", "", "de", "fr", "es", "it", "nl"}, [](unsigned) { return true; });
            if (own > 0 && uint32_t(own) != settings.language) {
                settings.language = uint32_t(own);
                platform::save_settings(data_folder, settings);
            }
        }
        host::log_settings(settings);
        fullscreen = fullscreen || settings.fullscreen;
#if defined(__linux__) && !defined(__ANDROID__)
        // Steam's game mode (gamescope) shows every window over the whole screen: a smaller one was drawn
        // small and enlarged, blurred.
        fullscreen = fullscreen || (!headless && platform::Window::in_game_mode());
#endif
        if (!audio_channels) audio_channels = settings.channels;
        // The game's text language (game_hooks.cpp), and the console's.
        host::set_console_language(settings.language);
        // The picture's shape: 4:3, or wider with the game's cameras widened (aspect.cpp).
        const float aspect = host::game_aspect_ratio(platform::aspect_ratio(settings, headless ? 0.0f : platform::Window::main_screen_aspect()));
        host::set_game_aspect(m, aspect, false);
        host::set_game_draw_distance(m, settings.draw_distance, false);
        host::set_field_of_view(m, settings.field_of_view, false);
        d3d.settings = &settings;
        d3d.settings_folder = qilin::utf8_path(data_folder);
        // The window: where there's no display, the game still runs and draws.
        static std::unique_ptr<platform::Window> window;
        if (!headless) {
            std::string why;
            window = platform::Window::create(std::string(game::kTitle).c_str(), uint32_t(std::lround(480.0f * aspect)), 480, fullscreen, &why,
                                              false, data_folder / "window.txt");  // where the player left it (window_place.hpp)
            // Without one there's no input, menu or way to close it: the game
            // ran on unseen, with sound, until ended in the task manager. A
            // run that stops by itself (--frames) goes on as --headless does.
            if (!window && !d3d.max_frames) {
                tell_player("The game's window can't be opened (" + why + "). Check the graphics driver supports Vulkan 1.3.", false);
                return 3;
            }
            if (!window) {
                std::printf("qilin_run: no window (%s); running headless\n", why.c_str());
                headless = true;
            }
        }
        // Controllers, read through the window's events; without a window, none.
        static std::unique_ptr<platform::Input> input;
        if (window) {
            input = std::make_unique<platform::Input>();
            input->start();
            host::at_stop([] { input->stop_rumble(); });  // a stop at an error stops the motors too
            input->add_mappings(data_folder / "gamecontrollerdb.txt");  // the player's own, for controllers SDL doesn't know
            input->set_keys(settings.keys);
            input->set_pad(settings.pad);
            input->set_rumble(settings.rumble);
        }
        d3d.window = window.get();
        d3d.input = input.get();
        host::register_xinput(input.get());
        // Outside the partitions, so the game's disk never sees it.
        d3d.pipeline_cache = qilin::utf8_path(data_folder / "vulkan_pipelines.cache");
        qilin::start_step("the settings, the window and the controllers");
        host::register_d3d(d3d);
        // Sound: the mixer's output to the playback device the settings name
        // (or the system's default), unless asked not to. A device that fails
        // to open, or goes away, is tried again each second while mixing.
        static std::unique_ptr<platform::AudioOut> sound;
        if (!headless && !mute) {
            sound = std::make_unique<platform::AudioOut>();
            sound->select_latency(settings.sound_latency);
            sound->start(audio::kOutputRate, audio_channels, settings.sound_device);
        }
        host::set_audio_surround(sound && sound->channels() == 6);
        qilin::start_step("the sound device");
        host::register_dsound(dump_audio, sound.get());
    }
    std::filesystem::path data = data_dir ? qilin::native_path(data_dir) : platform::default_data_folder();
    // Whole paths: a relative one (default.xbe given from the disc's own
    // folder, or "disc" from a script's) made the drive's root a path with
    // no parent, and the game's open of the disc's root failed as if the
    // folder weren't there.
    if (std::error_code ec; disc.is_relative()) {
        if (auto whole = std::filesystem::absolute(disc, ec); !ec) disc = whole;
    }
    if (std::error_code ec; data.is_relative()) {
        if (auto whole = std::filesystem::absolute(data, ec); !ec) data = whole;
    }
    // A test run (selftest.txt, which the Direct3D side plays) gets a hard
    // disk of its own, empty each time: the player's saves aren't touched,
    // and the run starts the same way every time.
    if (prepare_disk) {
        std::error_code ec;
        data = std::filesystem::absolute(qilin::native_path(prepare_disk), ec);
    } else if (std::error_code ec; std::filesystem::exists(data / "selftest.txt", ec)) {
        data /= "selftest-disk";
        std::filesystem::remove_all(data, ec);
        std::filesystem::create_directories(data, ec);
    }
    data = qilin::long_folder(data);  // (the save history's names add well over a hundred characters)
    // With a window, the disc's files are read through once in the background (kernel_io.cpp, warm_disc);
    // a headless run (a test, virtual time) reads only what the game does.
    // No more of them than a third of the computer's memory.
    const int memory_mb = SDL_GetSystemRAM();
    host::register_kernel_io({disc, data, !headless || std::getenv("QILIN_WARM_DISC"), memory_mb > 0 ? uint64_t(memory_mb) * (1u << 20) / 3 : UINT64_MAX,
                              prepare_disk ? std::filesystem::path() : (data_dir ? qilin::native_path(data_dir) : platform::default_data_folder()) / "mods"});
    std::printf("qilin_run: disc %s, hard disk %s\n", qilin::utf8_path(disc).c_str(), qilin::utf8_path(data).c_str());
    if (!prepare_disk)
        if (const std::string why = host::save_box::back_up_at_start(data); !why.empty())
            qilin::log_error("qilin_run: no backup of the saves was made at this start: %s\n", why.c_str());

    host::catch_quit_requests(!headless);
    if (!headless) host::watch_session_end();

    // The first thread: its information block (fs:[0] = end of the exception
    // chain) and the x87 control word the kernel starts a thread with. The
    // kernel puts the thread's TLS block at the top of its stack, below
    // StackBase, and starts the stack under it.
    const uint32_t tls = tls_size(m, xbe.tls_addr);
    host::init_main_thread(c, mm.kpcr(), mm.kthread(), mm.stack_top(), host::MemoryMap::kStackSize, tls);
    // Before init_main, which copies these registers as the starting state of
    // every thread created later and of DPCs: the kernel starts each thread
    // with this control word (all exceptions masked, 53-bit precision).
    c.fpcw = 0x027F;
    host::sched::init_main(c, mm.kthread(), host::call_guest);
    c.esp = (mm.stack_top() - tls) & ~15u;
    push(c, host::kReturnSentinel);
    host::set_current(&c);

    qilin::start_step("the disc, the hard disk and the game's memory");
    std::printf("qilin_run: %u MB of guest RAM, %zu replacements registered; calling the entry point at %08X\n", ram_mb, host::hle_count(),
                xbe.entry);
    std::fflush(stdout);
    rt::call(c, xbe.entry);
    if (c.ret_to != host::kReturnSentinel) rt::trap(xbe.entry, "the entry point returned somewhere else");
    std::printf("qilin_run: the entry point returned %u\n", c.eax);
    std::fflush(stdout);
    // On the console the kernel's start-up thread ends here and the threads
    // the entry point created (XAPI's: the title's main thread) carry on.
    // This thread is the host's first, which the window's events belong to
    // (macOS), so it stays: it gives the processor up for good, waking only
    // to do the host's housekeeping. QILIN_EXIT_AFTER_ENTRY=1 ends the
    // process instead (the test programs, which create no thread).
    if (const char* v = std::getenv("QILIN_EXIT_AFTER_ENTRY"); v && *v && *v != '0') { host::shutdown_player(); std::_Exit(0); }
    for (;;) {
        host::sched::sleep_until(host::clock::now() + std::chrono::milliseconds(10));
        host::idle(c);
    }
}

#if defined(QILIN_IOS)
namespace {

// The game's data: on iPadOS there's no command line, so it's the one
// extracted disc folder (holding default.xbe) in the app's Documents, where
// the Mac app's "Play on iPad" copies it (Documents/<the folder's name>) and
// the Files app shows it (On My iPad, Wild Horse Rescue). None, or more than
// one: a message saying what to do, and "Check again". Empty in the self test.
std::string disc_folder_in_documents() {
    for (;;) {
        const std::vector<std::filesystem::path> found = platform::ios::disc_folders();
        if (found.size() == 1) return qilin::utf8_path(found[0]);
        std::string text;
        if (found.empty()) {
            text = "No game data here yet. Wild Horse Rescue is built from your own disc: put the folder you extracted it into "
                   "(the one holding default.xbe and the Packages and Video folders) in this app's folder. The Mac app's "
                   "\"Play on iPad\" copies it there; or use the Files app (On My iPad, Wild Horse Rescue). Then press Check again.";
        } else {
            text = "There's more than one game folder in this app's folder:";
            for (const auto& f : found) text += " " + qilin::utf8_path(f.filename()) + ",";
            text.back() = '.';
            text += " Leave only one there (the Files app: On My iPad, Wild Horse Rescue), then press Check again.";
        }
        if (platform::ios::self_test()) {
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: no game data: %s\n", text.c_str());
            return {};
        }
        if (!platform::ios::ask(found.empty() ? "No game data" : "More than one game folder", text.c_str(), "Check again", "Quit"))
            std::_Exit(0);
    }
}

// The self test's look at the guest's address space, which the game makes
// first thing: 4 GB reserved, RAM at 0 and at the kernel's two windows (the
// Mach memory entry guest_ram.cpp maps on iOS), a byte written through each
// seen through the others, in RAM's first and last pages; and a page of the
// virtual memory above RAM committed, written and freed. Through a volatile
// pointer: the compiler knows nothing of two addresses being one page, and
// with a plain one it answered the comparisons itself, from the last value
// it had stored at each address (the first three runs of this test in CI
// failed that way, whatever the mapping).
bool self_test_memory() {
    std::string why;
    const uint32_t ram = host::kRetailRamMb << 20;
    volatile uint8_t* const base = host::map_guest_ram(ram, &why);
    if (!base) {
        std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: %s\n", why.c_str());
        return false;
    }
    const uint64_t views[3] = {0, rt::kRamCachedAlias, rt::kRamWriteCombinedAlias};
    uint8_t value = 0x5A;
    for (const uint32_t at : {uint32_t(0x1234), ram - 0x1234})
        for (const uint64_t written : views) {
            base[written + at] = ++value;
            for (const uint64_t read : views)
                if (base[read + at] != value) {
                    std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: a write at %08llX isn't seen at %08llX\n",
                                 static_cast<unsigned long long>(written + at), static_cast<unsigned long long>(read + at));
                    return false;
                }
        }
    const uint32_t above = ram + 0x100000;
    host::commit_guest_pages(above, 0x1000);
    base[above] = value;
    if (base[above] != value) {
        std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: a committed page of the virtual memory doesn't keep a write\n");
        return false;
    }
    host::free_guest_pages(above, 0x10000);
    std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: 4 GB reserved, %u MB of RAM at 3 addresses\n", host::kRetailRamMb);
    return true;
}

// The self test's second half (CI, in the Simulator): the window, MoltenVK's
// device and a few frames presented, as the game's renderer makes them.
int self_test_display() {
    std::string why;
    std::unique_ptr<platform::Window> window = platform::Window::create(std::string(game::kTitle), 640, 480, true, &why);
    if (!window) {
        std::fprintf(stderr, "QILIN_IOS_SELFTEST: no window: %s\n", why.c_str());
        return 1;
    }
    platform::Window* w = window.get();
    gfx::Config gc;
    gc.surface.instance_extensions = w->vulkan_instance_extensions();
    gc.surface.loader = w->vulkan_loader();
    gc.surface.create = [w](void* instance, std::string* error) { return w->create_surface(instance, error); };
    gc.surface.size = [w](uint32_t* pw, uint32_t* ph) { w->pixel_size(pw, ph); };
    std::unique_ptr<gfx::Renderer> renderer = gfx::Renderer::create(gc, &why);
    if (!renderer) {
        std::fprintf(stderr, "QILIN_IOS_SELFTEST: no renderer: %s\n", why.c_str());
        return 1;
    }
    std::fprintf(stderr, "QILIN_IOS_SELFTEST: drawing with %s\n", renderer->device_name().c_str());
    static const float grey[4] = {0.2f, 0.2f, 0.2f, 1.0f};
    for (int frame = 0; frame < 60; ++frame) {
        w->pump();
        if (w->quit_requested()) {
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: the window was closed at frame %d\n", frame);
            break;
        }
        if (frame < 3 || frame % 20 == 0) std::fprintf(stderr, "QILIN_IOS_SELFTEST: frame %d\n", frame);
        renderer->clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth, grey, 1.0f, 0);
        renderer->present();
    }
    std::fprintf(stderr, "QILIN_IOS_SELFTEST: passed\n");
    std::fflush(nullptr);
    std::_Exit(0);  // what a quit does: no teardown
}

std::string g_program, g_folder;
char* g_args[3];

}  // namespace

int main(int argc, char** argv) {
    host::announce_build(std::string(game::kTitle).c_str());  // log.txt's first line once start has made it the output
    platform::ios::start();
    std::printf("qilin_run: %s for iPadOS; data folder %s\n", std::string(game::kTitle).c_str(),
                qilin::utf8_path(platform::default_data_folder()).c_str());
    g_folder = disc_folder_in_documents();
    if (platform::ios::self_test()) {
        // On a stack of the game's size, switched to as the game's start-up is (below).
        platform::ios::log_endings();
        platform::ios::run_on_big_stack([](void*) { return self_test_memory() ? self_test_display() : 1; }, nullptr, size_t(16) << 20);
        // (A pass ends the program itself. Returning would leave UIKit's app running.)
        std::fprintf(stderr, "QILIN_IOS_SELFTEST: ended by a failed check\n");
        std::fflush(nullptr);
        std::_Exit(1);
    }
    g_program = argc > 0 && argv[0] ? argv[0] : "qilin_run";
    g_args[0] = g_program.data(), g_args[1] = g_folder.data(), g_args[2] = nullptr;
    // On a stack as large as Windows gives the desktop game's main thread
    // (iOS gives the main thread 1 MB): the start-up runs lifted code here,
    // and the thread stays to pump SDL's events (UIKit's run loop).
    const int code = platform::ios::run_on_big_stack([](void*) {
        try {
            return qilin_run_main(2, g_args);
        } catch (const std::exception& e) {  // nothing may be thrown past the stack's switch
            std::fprintf(stderr, "qilin_run: %s\n", e.what());
        } catch (...) {
            std::fprintf(stderr, "qilin_run: an exception nobody caught\n");
        }
        return 70;
    }, nullptr, size_t(16) << 20);
    std::fflush(nullptr);
    if (code != 0) {
        const std::string text = "The game couldn't start (code " + std::to_string(code) + "): the log says why.";
        platform::ios::show_fatal(text.c_str());
    }
    std::_Exit(code);
}
#endif
