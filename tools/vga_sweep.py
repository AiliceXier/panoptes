"""Capture one VGA-SWEEP round or compare separate static, walking and texture logs."""
import argparse
from pathlib import Path
import re
import time

if __package__:
    from . import link_budget
else:
    import link_budget


QUALITIES = (22, 26, 30, 34)
FPS = 15
SLOTS = FPS * 60
BOOT = re.compile(r"ESP-ROM|\brst:|Rebooting|board running a3_video|VGA-PROBE (?:sweep Q|capture only)")
TICK = re.compile(r"\((\d+)\) (?:camera|video):")
START = "camera: SCENE start VGA-PROBE "
REQUIRED = {"ms", "samples", "invalid", "oversized", "jpeg_bytes", "p95_bytes", "max_bytes",
            "width", "height", "quality", "max_gap_slots", "boot", "sweep", "step"}


def identity(row):
    return row["boot"], row["sweep"]


def window(line):
    message = line.split("camera: SCENE ", 1)[1]
    f = link_budget.read_fields(message)
    if not message.startswith("ms=") or not REQUIRED <= f.keys() or len(f) != len(message.split()):
        raise ValueError("expected complete, unique VGA-SWEEP fields")
    if (not 1 <= f["step"] <= len(QUALITIES) or not 1 <= f["sweep"] < 2**32 or not 0 <= f["boot"] < 2**32 or
            f["quality"] != QUALITIES[f["step"]-1] or (f["width"], f["height"]) != (640, 480)):
        raise ValueError("unexpected VGA-SWEEP step, quality or resolution")
    n, gap = f["samples"], f["max_gap_slots"]
    # A skipped slot and an invalid frame both interrupt valid capture.
    # n valid frames split the remaining slots into n+1 gaps, including both ends.
    if (not 60000 <= f["ms"] < 2**32 or not 0 <= n <= SLOTS or
            not 0 <= f["invalid"] <= SLOTS-n or not 0 <= gap <= SLOTS-n <= (n+1)*gap):
        raise ValueError("inconsistent duration, sample count or max_gap_slots")
    if n:
        # Share the nearest-rank and JPEG byte bounds with the single-Q probe.
        next(link_budget.scenes([line]))
        if f["max_bytes"] > 4*link_budget.LIMITS[0]:  # camera_vga_probe.c: 4 * MAX_JPEG
            raise ValueError("frame exceeds VGA probe buffer")
    elif (f["oversized"], f["jpeg_bytes"], f["p95_bytes"], f["max_bytes"]) != (0, 0, -1, 0):
        raise ValueError("inconsistent empty SCENE")
    return f


def read_round(lines, live=False):
    """Keep one uninterrupted round. Only the initial tail may be discarded."""
    # Replay must skip the same prefix as capture, even if we joined halfway
    # through Q22. Also accept a results-only export for offline comparison.
    if not live:
        lines = list(lines)
    require_start = live or any("camera: SCENE start" in line for line in lines)
    rows = []
    tick = start = None
    discarded = set()
    for number, raw in enumerate(lines, 1):
        line = link_budget.ANSI.sub("", raw)
        if ("video: VGA diagnostics are for the camera board only" in line or
                "video: Unassigned board" in line or
                ("board running a3_video" in line and "CAMERA board running a3_video mode=VGA-SWEEP" not in line)):
            raise ValueError(f"line {number}: wrong board or firmware, expected CAMERA VGA-SWEEP")
        stamp = TICK.search(line)
        now = int(stamp[1]) if stamp else None
        if BOOT.search(line) or (now is not None and tick is not None and now < tick):
            if rows:
                raise ValueError(f"line {number}: restart during sweep")
            start = tick = None
        if now is not None:
            tick = now
        if "camera: SCENE " not in line:
            continue
        if "camera: SCENE start" in line:
            fields = line.partition(START)[2]
            start = link_budget.read_fields(fields)
            if not {"boot", "sweep", "step", "quality"} <= start.keys() or len(start) != len(fields.split()):
                raise ValueError(f"line {number}: expected VGA-SWEEP start")
            if rows and (start["step"] != len(rows)+1 or identity(start) != identity(rows[0])):
                raise ValueError(f"line {number}: unexpected next SCENE start")
            if live and start["step"] == 1 and start["quality"] == QUALITIES[0]:
                print(f'Starting fresh sweep={start["sweep"]}, keep the same scene for all four settings', flush=True)
            continue
        try:
            row = window(line)
        except ValueError as exc:
            raise ValueError(f"line {number}: {exc}") from exc
        if start and any(start[k] != row[k] for k in ("boot", "sweep", "step", "quality")):
            raise ValueError(f"line {number}: SCENE result differs from start")
        if not rows and (row["step"] != 1 or (require_start and not start)):
            discarded.add(identity(row))
            start = None
            if live:
                print(f'Ignoring partial sweep={row["sweep"]} step={row["step"]}', flush=True)
            continue
        start = None
        if (row["step"] != len(rows)+1 or identity(row) in discarded or
                (rows and identity(row) != identity(rows[0]))):
            raise ValueError(f"line {number}: mixed sweeps, missing, duplicate or extra step")
        rows.append(row)
        if live:
            print(f'boot={row["boot"]} sweep={row["sweep"]} step={row["step"]}/4 Q={row["quality"]} '
                  f'samples={row["samples"]} valid_fps={capture_fps(row):.4f} '
                  f'P95_B={p95(row)} gap={row["max_gap_slots"]}', flush=True)
            if len(rows) == len(QUALITIES):
                return rows
    if len(rows) != len(QUALITIES):
        raise ValueError(f"incomplete VGA-SWEEP, received {len(rows)}/4 steps")
    return rows


def serial_lines(camera, out, seconds):
    deadline = time.monotonic() + seconds
    pending = bytearray()
    while time.monotonic() < deadline:
        data = camera.readline()
        out.write(data)
        pending.extend(data)
        if data.endswith(b"\n"):
            yield pending.decode("utf-8", errors="replace")
            pending.clear()
    raise ValueError(f"timeout after {seconds} s, partial raw log kept at {out.name}")


def capture(port, log, seconds=540):
    try:
        import serial
    except ImportError as exc:
        raise ValueError("install pyserial to capture the camera") from exc
    with log.open("xb", buffering=0) as out, serial.Serial(port=None, baudrate=115200, timeout=1) as camera:
        camera.dtr = camera.rts = False
        camera.port = port
        camera.open()
        print(f"Recording {port} to {log}, waiting for step=1 (timeout {seconds} s)", flush=True)
        read_round(serial_lines(camera, out, seconds), live=True)


def p95(row):
    return row["p95_bytes"] if row["samples"] else "n/a"


def capture_fps(row):
    return 1000*row["samples"]/row["ms"]


def report(logs, packet_us=1800, reserve_us=6000):
    rounds = []
    seen = set()
    for path in logs:
        with path.open(encoding="utf-8", errors="replace") as lines:
            try:
                rows = read_round(lines)
            except ValueError as exc:
                raise ValueError(f"{path}: {exc}") from exc
        if identity(rows[0]) in seen:
            raise ValueError(f"{path}: duplicate (boot,sweep) evidence")
        seen.add(identity(rows[0]))
        rounds.append(rows)

    capacity = link_budget.capacity("A4-stripe", FPS, packet_us, reserve_us)
    limit = min(12500, capacity)
    print(f"A4-stripe MODEL ONLY: TX {FPS} fps, slot={packet_us} us, reserve={reserve_us} us, "
          f"capacity_B={capacity}. Verify image quality, radio and LCD fps on hardware.")
    print(f"Per window: P95_B <= {limit}, valid_capture_fps >= 14.5, max_gap_slots <= 1")
    for i, (path, rows) in enumerate(zip(logs, rounds), 1):
        print(f'[{i}] boot={rows[0]["boot"]} sweep={rows[0]["sweep"]} {path}')
    print(" Q  P95_B   max_B  valid_fps  gap  samples  invalid  skipped  oversized      ms  log")
    passing = []
    for q, group in zip(QUALITIES, zip(*rounds)):
        for i, row in enumerate(group, 1):
            skipped = SLOTS-row["samples"]-row["invalid"]
            print(f'{q:2} {p95(row):>6} {row["max_bytes"]:7} {capture_fps(row):10.4f} '
                  f'{row["max_gap_slots"]:4} {row["samples"]:8} {row["invalid"]:8} {skipped:8} '
                  f'{row["oversized"]:10} {row["ms"]:7}  [{i}]')
        worst = max(group, key=lambda r: r["p95_bytes"] if r["samples"] else float("inf"))
        peak = max(row["max_bytes"] for row in group)
        slowest = min(map(capture_fps, group))
        gap = max(row["max_gap_slots"] for row in group)
        passed = 0 < worst["p95_bytes"] <= limit and slowest >= 14.5 and gap <= 1
        if passed:
            passing.append(q)
        print(f'{q:2} {p95(worst):>6} {peak:7} {slowest:10.4f} {gap:4}  WORST  {"PASS" if passed else "FAIL"}')
    if len(rounds) < 3:
        print("PREVIEW ONLY: need three independent logs (static, walking, texture) for selection")
        return 1
    if not passing:
        print("NO CANDIDATE: no Q passes all scenes")
        return 1
    print(f"MODEL candidate Q={min(passing)} (smallest Q passing all scenes)")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    record = commands.add_parser("capture", help="save one complete sweep from a camera at 115200 baud")
    record.add_argument("--camera-port", required=True)
    record.add_argument("--out", type=Path, required=True, help="new raw log file")
    record.add_argument("--timeout", type=int, default=540, help="seconds (default 540)")
    compare = commands.add_parser("report", help="compare independent logs, one complete sweep each")
    compare.add_argument("logs", nargs="+", type=Path, help="static, walking, texture and optional repeats")
    compare.add_argument("--packet-us", type=int, default=1800)
    compare.add_argument("--reserve-us", type=int, default=6000)
    args = parser.parse_args(argv)
    try:
        if args.command == "capture":
            if args.timeout <= 0 or not args.camera_port.strip():
                parser.error("use a camera port and positive timeout")
            capture(args.camera_port, args.out, args.timeout)
            return 0
        if args.packet_us < 1041 or args.reserve_us < 0:
            parser.error("use packet-us >= 1041 and reserve-us >= 0")
        return report(args.logs, args.packet_us, args.reserve_us)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    raise SystemExit(main())
