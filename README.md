# BarbieWildHorseRescue--QilinRecomp

**Plays on Windows, macOS, Linux, Android and iPad / iPhone (iOS).** The Mac download installs it on your iPad or iPhone.

A static recompilation of **Barbie Horse Adventures: Wild Horse Rescue** (Blitz Games / Vivendi Universal Games, original Xbox, 2003) into portable C++23 with a Vulkan 1.3 renderer, for 64-bit Windows, Linux and macOS on x86-64 or ARM64. Any GPU with a Vulkan 1.3 driver is in scope, down to the Raspberry Pi 4 (Mesa 24.3+). Macs run it through MoltenVK (the download needs macOS 14.5 or later, for the Apple compiler that builds the game).

> **No game data is included, and none ever will be.** You need your own copy of the game: the USA release. The tools read your disc image, or the files extracted from it, from a path you give them.

## Your disc

**Expanded disc inputs.** You can select an Xbox ISO or XISO, an extracted disc folder, or the `default.xbe` within it. The USA build is verified. European releases are recognized for identification and still need runtime verification.

**Releases** (`recomp/src/build.hpp`, `kBuilds`):

| Release | Title ID | Certificate regions | `default.xbe` | This port |
|---|---|---|---|---|
| **USA**, `VU-042` | `5655002A` | 3 (North America and Japan) | built 26 September 2003, SHA-256 `51e6aa2a064be35414866d1f048b184f174db749a3c65156211d5307d2bda7e4` | ✅ supported (pinned by its SHA-256) |
| Europe | `5655002A` (assumed: no disc read) | 4 (the rest of the world) | not read yet | ⚠️ recognised, can't be built yet |

Another release is recognised by its certificate (title ID and game regions), but it can't be built yet: this port officially supports the USA release, and the game still needs some addresses the runtime knows only in the USA build (`recomp/src/game.hpp`, `kRuntimePinned`). `qilin identify` names it as such, with its `default.xbe`'s SHA-256, timestamp, title ID and regions (exit 3, `"build"` and `"checked": false` in its JSON); `qilin lift` goes as far as it can and lists what it found and what is missing. A `default.xbe` with the USA certificate whose SHA-256 isn't the USA one is refused as changed or damaged: extract it from your disc again. `qilin_run` runs only the `default.xbe` the game was built from (the SHA-256 the lift records in `gen/build.cpp`).

**Please report another release:** open an issue with what the launcher or `qilin identify <folder> --json` says (its SHA-256, timestamp, title ID and regions), and if you build from source, the end of what `qilin lift <folder>/default.xbe --out gen` prints. That is what's needed to describe and pin it.

**Saves:** the game's saves are kept by the certificate's title ID (`hdd/partition1/UDATA/5655002a/` in the data folder), so a release with the same title ID uses the same save folder as the USA one. Whether it accepts the USA release's saves depends on its certificate's signature key, which the game signs its saves with. A release with another key would take the USA saves for damaged ones, so back the folder up before trying one.

**What to choose:** on Windows, Linux and macOS, select your Xbox disc image (`.iso` or `.xiso`), its extracted folder, or the `default.xbe` in that folder. The folder contains `default.xbe` and the `Packages` and `Video` folders. The launcher extracts images once on your computer.

**Make one from your own console:** dump your own disc (this repository has no dumping guide); [`docs/platforms.md`](docs/platforms.md#what-the-player-gives-it) says what the downloads take.

**Check your dump:** `default.xbe`'s SHA-256 (the USA release's, in the table), else its certificate's title ID and regions (`recomp/src/identify.hpp`), and the `Packages` and `Video` folders. `qilin identify <folder> --json` checks it (the launcher runs it when you choose the disc) and prints `This is Barbie Horse Adventures: Wild Horse Rescue (USA), VU-042 (built 26 September 2003): the right disc.` Another game is named from its own `default.xbe` ("This Xbox disc image is <game> (<region>, <ID>, version <n>), not Barbie Horse Adventures: Wild Horse Rescue. This download is for …"); another release as "… Barbie Horse Adventures: Wild Horse Rescue (Europe), VU-042 version <n>: a release this port knows by its certificate (SHA-256 …, timestamp …, title ID 5655002A, regions 4 (Europe)); it officially supports the USA release. It can't be built yet: … Please report it with its SHA-256."; a changed one as "… isn't the one this port was checked against: its SHA-256 is …, not …. It has been changed (patched) or damaged: extract it from your disc again.".

## Features

The settings are in the game's own menu (F1 or Esc; on a controller, Back and Start together).

Something wrong? [Troubleshooting](docs/troubleshooting.md) says what the messages mean and what helps.

In F1, tick **Original** to compare the original picture with your current display settings. Untick it to restore your settings.

### Picture

- **Widescreen and ultrawide** — 4:3, 16:10, 16:9, 21:9 and 32:9, or the screen's own shape; the cameras see more at the sides rather than stretching.
- **HUD placement** — on screens wider than 4:3 the HUD and menus sit at the screen's edges, in the middle 4:3 or stretched as the game draws them; or moved in from the screen's edges, each corner of it together, by insets you choose (Custom, 0–25%).
- **Higher render resolution** — 1× to 6× the original 480 lines, or matched to the window's size.
- **SMAA, AMD FSR 1 and FSR 3** — SMAA anti-aliasing, FSR 1 upscaling with adjustable sharpness, and FSR 3's temporal anti-aliasing and upscaling of the 3D scene (the HUD drawn whole after it), with frame generation.
- **Anisotropic filtering** — up to whatever the graphics card offers, for sharper textures at an angle.
- **Colours** — brightness, contrast, gamma and saturation, and a colour blindness aid.
- **CRT look** — optional scanlines and phosphor stripes, besides sharp whole-multiple scaling, fit or fill.
- **Texture packs** — replacement textures loaded from the data folder, and the game's own textures saved out to make them.

### Performance

- **Higher frame rates** — the display's own refresh rate or unlimited, beyond the console's 60, with the game moving by real time.
- **Low latency** — vsync off, or vsync with at most one frame waiting; a frame-time graph on F3.

### Play

- **Controllers** — any controller SDL3 knows (Xbox, PlayStation, Switch and others), up to four, with rumble (its strength set in the menu) and a stick dead zone of your choice; Windows' XInput is read directly when SDL sees none; each control's button (or trigger or stick direction) can be changed in the menu's Controls page.
- **Keyboard** — plays controller 1, with keys rebound in the menu.
- **Touch** — on a phone or tablet with no controller connected, touch the screen for a controller drawn on it: the left stick is wherever your left thumb lands, the right stick under the other, and slide between buttons. Size, strength, a left-handed layout and turning them off are in the menu, which works by touch too. On a computer with a touch screen, set them to **Always**.
- **Six languages** — the disc's English, German, French, Spanish, Italian and Dutch text, which the US release never offers.
- **Simple controls** — one button in the settings menu puts the whole game on one hand (left or right), on a keyboard or a controller, or on the arrows and the mouse; a button can stay down after one press.
- **Saves** — all of them as one .zip, out and in, kept at every start; saves copied from an Xbox load.
- **Mods** — folders with files that stand in for the disc's.
- **Sound** — 5.1 surround or stereo, on the sound device you choose; muted while another window is in front, if you like.
- **Windows, Linux, Raspberry Pi and macOS** — downloads with a launcher that builds the game from your copy; the Mac app can also build it for an iPad or iPhone.

## Status

It runs without a stop from power-on through the intro movie and menus to the stable yard, the dressing room and the stables, and plays all four mini-games to their results. All nine trails load and can be ridden.

| Part | State |
|---|---|
| Disc image reader (full-disc dump or game partition) | ✅ tested on synthetic images, malformed ones included |
| XBE loader, the supported build recognised by SHA-256 | ✅ reads the game |
| x86 decoder (Zydis, vendored) | ✅ agrees with LLVM on all 500,668 reachable instructions |
| Function discovery, control flow and byte coverage | ✅ 0 unknown bytes in lifted regions; the 73 unresolved indirect jumps are all run-time targets ([`docs/code-analysis.md`](docs/code-analysis.md)) |
| Lifter, x86 → C++ | ✅ all 6,772 functions lift and compile |
| Differential test against the original x86 | ✅ 6,772 functions, 40,632 trials, 0 mismatches |
| Runtime: kernel, scheduler, file system; `qilin_run` | ✅ the game starts at its lifted entry point and runs |
| Renderer (Vulkan 1.3), audio engine, window, controllers, sound output (SDL3) | ✅ driven by the game |
| Settings menu and settings file | ✅ every entry acts on this game |
| F9 captures | ✅ the next 12 frames, their draws and the render targets they sample, with the settings and the run's output, in `captures/` in the data folder |
| Controller library | ✅ native |
| DirectSound | 🔨 native over the mixer, with 3D positioning |
| Direct3D | 🔨 native over the renderer, with fixed-function lighting ([`docs/graphics.md`](docs/graphics.md)) |
| XMV movie player | ✅ lifted whole, through the video overlay |
| Enhancements | ✅ widescreen (Hor+, up to 4:1), HUD placement, 1× to 6× resolution, anisotropic filtering, frame rate, six text languages; texture packs and dumps (`textures/` in the data folder, [`docs/graphics.md`](docs/graphics.md)) |
| Downloads for Windows, Linux (x86-64, ARM64) and macOS, with the shared launcher | ✅ built and checked by CI on every push |
| iPad and iPhone (iOS 16 or later), built and installed from a Mac by the macOS app's "Play on iPad" | 🔨 the runtime is ported and CI runs its self test in an iPad Simulator ([`docs/platforms.md`](docs/platforms.md)) |

Latest validation record: [`docs/validation-0.16.md`](docs/validation-0.16.md).

## Playing

### Downloads

Each release on the [Releases page](https://github.com/Qilin1066/BarbieWildHorseRescue--QilinRecomp/releases) has a download for each system:

| System | Download | Then |
|---|---|---|
| Windows 10 or 11, 64-bit | `BarbieWildHorseRescue--QilinRecomp-<version>-windows-x64.zip` | unzip it, double-click **Play Wild Horse Rescue.exe** |
| Linux x86-64 (glibc 2.35 or later) | `BarbieWildHorseRescue--QilinRecomp-<version>-linux-x86_64.tar.gz` | unpack it, double-click **Play Wild Horse Rescue** |
| Linux ARM64: Raspberry Pi 4 or 5 (64-bit Raspberry Pi OS) | `BarbieWildHorseRescue--QilinRecomp-<version>-linux-arm64.tar.gz` | the same |
| macOS 14.5 or later, Apple silicon or Intel | `BarbieWildHorseRescue--QilinRecomp-<version>-macos.dmg` | drag the app onto Applications and open it; the first time, Privacy & Security's **Open Anyway** |
| Android 13 or newer, ARM64, Vulkan 1.3 | `BarbieWildHorseRescue--QilinRecomp-<version>-android.apk` | install it, choose your disc folder, tap **Build game** (**On Android**, below) |

Choose an Xbox disc image or its extracted folder, or drag either onto the window. An image split in parts (`.1.iso` and `.2.iso`, or `.001`, `.002` and so on) works too: keep the parts together in one folder and choose the first. An image inside a `.zip`, `.7z` or `.rar`, or in a compressed format such as CSO, CCI or CHD, has to be unpacked to an ISO first. The first start builds the game from it on your computer, in a few minutes (longer on a Raspberry Pi); after that, **Play** starts it. Each download's `README.txt` has the details, the controls and where saves go. Windows and Linux bring their own compiler (LLVM-MinGW, zig); a Mac uses Apple's command line tools, which the app offers to install. A graphics driver with Vulkan 1.3 is needed everywhere (on a Pi, Raspberry Pi OS Trixie or later). The game's code is built from your copy and never distributed. The launcher is the one all the QilinRecomp projects share (`tools/player-kit/launcher`, from ToyCommander--QilinRecomp); [`docs/platforms.md`](docs/platforms.md) describes the downloads.

### On Android

Each release has an Android app, `BarbieWildHorseRescue--QilinRecomp-<version>-android.apk`, that builds the game on the phone or tablet itself from your own disc: no PC is needed. It needs Android 13 or newer on ARM64 with a Vulkan 1.3 driver; it is played by touch or with a game controller. Copy the APK to the device and open it to install it (Android asks you to allow installs from the app you opened it with). In the app (Barbie Horse Adventures: Wild Horse Rescue), choose the folder you extracted your USA disc into (the one holding `default.xbe`); it is copied into the app and checked. Then **Build game** recompiles and compiles it there, which takes a while on a phone: it goes on while you use another app, and one that was stopped goes on where it was. **Play** starts the game. The app is signed with the project's own key, the same for every release, so each new version installs over the last and keeps your build's files. Your saves are inside the app, and uninstalling it deletes them: **Back up saves** writes them to a zip where you choose, and **Restore saves** puts them back (a zip of a PC's `partition1` folder works too). The earlier preview APK (`android-on-device-preview`) was signed differently: uninstall it before installing this one. CI builds the APK and runs its on-device toolchain in an Android emulator before each release (`.github/workflows/android-apk.yml`); like the other downloads it holds none of the game's code.

### From the source on Windows

With Visual Studio 2022, **`Play Wild Horse Rescue.bat`** in a clone builds and starts the game; **`Update Wild Horse Rescue.bat`** pulls the latest code first. Both run `tools/build-wildhorse.ps1`.

### Linux and macOS

From a clone, with CMake 3.25 and GCC 14 or Clang 19 (Xcode 16 on macOS; on Linux, the SDL packages under [Building](#building)):

```sh
tools/build-wildhorse.sh <disc folder> --run
```

This builds the recompiler, lifts your `default.xbe` into `build-game/gen`, builds the game and starts it. After a `git pull`, run it again (with no folder it reuses the last); only what changed is rebuilt. The game is `build-game/qilin_run "<disc folder>"`.

## Building

The whole project is **C++23**. You need CMake 3.25 or later and one of:

| Compiler | Minimum | Notes |
|---|---|---|
| GCC | 14 | Debian 13 / Raspberry Pi OS (Trixie) and Ubuntu 24.04 (`g++-14`) have it |
| Clang | 19 | Older Clang can't use libstdc++'s `std::expected` |
| Apple Clang | Xcode 16 | |
| MSVC | Visual Studio 2022 17.10 | |

CMake stops with a clear message if the compiler is older.

The one other dependency is **SDL3**. CMake uses an installed SDL3 (3.2 or later), or else downloads SDL 3.4.20, checks its SHA-256 and builds it static. On Linux, SDL needs these development headers for a window and sound (Debian, Ubuntu, Raspberry Pi OS):

```sh
sudo apt install libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev \
    libwayland-dev libxkbcommon-dev wayland-protocols libdecor-0-dev libegl-dev \
    libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libusb-1.0-0-dev
```

Windows and macOS need nothing more.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CI builds and tests with warnings as errors (`-DQILIN_WERROR=ON`) on Linux x64 (GCC 14, Clang 19), Linux ARM64 (GCC 14), macOS ARM64 and x64, and Windows x64 (MSVC).

## Using it

`<game>` is your copy: a disc image, an extracted disc's folder, or its `default.xbe`.

```sh
build/qilin info     <game> [--json out.json]   # header, sections, XDK libraries, kernel imports, SHA-256
build/qilin imports  <game>                     # the kernel functions it imports, by name
build/qilin disc     <image>                    # the files on a disc image
build/qilin extract  <image> --out DIR [--only PATH]   # outside the repo, or an ignored folder
build/qilin cfg      <game> [--json cfg.json]   # function discovery and control flow
build/qilin align    <game>                     # how directly-called functions are aligned
build/qilin suspects <game>                     # kept functions with problems, for review
build/qilin coverage <game> [--list]            # every byte: code, table, padding or unknown (exit 3 if lifted code has unknown bytes)
build/qilin insns    <game> [--linear] -o listing.txt
build/qilin lift     <game> --out gen/          # lift to C++ (gen/ is gitignored: never commit it)
build/qilin_run      <extracted disc> [--data-dir DIR] [--ram-mb N]   # run it (built with -DQILIN_GEN_DIR=gen)
```

Another build is refused unless `--any-build` is given. `qilin` exits 0 when it's done, 1 on an error, 2 on a usage error, 3 when a check fails (`coverage`, a `lift` that can't be completed) and 4 for an executable that isn't the supported build. `qilin_run` with no arguments lists its other options, including `--headless`, `--press`, `--dump-frames` and `--virtual-time`, which makes a scripted run repeatable frame for frame ([`docs/runtime.md`](docs/runtime.md)).

`build/qilin_menu_preview` shows the settings menu (F1 or Esc) over a test card, with no game needed.

Code that compiles lifted C++ must link the `qilin_runtime` target (or pass `-ffp-contract=off`): SSE results are bit-exact only without fused multiply-add. `-DQILIN_CHECKED_MEMORY=ON` bounds-checks every guest memory access.

### Checks

- **`ctest`**: unit tests on a synthetic XBE and disc image, and four hand-assembled programs lifted, built and run. No game files needed.
- **Decoder check** (`tools/check/verify_decoder.py`): Zydis against LLVM on the game's `qilin insns` listings; every reachable instruction agrees.
- **x87 checks** (`tools/check/x87/`): x87 arithmetic against exact results and mpmath. No game needed.
- **Differential test** (`tools/difftest/`): every lifted function against the original x86 under Unicorn on random states, registers and written memory compared bit for bit ([`docs/recompiler-core.md`](docs/recompiler-core.md)).

### Analysing your copy

On Windows, with Visual Studio 2022 17.10 or later, or 2026 ("Desktop development with C++"), double-click **`Analyse game.bat`** (Git is needed only for `-Pull`). It builds `qilin`, asks for your disc image or `default.xbe`, and writes the file list, executable summary and SHA-256, kernel imports, functions and byte accounting to `analysis-out\`, which is never committed. Another release than the supported one is analysed with `tools\analyse-game.ps1 -AnyBuild`.

## Layout

| Path | What |
|---|---|
| `recomp/src/` | Recompiler core: `xiso` (disc images), `xbe` loader, `sha256`, `decoder` (Zydis wrapper), `cfg` and `vrange` (function discovery, control flow, jump-table sizes), `lifter` (x86 → C++), `game.hpp` (the supported build's facts), `main` (the CLI) |
| `recomp/runtime/` | Runtime headers the generated C++ includes (guest memory, flag and float helpers, x87 maths) |
| `recomp/runtime/gfx/` | The renderer: Vulkan 1.3, loaded at run time |
| `recomp/runtime/audio/` | The audio engine: voices (PCM, Xbox ADPCM) and the 48 kHz mixer |
| `recomp/runtime/platform/` | The window, the controllers and sound output, through SDL3; the settings file |
| `recomp/runtime/ui/` | The settings menu, and `qilin_menu_preview` |
| `recomp/runtime/host/` | The host side: `qilin_run`, the replacement registry, guest RAM, the kernel, the scheduler, the file system, Direct3D, DirectSound and the controller library |
| `recomp/tests/` | Unit tests and the hand-assembled test programs; none needs game files |
| `tools/build-wildhorse.sh`, `tools/build-wildhorse.ps1` | Build the game from a clone (Linux and macOS; Windows) |
| `tools/player-kit/` | The downloads (Windows, Linux, macOS): packaging, their checks and READMEs, and the launcher (`launcher/`, shared with the other QilinRecomp projects) |
| `tools/check/` | The LLVM decoder cross-check and the x87 checks |
| `tools/difftest/` | The differential test |
| `tools/gen/` | Generators for committed tables and shaders |
| `tools/analyse-game.ps1` | What `Analyse game.bat` runs |
| `third_party/` | Vendored dependencies: Zydis and Zycore, Dear ImGui, FSR 1, the FidelityFX SDK's licence (FSR 3), SMAA and volk (MIT), the Vulkan headers (Apache-2.0 or MIT), nxdk's kernel export list (CC0), XbSymbolDatabase (its library MIT, its signature database ODbL-1.0; compiled into `qilin`, which names the XDK functions with it). See `third_party/README.md` |
| `docs/` | The roadmap and design targets, the recompiler core, the runtime, graphics, the executable and code analysis, naming, prior art, validation records |

## Versions and changes

Releases are numbered `vX.Y.Z`, and every release is recorded in [`CHANGELOG.md`](CHANGELOG.md). The version lives in one place, `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it. A minor bump (0.**x**) marks a milestone and a patch bump (0.x.**y**) a fix. 1.0.0 will be the first build that plays the whole game.

## Licence

All rights reserved. No licence is granted for this project's own code or documentation: nobody may use, copy, change or distribute it without the owner's explicit written permission ([LICENSE](LICENSE)). Previously released versions remain subject to the licenses under which they were distributed. Vendored code in `third_party/` keeps its own licences (`third_party/README.md`); SDL3 keeps its zlib licence.

The game itself belongs to its owners (Mattel, Vivendi Universal Games, Blitz Games) and is not covered by anything here: you need your own copy, and nothing built from it may be shared.

## Design targets

- **Efficiency and reliability come first.** Cheap to run on low-end hardware; fail loudly rather than misbehave quietly.
- **Static recompilation, x86 → C++, compiled ahead of time.** No interpreter and no JIT. Hand-written C++ can override any lifted function.
- **Vulkan 1.3 only.** Direct3D 8 is translated at API level, using 1.3 core plus what the Pi 4's driver offers, so one render path runs everywhere.
- **The kernel and the hardware-facing XDK libraries are replaced natively.** The C runtime and other pure-computation libraries are lifted with the game, for exact behaviour.
- **Ground truth is xemu** running the original game.

See [`docs/`](docs/) for the roadmap and the analysis notes. Before changing anything, read [docs/shared-lessons.md](docs/shared-lessons.md): how faults are found, how improvements are judged, and what each fault taught, for all 18 sister ports.
