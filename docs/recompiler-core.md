# The recompiler core

The tools in `recomp/src/` are GBTGhoulies--QilinRecomp's (v0.41.1, the same owner), brought over whole because the console, the executable format, the instruction set and the compiler generation are the same. This file says what they are, what was changed, and what is not yet known. That project's `docs/recompiler-core.md` is the long record of how each pass came to its design and of the dead ends; read it before reworking a pass.

All of it now runs on the game: the analysis, the lift of every function lifted code reaches, the decoder cross-check and the differential test (below).

## What is here
| File | What |
|---|---|
| `xbe.*`, `xbe_json.cpp` | The XBE loader: headers, certificate, sections, library versions, kernel thunks, a flat image. Every read is bounds-checked; a malformed file is an error message |
| `xiso.*` | The Xbox DVD file system: the game partition found at its offset in a full-disc dump or at 0, the volume descriptor, the directory trees. New in this project |
| `sha256.*` | SHA-256, to recognise the supported build (from WindWakerHD--QilinRecomp) |
| `decoder.*` | Zydis wrapped: compact instructions, cached; flags read, written and defined per instruction |
| `cfg.*`, `vrange.*` | Function discovery and control flow: linear seeds, recursive descent, switch tables with proven sizes (value-range analysis), C++ exception and SEH tables, validation that drops data decoded as code, byte coverage |
| `lifter.*` | One function to C++: registers in host locals, flags only where read, labels and gotos, `switch` for jump tables, integer, scalar SSE, x87 with precision control, string operations, direct, indirect and tail calls, C++ exception frames |
| `game.hpp` | The supported build's facts. Empty |
| `main.cpp` | The `qilin` CLI |
| `../runtime/guest.hpp`, `x87_math.hpp`, `dispatch.cpp` | What lifted code compiles against: the context, memory, flag and float helpers, x87 arithmetic and transcendentals, calls through the function table |

## What was changed from the sister project
- **Everything specific to its game was taken out and given one home, `game.hpp`:** the `.text` regions, the lifted and library ranges, the functions lifted or replaced one by one, the start-up roots, the C runtime's hand-written-assembly conventions, the aligned regions, the library data section. All are empty. `CfgConfig`'s defaults no longer describe any game.
- **With nothing recorded, the tools assume only what the XBE says.** The whole of `.text` is one region, and it counts as lifted, so `qilin coverage` exits 3 until every byte in it is accounted for or the regions are drawn. No function alignment is assumed.
- **The build is identified.** `qilin info` prints the file's SHA-256. Once `game::kSha256` is set, every command refuses another executable (exit 4) unless given `--any-build`.
- **The game can be given as it is:** a disc image, an extracted folder or `default.xbe`. `qilin disc` and `qilin extract` are new, as are `qilin imports` (kernel imports by name; an ordinal the kernel doesn't export is an error) and `qilin align`.
- **The coverage test now tests something:** the sister project's unit test compared a region that didn't fit the synthetic section, so it counted no unknown bytes whatever the pass did. Here it pins the exact accounting of the synthetic `.text` (the same fix is worth making there).
- **A data-pointer seed can start inside a real function's instruction and hide it** (v0.8.x, found by a run: the mini-games called `0x800C0` through a pointer and nothing had been lifted there). A data word equal to `0x800F0` seeded a function in the middle of the instruction at `0x800EE`; the real function at `0x800C0`, known only by an immediate (`push 0x800C0` at `0x80442`), was then explored only up to that false entry, judged unclean and dropped. Now an immediate pointer is always kept as a seed (before, not if it was a function at that moment, so a function dropped later was never tried again), and when one is accepted, weakly-evidenced functions whose entries its own instructions step over are evicted first (`Cfg::evict_misaligned`, once per pointer; `bound_over_misaligned`). On this game that changes exactly one function and takes the game region's unknown bytes from 67 to 23.
- The Python analysis prototype, the differential test and the checks written against that game's C runtime addresses were left behind. The differential test came over in v0.12.0 with this game's conventions (below).

## Hooks around the game's own functions (v0.13.0)
Where an enhancement has to adjust what the game passes or computes, `game.hpp`'s conventions name the function: `before_entry` emits `rt::before_entry(c, addr)` on entry, before the function reads its registers, and `after_return` emits `rt::after_return(c, addr)` at each of its returns, once its registers are written back. The runtime's `host/game_hooks.cpp` dispatches them (an address with no hook there stops the runtime); the difftest's harness defines both as nothing, since the original has none. In use: after the engine's projection builder (`0xF2E60`, widescreen) and before the game sets its language (`0x321C0` from `0xE9BCE`, the language setting). A unit test checks the lifter's output for both kinds of convention.

## Known heuristics that came from the other game
These are in the code as they were. Each is a property of that game's build that must be measured here, not trusted:
- **16-byte entries.** A pointer in a data section is a function-pointer candidate only if it is a multiple of 16, and gap seeding only tries 16-aligned starts (`cfg.cpp`). `qilin align` reports how this game's directly-called functions are aligned; if they aren't 16-aligned, both rules change before the function count means anything.
- **Section names.** The loader counts every section as code but `.rdata`, `.data` and the handful of data sections that game has (`kNonCode` in `xbe.cpp`). A data section this game has and that one doesn't will show in `coverage.txt` as a section full of unknown bytes.
- **Gap seeding in `.text` only** (`CfgConfig::gap_section`), and pointers scanned in `.rdata` and `.data` only.
- **"Implausible instruction" rules** (`Insn::implausible_reason`) describe what retail MSVC code of that game never contains.
- **The C runtime's conventions** (flags passed between x87 helpers, `__SEH_prolog`, shared epilogues) are found by the lifter refusing those functions; that game's list is in its `main.cpp` history as a guide to what to look for, at other addresses.

## Checks
- `ctest`: the unit tests (loader, decoder, CFG, lifter, runtime helpers, the disc reader with malformed images, SHA-256), the `qilin` tool run on the synthetic XBE, and the x87 transcendentals' fast paths against their slow paths.
- `tools/check/verify_decoder.py`: Zydis against LLVM on `qilin insns` listings. Needs the game. **Run on this game (v0.11.0, libLLVM 18):** all 500,668 reachable instructions agree in length and mnemonic; the linear sweep's 670,764 instructions show 417 disagreements, all on bytes that are data and all of known-benign classes (LLVM rejecting `bound`, `int1`, SAL /6 and the like; a lone prefix; encodings no Pentium III runs; and, new here, an F2/F3 prefix on a packed-single SSE opcode that has no form with it, which Zydis rejects and LLVM decodes without the prefix). The one far jump in reachable code (`0xEF4FD`) is in XAPI's function at `0xEF4E4`, which `qilin suspects` lists for changing the interrupt flag; no run has reached it. To run it: `qilin insns <game> -o reach.txt`, `qilin insns <game> --linear -o linear.txt`, `verify_decoder.py --reachable reach.txt --linear linear.txt` (about 4 s).
- `tools/check/x87/rounding.py`, `transcendental.py`: the x87 arithmetic against exact rational results and mpmath. No game needed.
- `tools/difftest/difftest.py`: every lifted function against the original x86 under Unicorn (below). Needs the game.

## Differential test (`tools/difftest/`, v0.12.0)
The sister project's, brought over with this build's addresses; its `docs/recompiler-core.md` describes the method in full (random guest states, the original's whole call tree in Unicorn, the lifted code on an identical copy, registers, x87 state, xmm lanes and every written byte compared bit for bit, the emulator corrections, the runaway guards). It lifts everything into a shared library built at `-O2` with warnings as errors, bounds-checked and write-traced memory. It needs Python's `unicorn` (2.1) and `mpmath`, a C++23 compiler and the game:

```
difftest.py --qilin build/qilin --xbe default.xbe --work /tmp/qd --cxx g++-14 --trials 8
```

`--cxx` is a command with its options (on Windows, Zig's Clang: `--cxx "path/to/zig.exe c++"`; a `.bat` wrapper still works); `--work` defaults to `qilin-difftest` in the system's temporary folder.

About 10 minutes for every function on two cores (v0.12.1), after a build of several minutes; `--test ADDR,...` runs some, `--reuse` keeps the built library.

**This build's settings** are derived, not copied (`tools/difftest/settings.py`, from The Simpsons: Road Rage, printed before the trials): the code pages and the libraries' ranges come from the `conventions.json` that `qilin lift` writes (with `game.hpp`'s stack glue, `returns_past_caller` and flag conventions), the shared epilogues that pop a caller's word (`GLUE_POPS`: `_NLG_Notify`'s body, `strchr`'s exit, the x87 maths' epilogues) and the C runtime helpers that take their operands on the x87 stack (`X87_ARGS`) from the code itself. Where the original stores the x87 status word (`fnstsw ax` or to memory), its sticky exception bits (0–5, which the lifted code doesn't model) are cleared in what it stored, not in the status word; any other `fnstsw` form stops the test. A worker's exception is raised again in the driver, with its cause.

**Result (v0.12.0): 6,772 functions, 40,632 trials, 0 mismatches.** 4,264 functions completed at least one matching trial; in the rest every trial faulted in both versions alike (random pointers) or ran past the instruction budget. The first run had 23 mismatched functions. One was a lifter bug, the rest were the test:
- **Lifter: exp's overflow path trapped.** The x87 maths' range check before `f2xm1` (`0x148D06`) jumps, out of range, to glue (`0x148CB8`) that drops its own return address and runs the shared error path in its caller's frame, returning to the caller's caller. Lifted, the caller (`exp`, `0x152278`) found its callee back somewhere other than the call site and trapped. `Conventions::returns_past_caller` now names such helpers; a call to one accepts that return when esp is where the caller's own `ret` would leave it, and the caller returns too. The other caller (`0x148BD6`) is in an orphan function that isn't lifted.
- **`rdtsc`** (7 functions): the harness trapped on it, where the reference has a clock that restarts every trial. The harness now has the same clock.
- **`fprem` with operands far apart in exponent** (`0x147830`, the C runtime's `fmod` loop): Unicorn's remainder is wrong (1 mod 3.3e-38 gave 0); the lifted code's was exact. Both emulators now get the exact remainder and quotient bits, a complete reduction, which is the lifted code's specification.
- **`fyl2x` after `fldln2`** (`0x16D8C0`, `log`): the reference computed with the original's 64-bit ln 2, the lifted code holds the double. The reference now rounds the operands to double first, which is what the lifted registers hold, so it checks the specification.
- **Random heap doubles near 1e-154** (`0x23420`, a vector normalise): their squares leave double's exponent range, which the original's 15-bit exponent keeps. The check the C runtime already had (a register outside double's range after an x87 instruction skips the trial) now also covers the function under test. Real game data never comes near.
- **The x87 operand helpers** (3 functions) were run with an empty stack half the time: now listed in `X87_ARGS`. **NaN against NaN** in an x87 register (`fprem` of infinities) counts as `pass-nan`, as in xmm lanes.
- **Entries that run in another function's frame** (10): the secondary entry points and the parent's code past a `__finally` block that the CFG split off (`call __SEH_epilog; ret` tails), which return through a frame a trial can't build. `qilin lift` now writes them out (`gen/secondary.txt`, `gen/tail_only.txt`); a stack imbalance there that isn't a fault in both counts as `fragment`.

**Only the code is executable** (v0.12.1). Both emulators map everything outside the code pages read and write, not execute. A trial whose random state sends the original to a random address (a return address its own buffer overrun replaced, a call through a random pointer) now faults there, as the lifted code traps there. Before, the original ran on through whatever data was mapped, and once, in a float-heavy run, stored through an instruction whose write Unicorn's hook doesn't report: the two memories differed afterwards, and a two-instruction getter later in the batch (`0xC64E0`) read a different word in each. It didn't recur on its own or with its batch, since which trials run depends on the per-function time cap.

A second run, float-heavy heaps included (`--variants 4 --trials 16 --seed 2`): 108,258 trials, 4,777 functions exercised, that one mismatch, which led to the change above; the default run after it: 40,632 trials, 0 mismatches, in 10 minutes (no time spent running data).

Unchecked: an ARM64 host, a UBSan build (`--sanitize`), and mutation checks on this build (the sister's showed planted lifter bugs are caught).

## The lifted code's shape (from The Simpsons: Road Rage)
The lifter is The Simpsons: Road Rage's (its rounds 3 to 10; that project's `docs/recompiler-core.md` has the design and its own measurements), brought over commit by commit:
- **Registers in locals across calls.** The x87 stack is a set of locals wherever its depth is known at lift time (`plan_x87`); every register (general, xmm, x87 control and status, the stack's) is stored at a call or exit only if written since the last one and loaded after it only if read next (`sync_x87`); and a direct callee that provably can't touch a register leaves it in the caller's locals (`Lifter::Refs`, `Lifter::close`: `qilin lift` lifts twice, the first pass recording what each function's code reaches).
- **Fused conditions**: `jbe`, `jl`, `jg` and the like whose flags come from `cmp`, `sub`, `test` or a logic operation on every path read a bool computed from the operands (`plan_fusion`).
- **Small leaves inline** (`Lifter::inlinable`, `lift_inline`, `--inline n`): `il_XXXXXXXX` copies in each file that calls them.
- **x87 tags relative to TOP**, TOP and the tags stored only when changed; **esp computed after a call** whose stack effect is proven (`stack_pops`, `stack_effects`).
- **x87 constants** at fixed addresses in read-only sections read at lift time (`read_only`; `qilin_run` maps those sections read-only, `docs/runtime.md`); x87 fast paths that skipped tests on operands proven narrow (replaced on 26 December, below); **a register plus a displacement** (1 to 0x7FFF) added in 64 bits, guest RAM's first 64 KB mapped again at 4 GB so that a sum the x86 wraps lands on the same bytes.

Measured here, on the yard script (`docs/runtime.md`, virtual time, frames 5,400 to 6,300, the game thread's cycles by Simpsons' outside sampler, medians of three to six runs side by side on a shared machine; MSVC x64):

| Step | Lifted code (.text) | Game thread |
|---|---|---|
| Before | 14.70 MB | 20.3 G cycles |
| x87 constants, read-only data | 14.63 MB | no measurable change |
| Registers in locals, callee summaries, fused conditions | 11.37 MB | 18.1 G |
| Small leaves inline (380 leaves, 3,448 sites) | 11.41 MB | 17.6 G |
| Tags relative to TOP, esp after proven calls (2,030 functions) | 10.70 MB | no measurable change |
| x87 fast paths, displacements folded | 9.10 MB | 16.2 G |

Every step's frames (every 300th to 6,300) are byte-identical to before's, and the differential test (zig's Clang 22 on Windows, `--trials 8`: 40,632 trials) has no mismatch at any step.

**The x87 at 53 bits, and runs of float products** (26 December). A profile of a ride (6,700 to 7,390 of the trail's frames, the game thread's samples by instruction) found the x87's operations to be the largest single share of the lifted code, about a fifth of the thread, and not one of 158 samples in six of its functions in the inline case for 24-bit precision: this game stays at 53 bits, as both Simpsons games do. So each operation tested for a precision it never has and went to the code behind it. Three changes, the first two as in The Simpsons: Road Rage:
- **Only 53 (and 64) bits is inline** (`rt::x87_binop`, `x87_m32`, `fsqrt`): one unordered comparison of the result tests the precision and for a NaN at once (`x87_gate`). 24 bits is computed out of line, with the same results, and the lifter no longer follows which values are narrow (`fnar_`).
- **`fld m32`, `fst m32` and `addss`, `subss`, `mulss`, `divss` are the host's instruction itself** on x86-64 (the conversions on AArch64 too) with GCC and Clang, whose results for a NaN are the guest's: the test after each goes.
- **Runs of float products** (`FnEmitter::float_run`, `rt::float_run`): results made one after the other from floats in memory by `fld`, `fmul` and `faddp` and stored by `fstp` are computed in plain doubles, all of them before the first is stored, where the results' memory is apart from the operands' (in every view of RAM). A NaN among them, or memory that overlaps, takes the ordinary code beside it, as nothing was stored yet. It asks for at least eight products. Five runs in three functions, the engine's 4x4 matrix products `0x11F640`, `0xF5080` and `0xF2930`: about 9% of the thread's work without its frame limiter's waiting loop.

The three products on their own (Clang, `-O2 -march=native`, the best of 40): 629, 640 and 668 cycles before, 203, 149 and 127 after; where each one's result is the next one's operand 658, 600 and 631 before, 187, 146 and 133 after. 3,000,000 calls of the old and the new code with ordinary, extreme, tiny, infinite and NaN operands, overlapping memory and every precision and rounding mode left the same memory and registers. The differential test (zig's Clang on Windows): 6,777 functions, 40,662 trials, 0 mismatches; 600 more of the three products, 0. A run from the start to a ride (7,400 frames) gave the same 74 pictures and the same sound, to the byte, as the build before; the time a whole frame takes was not measured.

## Next
All of the steps (the first analysis, `game.hpp`, the decoder cross-check, coverage to zero, every function lifting, the differential test) are done. Left: the difftest under UBSan, on an ARM64 host, and mutation checks on this build.
