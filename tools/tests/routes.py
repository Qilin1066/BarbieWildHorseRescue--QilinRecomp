"""Scripted regression routes through the game (needs the disc: its image or extracted folder).

Each route is a press script in milliseconds of the run's clock (qilin_run's
ms: scripts, --virtual-time), so it lands at the same moments at any frame
rate: the yard (title, New Adventure, the dressing room, the stables,
Blossom, riding into the yard), a trail (the yard, then the trail unlocked
and its trigger widened with QILIN_POKE, as docs/runtime.md says, and ridden
on; the trigger's words are in the heap, at another address at each frame
rate, so they are reached through the static pointer at 0x2675F4 and the
route runs at any rate), saving (the yard, then the pause menu's Save game
into the first slot and back to the yard; the save's files must be written)
and loading it (Load Adventure from the title with the save route's saves,
into the yard), and the mini-games' first, The Races. A run writes its
frames by the clock (--dump-ms) and its log into
OUT/<route>-<hz>hz-<aspect>/.

  python tools/tests/routes.py --qilin-run build/Release/qilin_run.exe \\
      --disc <disc image or folder> --out runs [--route yard|trail|save|load|races ...]
      [--refresh 60 --refresh 144] [--aspect 4:3 --aspect 32:9]
      [--baseline runs-before] [--threshold 6]

Checks, each a failure when it doesn't hold:
  * the run ends by --until-ms, with no stop ("qilin: stopped") and every
    scripted press made;
  * the save route's files are in the data folder, the save not empty;
  * at every refresh rate after the first, no two frames in a row differ
    from the first rate's at the same moments by more than --rate-threshold
    (mean absolute difference per channel, 0-255; 40 by default): what the
    game shows at a moment must not depend on the frame rate. A frame-counted
    timer puts a menu, a loading screen or a results screen at another moment
    (50 or more, frame after frame); a load ending or a movie's cut a little
    earlier differs in one frame (58 once, The Races at 60 and 120 Hz), and
    the riding, a variable step, drifts (under 20), which are reported but
    pass;
  * with --baseline, each frame differs from the baseline run's frame of the
    same name by at most --threshold.
Exit 0 when all hold, 1 otherwise, 77 when the disc isn't there (CTest skips).
"""
import argparse
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import zlib

# Presses by the run's clock from the first controller poll (ms), from a
# virtual-time run at 60 Hz (qilin_run logs each press's frame and ms).
YARD = ("51171:start/167,55338:a/167,62763:a/167,67018:a/167,75395:down/100,76062:down/100,76728:down/100,"
        "77395:down/100,78061:down/100,80397:a/167,85469:a/167,90540:a/167,95545:a/167,100550:b/167")
ROUTES = {
    "yard": {"press": YARD + ",104000:lu/2500", "until": 110000},
    # Forest Trail 1 (level 2): unlocked, its trigger over the yard, "explore?" answered.
    "trail": {"press": YARD + ",108125:lu/333,113964:a/167,125776:lu/25020,152469:a/100,155806:lu+a/3337",
              "poke": "ms:107283:266008=1,*2675F4+DD4=5368D4A5,*2675F4+DD8=49742400", "until": 160000},
    # The pause menu's Save game, the first slot, "Create ... save?" Save, Continue.
    "save": {"press": YARD + ",104000:start/167,106000:down/100,107500:a/167,110000:a/167,112500:a/167,115000:a/167",
             "until": 118000, "saves": True},
    # Load Adventure, the first slot (the save route's), Continue: the yard.
    "load": {"press": "51171:start/167,53000:down/100,54500:a/167,57000:a/167,59500:a/167", "until": 70000,
             "from": "save"},
    # Mini-Games, The Races: through its menus, then ridden with the stick held and A tapped.
    "races": {"press": "51171:start/167,55338:down/100,56172:down/100,57840:a/167,62010:start/167,67017:a/167,"
                       "72021:a/167,77025:a/167,82029:a/167,87033:a/167,90369:lu/60000,"
                       + ",".join(f"{t}:a/100" for t in range(92000, 150000, 1500)),
              "until": 150000},
}


def read_png(path):
    """8-bit RGB or RGBA, not interlaced (what qilin_run writes): (w, h, rows of RGB bytes)."""
    data = pathlib.Path(path).read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG")
    pos, idat, w = 8, b"", 0
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if kind == b"IHDR":
            w, h, depth, colour, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or colour not in (2, 6) or interlace:
                raise ValueError(f"{path}: not 8-bit RGB/RGBA")
            channels = 3 if colour == 2 else 4
        elif kind == b"IDAT":
            idat += body
    raw = zlib.decompress(idat)
    stride = w * channels
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            a = line[x - channels] if x >= channels else 0
            b, c = prev[x], prev[x - channels] if x >= channels else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + b) & 255
            elif f == 3:
                line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(line if channels == 3 else bytes(v for i, v in enumerate(line) if i % 4 != 3)))
        prev = line
    return w, h, rows


def difference(a, b, step=4):
    """Mean absolute difference per channel over every `step`th row and pixel."""
    wa, ha, ra = read_png(a)
    wb, hb, rb = read_png(b)
    if (wa, ha) != (wb, hb):
        return 255.0
    total = count = 0
    for y in range(0, ha, step):
        la, lb = ra[y], rb[y]
        for x in range(0, len(la), 3 * step):
            total += abs(la[x] - lb[x]) + abs(la[x + 1] - lb[x + 1]) + abs(la[x + 2] - lb[x + 2])
            count += 3
    return total / max(count, 1)


SETTINGS = """[display]
aspect = {aspect}
resolution = 1
frame_rate = display
hud = edges
"""


def run(args, route, hz, aspect):
    spec = ROUTES[route]
    name = f"{route}-{hz}hz-{aspect.replace(':', 'x')}"
    out = pathlib.Path(args.out) / name
    shutil.rmtree(out, ignore_errors=True)
    (out / "frames").mkdir(parents=True)
    (out / "data").mkdir()
    if spec.get("from"):
        # The save route's saves at this rate and shape (run first by main).
        source = pathlib.Path(args.out) / f"{spec['from']}-{hz}hz-{aspect.replace(':', 'x')}" / "data" / "partition1"
        if not source.is_dir():
            return out, [f"no saves from the {spec['from']} route at {source}"]
        shutil.copytree(source, out / "data" / "partition1")
    (out / "data" / "wildhorserescue.ini").write_text(SETTINGS.format(aspect=aspect), encoding="utf-8")
    env = dict(os.environ)
    env.pop("QILIN_POKE", None)
    if spec.get("poke"):
        env["QILIN_POKE"] = spec["poke"]
    cmd = [args.qilin_run, "--headless", "--virtual-time", "--refresh", str(hz), "--data-dir", str(out / "data"),
           "--dump-frames", str(out / "frames"), "--dump-ms", str(args.every), "--until-ms", str(spec["until"]),
           "--press", "ms:" + spec["press"], args.disc]
    with open(out / "out.log", "wb") as log:
        code = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, env=env, timeout=args.timeout).returncode
    text = (out / "out.log").read_text(encoding="utf-8", errors="replace")
    problems = []
    if code != 0:
        problems.append(f"exit code {code}")
    if "stopping as asked (--until-ms)" not in text:
        problems.append("didn't reach the end of the route")
    for line in text.splitlines():
        if line.startswith("qilin: stopped"):
            problems.append(line)
    if spec.get("saves"):
        saves = list((out / "data" / "partition1" / "UDATA" / "5655002a").glob("*/save.dat"))
        if len(saves) != 1 or saves[0].stat().st_size == 0:
            problems.append(f"{len(saves)} saves written (one expected)")
    pressed = len(re.findall(r"^qilin_run: port 1 press ", text, re.M))
    if pressed != spec["press"].count(",") + 1:
        problems.append(f"{pressed} of {spec['press'].count(',') + 1} presses made")
    return out, problems


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--qilin-run", required=True)
    p.add_argument("--disc", required=True, help="the extracted disc (its folder) or a disc image")
    p.add_argument("--out", required=True)
    p.add_argument("--route", action="append", choices=sorted(ROUTES))
    p.add_argument("--refresh", action="append", type=int, help="display rates (Hz); the first is the reference")
    p.add_argument("--aspect", action="append", help="picture shapes, e.g. 4:3, 64:27, 32:9")
    p.add_argument("--every", type=int, default=5000, help="ms between frames written")
    p.add_argument("--baseline", help="a folder of an earlier routes.py --out to compare with")
    p.add_argument("--threshold", type=float, default=6.0)
    p.add_argument("--rate-threshold", type=float, default=40.0)
    p.add_argument("--timeout", type=int, default=3600)
    args = p.parse_args()
    if not pathlib.Path(args.disc).exists():
        print(f"routes.py: no disc at {args.disc}: skipped")
        return 77
    failed = False
    routes = args.route or ["yard"]
    # A route that starts from another's saves runs after it.
    for route in list(routes):
        if ROUTES[route].get("from") and ROUTES[route]["from"] not in routes:
            routes.insert(routes.index(route), ROUTES[route]["from"])
    for route in routes:
        for aspect in args.aspect or ["4:3"]:
            reference = None
            for hz in args.refresh or [60]:
                out, problems = run(args, route, hz, aspect)
                frames = sorted((out / "frames").glob("frame_t*ms.png"))
                if reference is None:
                    reference = out
                else:
                    # A cut (a load ending, a movie's next shot) a frame or
                    # so apart differs in one written frame; a moment that
                    # moved differs in the next too.
                    worst, previous = (0.0, ""), None
                    for f in frames:
                        other = reference / "frames" / f.name
                        if not other.exists():
                            previous = None
                            continue
                        d = difference(other, f)
                        worst = max(worst, (d, f.name))
                        if d > args.rate_threshold and previous is not None and previous[0] > args.rate_threshold:
                            problems.append(f"{previous[1]} and {f.name}: {previous[0]:.1f} and {d:.1f} from {reference.name}'s")
                        previous = (d, f.name)
                    print(f"{out.name}: most different from {reference.name} at {worst[1] or '-'} ({worst[0]:.1f})")
                if args.baseline:
                    for f in frames:
                        before = pathlib.Path(args.baseline) / out.name / "frames" / f.name
                        if before.exists() and (d := difference(before, f)) > args.threshold:
                            problems.append(f"{f.name}: {d:.1f} from the baseline's")
                print(f"{out.name}: {len(frames)} frames, " + ("; ".join(problems) if problems else "ok"))
                failed = failed or bool(problems)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
