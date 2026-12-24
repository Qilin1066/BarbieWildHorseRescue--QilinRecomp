#!/bin/sh
# Builds the game in one go on Linux or macOS, as ApbArcade-QilinRecomp's
# build script does: the recompiler, the lift of your disc's default.xbe,
# then the game. Run it again after a `git pull`: only what changed is
# rebuilt (the lift leaves unchanged files alone).
#
#   tools/build-wildhorse.sh [disc] [--run]
#
# disc is your extracted disc, the folder holding default.xbe, Packages and
# Video (or that default.xbe), or its disc image (.iso, .xiso or a split
# image's .001), which is extracted to build-game/disc. With none it uses the one it used last
# (build-game/disc-folder.txt). The lifted code goes to build-game/gen,
# which git ignores: it's made from your disc and never leaves your
# computer. Needs CMake 3.25 and GCC 14 or Clang 19 (Xcode 16 on macOS);
# the README lists the Linux packages SDL needs for a window and sound.
set -eu
unset CDPATH  # (set, a relative cd can go to a folder of that name elsewhere and prints it: $(cd ... && pwd) would hold it twice)
root=$(cd "$(dirname "$0")/.." && pwd)
build="$root/build-game"
disc=""
run=0
for arg in "$@"; do
    case "$arg" in
        --run) run=1 ;;
        -h|--help)
            echo "usage: tools/build-wildhorse.sh [disc-folder or image] [--run]"
            exit 0 ;;
        -*)
            # A mistyped option (--rnu) was taken for the disc folder, and
            # the error then blamed the disc.
            echo "unknown option $arg (usage: tools/build-wildhorse.sh [disc-folder or image] [--run])" >&2
            exit 2 ;;
        *)
            if [ -n "$disc" ]; then
                echo "one disc only: \"$disc\" and \"$arg\" (a path with spaces in its name needs quotes)" >&2
                exit 2
            fi
            disc=$arg ;;
    esac
done

if [ -z "$disc" ] && [ -f "$build/disc-folder.txt" ]; then
    disc=$(cat "$build/disc-folder.txt")
fi
if [ -z "$disc" ]; then
    echo "usage: tools/build-wildhorse.sh <disc> [--run]   (your extracted disc, the folder holding default.xbe, or its .iso)" >&2
    exit 2
fi
# In any case, as qilin and the game read it: an extraction may change the
# disc's capitals (DEFAULT.XBE, PACKAGES), and Linux and macOS tell them apart.
has_entry() {
    for entry in "$disc"/* "$disc"/.[!.]*; do
        [ -e "$entry" ] || continue
        name=$(basename "$entry" | tr '[:upper:]' '[:lower:]')
        [ "$name" = "$1" ] && return 0
    done
    return 1
}
image=
if [ -f "$disc" ]; then
    case $(basename "$disc" | tr '[:upper:]' '[:lower:]') in
        *.iso|*.xiso|*.001) image=$(cd "$(dirname "$disc")" && pwd)/$(basename "$disc") ;;
        default.xbe) disc=$(dirname "$disc") ;;
    esac
fi
if [ -z "$image" ]; then
    if [ ! -d "$disc" ]; then
        echo "$disc isn't a folder or a disc image (.iso, .xiso, .001): give the folder you extracted your disc into (it holds default.xbe, Packages and Video)" >&2
        exit 1
    fi
    for needed in default.xbe Packages Video; do
        if ! has_entry "$(printf '%s' "$needed" | tr '[:upper:]' '[:lower:]')"; then
            echo "$disc has no $needed: extract the whole disc image (for example with extract-xiso or xdvdfs) and give the folder that holds default.xbe" >&2
            exit 1
        fi
    done
    disc=$(cd "$disc" && pwd)
fi

step() { printf '\n== %s\n' "$1"; }
mkdir -p "$build/gen"
step "Configuring"
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DQILIN_GEN_DIR="$build/gen"
[ -n "$image" ] || printf '%s\n' "$disc" > "$build/disc-folder.txt"
# How many files to compile at once: one for each processor, and no more than
# the memory holds at a gigabyte each. (`cmake --build --parallel` alone has
# make start all the game's files at once, which took tens of gigabytes.)
jobs=${CMAKE_BUILD_PARALLEL_LEVEL:-}
if [ -z "$jobs" ]; then
    jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
    if [ -r /proc/meminfo ]; then
        room=$(awk '/^MemAvailable:/ { print int($2 / 1048576) }' /proc/meminfo)
    else
        room=$(sysctl -n hw.memsize 2>/dev/null | awk '{ print int($1 / 1073741824) - 2 }')
    fi
    if [ -n "$room" ] && [ "$room" -lt "$jobs" ]; then jobs=$room; fi
    [ "$jobs" -ge 1 ] || jobs=1
fi
step "Building the recompiler"
cmake --build "$build" --target qilin --parallel "$jobs"
step "Checking the disc"
# identify says what is wrong with a copy (another release, a missing
# folder, an image cut short) in the player's words.
identity=$("$build/qilin" identify "${image:-$disc}" --json --allow-disc-image) && status=0 || status=$?
if [ "$status" != 0 ]; then
    message=$(printf '%s\n' "$identity" | sed -n 's/.*"message": "\(.*\)"}$/\1/p' | sed 's/\\"/"/g; s/\\\\/\\/g')
    [ -n "$message" ] || message="${image:-$disc} can't be used (qilin identify: $identity)"
    echo "$message" >&2
    echo "This port needs Barbie Horse Adventures: Wild Horse Rescue, the USA release (VU-042)." >&2
    exit 1
fi
if [ -n "$image" ]; then
    # Extracted once: again only for another image, or after an extraction
    # that didn't finish (the stamp is written after it).
    disc="$build/disc"
    stamp=$(ls -ln "$image")
    if [ ! -s "$disc/default.xbe" ] || [ "$(cat "$build/disc-image.txt" 2>/dev/null)" != "$stamp" ]; then
        step "Extracting the disc image (a minute or two)"
        rm -f "$build/disc-image.txt"
        "$build/qilin" extract "$image" --out "$disc"
        printf '%s\n' "$stamp" > "$build/disc-image.txt"
    fi
    printf '%s\n' "$disc" > "$build/disc-folder.txt"
fi
step "Recompiling default.xbe into C++"
"$build/qilin" lift "$disc" --out "$build/gen"
if [ -s "$build/gen/failures.txt" ]; then
    echo "qilin couldn't recompile all of default.xbe (see $build/gen/failures.txt)" >&2
    exit 1
fi
step "Configuring with the recompiled code"
cmake -S "$root" -B "$build"
step "Building the game (the first time compiles all of it: 10 to 40 minutes)"
cmake --build "$build" --target qilin_run --parallel "$jobs"

printf '\nBuilt: %s\nRun it with: "%s" "%s"\n' "$build/qilin_run" "$build/qilin_run" "$disc"
if [ "$run" = 1 ]; then exec "$build/qilin_run" "$disc"; fi
