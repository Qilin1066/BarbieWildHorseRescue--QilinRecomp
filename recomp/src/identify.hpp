// `qilin identify <folder> --json [--build <title>]`: what the player's game
// data is, for the downloads' launcher (tools/player-kit/launcher), as the
// contract every Qilin project's recompiler keeps (ADOPTING.md there). One
// JSON object on standard output:
//
//   {"ok": true|false, "title": "...", "id": "...", "version": "...", "build": "...", "checked": true|false, "message": "..."}
//
// and the exit code: 0 when it is the supported build, 3 when it can be read
// but isn't (another game, another release: the message names what it is
// and what's needed), 2 when it can't be read at all (missing, not an
// extracted disc, damaged, incomplete). The message is a plain sentence for
// the player, shown as it is. `build` is the release build.hpp's kBuilds
// names it as ("USA", "Europe"; empty: none), and `checked` whether it is the
// pinned build (by default.xbe's SHA-256).
//
// The release is chosen by game::select_build (build.hpp): the pinned USA
// build by its SHA-256; another release by its certificate (title ID and
// game region) as unchecked, named with its SHA-256, timestamp, title ID and
// regions, and exit 3 while it can't be built (game.hpp's kRuntimePinned
// isn't empty: `qilin lift` stops on it), else exit 0 with "checked": false.
// The USA certificate and timestamp with another SHA-256 is a changed or
// damaged default.xbe, refused (3).
//
// Here the data is an extracted Xbox disc: a folder holding default.xbe and
// the game's own folders. The XBE's certificate names the game (its title
// ID and game regions), its SHA-256 the build; the folders Packages and Video
// must be there too, since the runtime reads them from the folder while the
// game runs. A disc image (an Xbox .iso or .xiso), chosen itself or in the
// folder chosen, is named from the default.xbe read out of it; with
// --allow-disc-image (the launcher, which extracts it with `qilin extract`)
// it is taken as the disc, else it is told to be extracted first. Nothing is
// written, and only default.xbe (and a disc image's directories) is read.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "build.hpp"

namespace qilin {

struct Identity {
    int code = 2;  // 0, 3 or 2, as above
    bool ok = false;
    std::string title, id, version, message;
    std::string build;     // kBuilds' name of the release it is ("USA"); empty: none
    bool checked = false;  // the pinned build, by its SHA-256
};

// The build a download supports.
struct SupportedBuild {
    std::string_view title;    // "Barbie Horse Adventures: Wild Horse Rescue (USA)", game.txt's `build`
    std::string_view game;     // the game's name, for another release's message
    std::string_view product;  // "VU-042", as the certificate's title ID reads
    uint32_t title_id = 0;     // the certificate's
    uint32_t timestamp = 0;    // the XBE header's (seconds since 1970, UTC)
};

// The one this port runs: the USA release (docs/xbe-analysis.md: title ID
// 5655002A, built 2003-09-26 16:43:03 UTC).
inline constexpr SupportedBuild kWildHorseRescue{"Barbie Horse Adventures: Wild Horse Rescue (USA)",
                                                 "Barbie Horse Adventures: Wild Horse Rescue", "VU-042", 0x5655002Au, 1064594583u};

// `input` is the extracted disc's folder (or its default.xbe), or with
// `allow_disc_image` a disc image too; `want` a build's title (empty: the
// supported one). `releases` is build.hpp's kBuilds but in the tests.
Identity identify(const std::filesystem::path& input, std::string_view want = {}, const SupportedBuild& build = kWildHorseRescue,
                  bool allow_disc_image = false, std::span<const game::BuildDescription> releases = game::kBuilds);

// The same for an XBE's bytes, with the first of the disc's folders that
// isn't there (identify() looks for them; empty: all are): the tests' entry
// point. `kind` is what the player chose, for the messages about another
// game or release ("extracted disc", "Xbox disc image"; empty: unsaid).
Identity identify_xbe(std::span<const uint8_t> xbe, std::string_view missing_folder, const SupportedBuild& build = kWildHorseRescue,
                      std::string_view kind = {}, std::span<const game::BuildDescription> releases = game::kBuilds);

std::string to_json(const Identity& identity);

// "26 September 2003", the UTC date of an XBE timestamp.
std::string xbe_date(uint32_t timestamp);

}  // namespace qilin
