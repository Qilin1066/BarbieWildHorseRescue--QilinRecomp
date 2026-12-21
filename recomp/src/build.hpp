// The supported build's identity and the regions of its code: the part of
// game.hpp the runtime needs too (no tool headers, no std::format).
// Empty until the first analysis (docs/xbe-analysis.md).
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "regions.hpp"

namespace qilin::game {

inline constexpr std::string_view kTitle = "Barbie Horse Adventures: Wild Horse Rescue";

// SHA-256 of the supported default.xbe (USA), lower-case hex. Empty: not
// recorded yet. `qilin info` prints a file's; once recorded, every command
// refuses another build unless given --any-build.
// (Not constexpr: code that asks whether it is recorded must not be a
// constant condition to the compiler.)
inline const std::string kSha256 = "51e6aa2a064be35414866d1f048b184f174db749a3c65156211d5307d2bda7e4";

// The releases of the game, each a build description. A pinned one has its
// SHA-256 recorded and every fact game.hpp holds is its own, checked when it
// is lifted. An unchecked one is known by its certificate (title ID and
// game region) and, once recorded, its timestamp: `qilin lift` finds what it
// can of it by shape (shape.hpp, anchors.inc: XDK symbols and byte patterns)
// and stops naming what it couldn't find, and what the runtime still holds
// only the pinned build's address for (game.hpp, kRuntimePinned).
// The European (PAL) release, whose disc carries the German, French,
// Spanish, Italian and Dutch string tables this one has too, hasn't been
// read yet: its title ID is assumed to be the USA's, and its timestamp is
// unknown (docs/xbe-analysis.md, "Other releases").
struct BuildDescription {
    std::string_view name;    // "USA"
    std::string_view title;   // "Barbie Horse Adventures: Wild Horse Rescue (USA)"
    uint32_t title_id = 0;    // the certificate's
    uint32_t regions = 0;     // the certificate's game regions: 1 North America, 2 Japan, 4 the rest of the world
    uint32_t timestamp = 0;   // the XBE header's; 0: not recorded
    std::string_view sha256;  // empty: not pinned
    bool pinned() const { return !sha256.empty(); }
};
inline constexpr BuildDescription kBuilds[] = {
    {"USA", "Barbie Horse Adventures: Wild Horse Rescue (USA)", 0x5655002Au, 3, 1064594583u,
     "51e6aa2a064be35414866d1f048b184f174db749a3c65156211d5307d2bda7e4"},
    {"Europe", "Barbie Horse Adventures: Wild Horse Rescue (Europe)", 0x5655002Au, 4, 0, {}},
};

enum class BuildMatch { Pinned, Unchecked, None };
struct SelectedBuild {
    const BuildDescription* build = nullptr;
    BuildMatch match = BuildMatch::None;
};

// Which description an executable is: by SHA-256 first (a pinned build),
// then by title ID, region and timestamp (the timestamp only where one is
// recorded). The pinned build's certificate with another hash (a modified
// executable) is that build unchecked. `builds` is kBuilds but in the tests
// (identify's, which describe their own executables).
inline SelectedBuild select_build(std::span<const BuildDescription> builds, std::string_view sha256, uint32_t title_id, uint32_t regions,
                                  uint32_t timestamp) {
    for (const BuildDescription& b : builds)
        if (b.pinned() && sha256 == b.sha256) return {&b, BuildMatch::Pinned};
    for (const BuildDescription& b : builds)
        if (title_id == b.title_id && (regions & b.regions) && (!b.timestamp || timestamp == b.timestamp))
            return {&b, BuildMatch::Unchecked};
    return {};
}
inline SelectedBuild select_build(std::string_view sha256, uint32_t title_id, uint32_t regions, uint32_t timestamp) {
    return select_build(kBuilds, sha256, title_id, regions, timestamp);
}

// .text by region (game code, XAPI, the C runtime, middleware...).
// Evidence for each boundary: docs/code-analysis.md.
inline const std::vector<TextRegion> kTextRegions = {
    {"game", 0x11000, 0xE9BDC, true},          // the game: 16-byte entries, its source files' names in its assertions
    {"xapi", 0xE9BDC, 0xEFC00, false},         // XAPI: unaligned, the entry point; lifted function by function
    {"babel", 0xEFC00, 0x146506, true},        // Blitz Games' engine ("Babel"): 16-byte entries, bk/bd/ba functions, xb*.cpp
    {"libs", 0x146506, 0x160130, false},       // the C runtime and more of XAPI (saves, soundtracks): unaligned; function by function
    {"eh-funclets", 0x160130, 0x167098, true}, // the game's and engine's exception-handling funclets and handler stubs
};
}  // namespace qilin::game
