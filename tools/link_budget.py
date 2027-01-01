"""Compare A3 FHSS with proposed A4 dual-radio schedules. No serial port needed."""
import argparse
import time
from dataclasses import dataclass
from functools import lru_cache
from math import prod
from pathlib import Path

if __package__:
    from .summarize import ANSI, FIELDS, read_fields
else:
    from summarize import ANSI, FIELDS, read_fields

# A3 v1 sends one full-frame XOR twice. A4 v2 uses prototype/a4_fec.h.
MODES = ("A3-FHSS", "A4-mirror", "A4-stripe")
LIMITS = (32768, 65535, 65535)
CHUNK, GROUP = 224, 16


@dataclass(frozen=True)
class Estimate:
    packets: int         # actual transmissions across both radios
    slots: int           # concurrent pairs count once
    service_us: int
    recoverable: float   # mathematical probability, NOT valid video time


def group_lengths(k):
    """Distribute data pairs round-robin, then put any singleton in the next group."""
    groups = (k + GROUP - 1) // GROUP
    q, r = divmod(k // 2, groups)
    return tuple(2*q + 2*(g < r) + (g == r and k % 2) for g in range(groups))


@lru_cache(maxsize=128)
def group_success(data, mirror, p, correlation):
    # Equal marginal packet loss p. Same-slot Bernoulli correlation only.
    # Both transmissions in a slot belong to the same group.
    both = p*p + correlation*p*(1-p)
    if mirror:
        outcomes = (1-both, both, 0.0)
        pairs, odd = data + 2, 0
    else:
        single = 2*(p-both)
        outcomes = ((1-p)**2 + correlation*p*(1-p), single, both)
        pairs, odd = divmod(data + 2, 2)
    # Keep only coefficients for 0, 1 or 2 erasures. At most one striped
    # group has a singleton slot, and that group need not be the last.
    a, b, c = (1-p, p, 0.0) if odd else (1.0, 0.0, 0.0)
    x, y, z = outcomes
    for _ in range(pairs):
        a, b, c = a*x, b*x + a*y, c*x + b*y + a*z
    return min(1.0, a+b+c)


def estimate(mode, size, packet_us=1800, reserve_us=6000, loss=0.02, correlation=0.0):
    if not 1 <= size <= LIMITS[MODES.index(mode)]:
        raise ValueError("JPEG outside protocol range")
    if packet_us < 1041 or reserve_us < 0 or not (0 <= loss <= 1 and 0 <= correlation <= 1):
        raise ValueError("invalid slot time, reserve or loss model")
    if mode == MODES[0]:
        k = (size + 227) // 228
        slots = packets = k + 2
        q = 1 - loss
        success = q**k + k*loss*q**(k-1)*(1-loss**2)
    else:
        k = (size + CHUNK - 1) // CHUNK
        lengths = group_lengths(k)
        symbols = k + 2 * len(lengths)
        mirror = mode == MODES[1]
        packets = 2*symbols if mirror else symbols
        slots = (packets+1)//2
        success = prod(group_success(n, mirror, loss, correlation) for n in lengths)
    return Estimate(packets, slots, slots*packet_us + reserve_us, min(1.0, success))


def capacity(mode, fps, packet_us, reserve_us):
    """Largest JPEG within an integer slot budget, including parity and any singleton."""
    low, high = 0, LIMITS[MODES.index(mode)]
    while low < high:
        mid = (low + high + 1) // 2
        if estimate(mode, mid, packet_us, reserve_us).service_us * fps <= 1000000:
            low = mid
        else:
            high = mid-1
    return low


def scenes(lines):
    """Keep each 60-second window separate. Never pool precomputed percentiles."""
    found = False
    for number, raw in enumerate(lines, 1):
        line = ANSI.sub("", raw)
        if "camera: SCENE ms=" not in line:
            continue
        message = line.split("camera: SCENE ", 1)[1]
        f = read_fields(message)
        required = {"samples", "invalid", "oversized", "ms", "jpeg_bytes", "p95_bytes", "max_bytes"}
        if not required <= f.keys() or len(f) != len(FIELDS.findall(message)):
            raise ValueError(f"line {number}: incomplete or duplicate SCENE fields")
        n, p95, peak = f["samples"], f["p95_bytes"], f["max_bytes"]
        # Nearest rank r: at least n-r+1 values >= P95, at least r <= P95.
        r = n - n//20
        minimum = r-1 + (n-r)*p95 + peak
        maximum = r*p95 + (n-r)*peak
        if (f["ms"] < 60000 or not 1 <= n <= 1024 or not 0 < p95 <= peak or
                not minimum <= f["jpeg_bytes"] <= maximum or f["invalid"] < 0 or
                not 0 <= f["oversized"] <= n or
                (peak > 32768) != bool(f["oversized"]) or
                (p95 > 32768) != (f["oversized"] > n-r) or (r == n and p95 != peak)):
            raise ValueError(f"line {number}: missing P95 or inconsistent SCENE statistics")
        if {"width", "height", "quality"} & f.keys():
            if (f.get("width"), f.get("height")) != (640, 480) or not 20 <= f.get("quality", 0) <= 42:
                raise ValueError(f"line {number}: unrecognized probe settings")
            source = f'640x480 probe Q={f["quality"]}'
        else:
            source = "legacy A3 320x240 (no VGA inference)"
        found = True
        yield (f'line {number} {source} samples={n} valid_capture_fps={1000*n/f["ms"]:.2f} '
               f'invalid={f["invalid"]} oversized={f["oversized"]} P95={p95} max={peak}'), (p95, peak)
    if not found:
        raise ValueError("no completed camera: SCENE window found")


def capture_probe(port, log, seconds=135):
    """Allow for joining halfway through a window. Preserve raw boot/log lines."""
    try:
        import serial
    except ImportError as exc:
        raise ValueError("install pyserial to capture the diagnostic camera") from exc
    with log.open("xb") as out, serial.Serial(port, 115200, timeout=1) as camera:
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            raw = camera.readline()
            out.write(raw)
            if b"camera: SCENE ms=" in raw:
                if b"width=640 height=480" not in raw:
                    raise ValueError("unexpected SCENE source, check VGA-PROBE firmware")
                return
    raise ValueError(f"no VGA-PROBE window within {seconds} s, partial log retained at {log}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--jpeg-bytes", nargs="+", type=int)
    source.add_argument("--scene-log", type=Path, help="Raw SCENE output, one comparison per window")
    source.add_argument("--probe-port", help="Capture one VGA-PROBE window at 115200 baud using pySerial")
    parser.add_argument("--save-log", type=Path, help="New raw log file for --probe-port")
    parser.add_argument("--fps", type=int, default=15, help="TX schedule target, not measured LCD fps")
    parser.add_argument("--packet-us", type=int, default=1800, help="Service time per slot, including SPI/gaps")
    parser.add_argument("--reserve-us", type=int, default=6000, help="Fixed extra per image, same for all modes")
    parser.add_argument("--loss", type=float, default=.02, help="Marginal packet erasure probability per radio")
    parser.add_argument("--correlation", type=float, default=0., help="Same-slot loss correlation, 0..1")
    args = parser.parse_args(argv)
    if (args.fps <= 0 or args.packet_us < 1041 or args.reserve_us < 0 or
            not 0 <= args.loss <= 1 or not 0 <= args.correlation <= 1):
        parser.error("use positive fps, packet-us >= 1041, reserve-us >= 0 and probabilities in [0, 1]")
    if args.jpeg_bytes and min(args.jpeg_bytes) <= 0:
        parser.error("JPEG sizes must be positive")
    windows = [("hypothetical JPEG sizes", args.jpeg_bytes or (5000, 12500, 14000, 16000, 24000))]
    if bool(args.probe_port) != bool(args.save_log):
        parser.error("use --probe-port and --save-log together")
    if args.probe_port:
        try:
            capture_probe(args.probe_port, args.save_log)
        except (ValueError, OSError) as err:
            parser.error(str(err))
        args.scene_log = args.save_log
    if args.scene_log:
        try:
            with args.scene_log.open(encoding="utf-8", errors="replace") as log:
                windows = list(scenes(log))
        except (ValueError, OSError) as err:
            parser.error(str(err))
    print(f"MODEL ONLY: TX {args.fps} fps, slot={args.packet_us} us, reserve={args.reserve_us} us, "
          f"loss={args.loss:g}, correlation={args.correlation:g}. Independent slots. No LCD/SD guarantee.")
    for mode in MODES:
        print(f"{mode} capacity_B={capacity(mode, args.fps, args.packet_us, args.reserve_us)}")
    for label, sizes in windows:
        print(label)
        print(" JPEG_B  mode        packets slots   time_ms  slack_ms  recoverable_pct")
        for size in sizes:
            for mode, limit in zip(MODES, LIMITS):
                if size > limit:
                    print(f"{size:7}  {mode:11} OUTSIDE FORMAT (max {limit} B)")
                    continue
                row = estimate(mode, size, args.packet_us, args.reserve_us, args.loss, args.correlation)
                slack = (1e6/args.fps - row.service_us) / 1000
                print(f"{size:7}  {mode:11} {row.packets:7} {row.slots:5} {row.service_us/1000:9.3f} "
                      f"{slack:9.3f} {100*row.recoverable:16.6f}")


if __name__ == "__main__":
    main()
