// Native code the lifted game runs before or after some of its own
// functions (game.hpp's conventions, before_entry and after_return): where an
// enhancement adjusts what the game's code passes or computed.
#include <bit>
#include <cstdlib>
#include <utility>

#include "log.hpp"

#include "console_save.hpp"
#include "held_save.hpp"
#include "host.hpp"

namespace qilin::host {
namespace {

// The game's language. This US build always sets 10, us (in its list at
// 0x24BE98: uk, f, d, e, it, nl, sw, fin, n, dk, us, jp, …), though the disc
// carries the string tables d, e, f, it, nl and uk too. 0x321C0 (from
// 0xE9BCE) sets it: the string table's package, packages\strings\stbl_<l>,
// the engine's language for its localised files (0x35AB0, 0x116590) and the
// game's object's (+0x80). The settings' language (the console's,
// XC_LANGUAGE) goes in as its argument, as a European disc's language
// selection would set it. The one file that then asks for this disc lacks,
// the German loading screen, has the US one stand in (game_native.cpp).
uint32_t string_table(uint32_t console_language) {
    switch (console_language) {
        case 3: return 2;   // German: stbl_d
        case 4: return 1;   // French: stbl_f
        case 5: return 3;   // Spanish: stbl_e
        case 6: return 4;   // Italian: stbl_it
        case 7: return 5;   // Dutch: stbl_nl (no language of the console's: the kernel says English)
        default: return 10;  // English: stbl_us, as the game asks
    }
}

// 0x321C0's argument, from 0xE9BCE.
void package_begins(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    if (rt::ld32(m, c.esp, 0) != 0xE9BD3u) return;
    if (rt::ld32(m, c.esp + 4, 0) != 10u) rt::trap(build_address("package begins"), "the string table's language isn't the 10 this build passes");
    rt::st32(m, c.esp + 4, string_table(text_language()), 0);
}

// 0x33720, the game's frame (thiscall, from its main loop at 0x34622): it
// waits, sleeping, while the frames a second since the last are over the
// limit at +0x6C (60.0, set at 0x33458), then keeps the step, 60 over that
// rate, at +0x70 (1 at 60 frames a second, 0.5 at 120) for the updates. The
// limit held the game at 60 frames a second at any display rate; it is set
// here by the frame rate setting (game_frame_limit), each frame, so the
// setting can change while the game runs. A limit that is neither the
// game's own nor ours (another use of the object) is left alone.
uint32_t g_game = 0;  // the game's object, 0x33720's this: its step at +0x70

// QILIN_PLACE=T:X,Y,Z[;T:X,Y,Z...]: the player's horse put there at T ms of the
// script's clock (docs/runtime.md: to look at places a press script would take
// minutes to ride to). The player is found by its table of functions
// (0x21C1E0), the horse at its +0x1824, moved as the game moves it (0x89510).
void place_player(rt::Context& c) {
    static const char* next = std::getenv("QILIN_PLACE");
    if (!next || !*next) return;
    char* end = nullptr;
    const unsigned long long at = std::strtoull(next, &end, 10);
    if (script_elapsed_ms() < 0 || uint64_t(script_elapsed_ms()) < at || *end != ':') return;
    float to[4] = {0, 0, 0, 1};
    for (int i = 0; i < 3; ++i) to[i] = std::strtof(end + 1, &end);
    next = *end == ';' ? end + 1 : nullptr;
    const rt::Mem m{c.mem, c.mem_size};
    for (uint32_t a = 0x2E8000; a < memory_map().ram_size - 0x1A00; a += 4) {
        if (rt::ld32(m, a, 0) != 0x21C1E0) continue;
        const uint32_t horse = rt::ld32(m, a + 0x1824, 0);
        if (horse < 0x2E8000 || horse >= memory_map().ram_size - 0x1A00 || rt::ld32(m, horse + 0x18C, 0) < 0x2E8000) continue;
        const rt::Context before = c;
        c.esp -= 0x40;
        const uint32_t where = c.esp + 0x20;
        for (uint32_t i = 0; i < 4; ++i) rt::st32(m, where + 4 * i, std::bit_cast<uint32_t>(to[i]), 0);
        c.ecx = horse;
        call_guest(c, 0x89510, {where});
        c.eax = before.eax, c.ecx = before.ecx, c.edx = before.edx, c.esp = before.esp;
        qilin::log_out("qilin_run: player %08X, horse %08X put at %.1f, %.1f, %.1f\n", a, horse, double(to[0]), double(to[1]), double(to[2]));
        return;
    }
    qilin::log_out("qilin_run: QILIN_PLACE: nobody is riding\n");
}

// The save library's state (0x2AE4DC), looked at each frame.
constexpr uint32_t kSaveState = 0x2AE4DC;

void frame_begins(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    static console_save::CorruptSeen corrupt;
    if (corrupt(rt::ld32(m, kSaveState, 0)))
        saves::unread_saves().say_of_save("This save is damaged, so the game can't load it.\n"
                                          "Earlier states of your saves are kept: settings menu, \"At the next start\".");
    place_player(c);
    const uint32_t game = g_game = c.ecx;
    const auto as_float = [](uint32_t bits) { return std::bit_cast<float>(bits); };
    const float limit = as_float(rt::ld32(m, game + 0x6C, 0));
    if (limit != 60.0f && limit != 1000.0f) return;
    rt::st32(m, game + 0x6C, std::bit_cast<uint32_t>(game_frame_limit()), 0);
    const float step = as_float(rt::ld32(m, game + 0x70, 0));
    if (step > 0.0f && step < 1000.0f) set_game_step(step);
}

// 0xF7150, the engine's controller update (cdecl, its frame's seconds as
// its argument): each button's held and released times (+0x2C and +0x30 of
// its record) grow by that each frame. Every caller passes 1/60 (0x30570
// from the game's frame, 0x2C9A4, 0x30A8B, 0x114F6A), so above 60 frames a
// second a hold counted as twice as long at 120 Hz. The step of the frame
// (the game's object's, set before its update calls this) gives the
// frame's real share, at most 1/60: at or below 60 frames a second, as on
// the console, the argument is left as it is.
void input_update(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    constexpr uint32_t kSixtieth = 0x3C888889u;  // 1/60 as a float
    if (!g_game || rt::ld32(m, c.esp + 4, 0) != kSixtieth) return;
    const float step = std::bit_cast<float>(rt::ld32(m, g_game + 0x70, 0));
    if (!(step > 0.0f && step < 1.0f)) return;
    rt::st32(m, c.esp + 4, std::bit_cast<uint32_t>(step * std::bit_cast<float>(kSixtieth)), 0);
}

// XCalculateSignatureEnd (0xEF856: the signature's handle, where to put it),
// called for a save being loaded from 0x12989D: what it worked out is then
// compared with the signature in the slot's copy of the header (0x2B153C, 0x50
// bytes a slot, the slot's number at 0x2BE9F4). One of an Xbox's
// (console_save.hpp) gets this computer's there, so the game takes the save.
constexpr uint32_t kLoadReturn = 0x1298A2, kSlot = 0x2BE9F4, kHeaders = 0x2B153C, kSlotSize = 0x50;
uint32_t g_signature_at = 0;

void signature_begins(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    g_signature_at = rt::ld32(m, c.esp, 0) == kLoadReturn ? rt::ld32(m, c.esp + 8, 0) : 0;
}

void signature_ended(rt::Context& c) {
    const uint32_t at = std::exchange(g_signature_at, 0u);
    const rt::Mem m{c.mem, c.mem_size};
    const uint32_t slot = rt::ld32(m, kSlot, 0);
    if (!at || slot >= 64) return;
    const uint32_t read_at = kHeaders + kSlotSize * slot + 0x10;
    console_save::Signature read{}, own{};
    for (uint32_t k = 0; k < console_save::kSignature; ++k) read[k] = rt::ld8(m, read_at + k, 0), own[k] = rt::ld8(m, at + k, 0);
    if (console_save::judge(read, own) != console_save::Kind::Console) return;
    for (uint32_t k = 0; k < console_save::kSignature; ++k) rt::st8(m, read_at + k, own[k], 0);
    saves::unread_saves().say_of_save("This save comes from an Xbox. The game takes it; save again to make it this computer's own.");
}

// 0x31390 (thiscall, one argument): whether a word is on the command line.
// With "nointro" (0x20E838) there the game goes to its title screen without
// the makers' logos and films; that is what the setting says. The third to
// ask (returning to 0x39F1D) is the film that opens a new adventure: the
// story's, which stays.
constexpr uint32_t kNoIntro = 0x20E838, kStoryFilm = 0x39F1D;
bool g_films_asked = false;

void word_begins(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    g_films_asked = rt::ld32(m, c.esp + 4, 0) == kNoIntro && rt::ld32(m, c.esp, 0) != kStoryFilm;
}
void word_ended(rt::Context& c) {
    if (std::exchange(g_films_asked, false) && !opening_films_wanted()) c.eax = 1;
}

}  // namespace
}  // namespace qilin::host

namespace qilin::rt {

// By the functions' addresses in this build, as the lift found them
// (game.hpp's kRuntimeAddresses; 0xF2E60 and 0x321C0 in the USA build).
void after_return(Context& c, uint32_t fn) {
    static const uint32_t projection = host::build_address("projection built");
    static const uint32_t signature = host::build_address("signature ends");
    if (fn == projection) return host::projection_built(c);
    if (fn == signature) return host::signature_ended(c);
    static const uint32_t word = host::build_address("word looked for"), flares = host::build_address("lens flares drawn");
    if (fn == word) return host::word_ended(c);
    if (fn == flares) return host::lens_flares(false);
    trap(fn, "a function marked after_return that has no hook (host/game_hooks.cpp)");
}

void before_entry(Context& c, uint32_t fn) {
    static const uint32_t package = host::build_address("package begins");
    static const uint32_t frame = host::build_address("frame begins");
    static const uint32_t input = host::build_address("controllers read");
    static const uint32_t signature = host::build_address("signature ends");
    if (fn == frame) return host::frame_begins(c);
    if (fn == signature) return host::signature_begins(c);
    if (fn == input) return host::input_update(c);
    static const uint32_t riding = host::build_address("riding goes on"), word = host::build_address("word looked for");
    static const uint32_t page = host::build_address("page loading"), trail = host::build_address("trail loading");
    static const uint32_t flares = host::build_address("lens flares drawn");
    if (fn == riding) return host::game_riding();
    if (fn == flares) return host::lens_flares(true);
    if (fn == word) return host::word_begins(c);
    if (fn == page || fn == trail) return host::game_loading();
    if (fn == package) return host::package_begins(c);
    trap(fn, "a function marked before_entry that has no hook (host/game_hooks.cpp)");
}

}  // namespace qilin::rt
