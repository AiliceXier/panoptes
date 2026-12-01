"""Summarize firmware-reported LCD windows, TX intervals, and camera scene measurements."""
import argparse
from dataclasses import dataclass
from pathlib import Path
import re
import sys


FIELDS = re.compile(r"(?:^|\s)([a-z][a-z0-9_]*)=(-?\d+)(?=\s|$)")
ANSI = re.compile(r"\x1b\[[\d;]*m")
RX_STAGE_FIELDS = ("assembled", "xor_repaired", "partial_abandoned", "queue_dropped")


def ratio(numerator, denominator):
    return f"{numerator / denominator:.2f}" if denominator else "n/a"


def read_fields(message):
    return {key: int(value) for key, value in FIELDS.findall(message)}


@dataclass
class Payload:
    reports: int = 0
    ms: int = 0
    frames: int = 0
    size: int = 0

    def add(self, ms, frames, size):
        self.reports += 1
        self.ms += ms
        self.frames += frames
        self.size += size

    def describe(self):
        if not self.reports:
            return "jpeg_bytes=n/a mean_jpeg_B=n/a jpeg_kbit_s=n/a"
        return (f"ms={self.ms} frames={self.frames} jpeg_bytes={self.size} "
                f"mean_jpeg_B={ratio(self.size, self.frames)} "
                f"jpeg_kbit_s={ratio(8 * self.size, self.ms)}")


def require(fields, names, line_number):
    for name in names:
        if name not in fields or fields[name] < 0:
            raise ValueError(f"line {line_number}: missing or invalid {name}")


def summarize(rows, camera_port, screen_port, out):
    windows = total_ms = displayed = worst_gap = tx_reports = scenes = 0
    rx_payload, tx_payload = Payload(), Payload()
    stage_windows = 0
    stage_totals = dict.fromkeys(RX_STAGE_FIELDS, 0)
    for line_number, row in enumerate(rows, 1):
        parts = ANSI.sub("", row).split(maxsplit=2)
        if len(parts) != 3:
            continue
        stamp, port, message = parts
        if port not in (camera_port, screen_port):
            continue
        if port == screen_port and "screen: WINDOW " in message:
            fields = read_fields(message)
            require(fields, ("ms", "displayed", "max_gap_ms"), line_number)
            ms, frames, gap = fields["ms"], fields["displayed"], fields["max_gap_ms"]
            if ms < 60000:
                raise ValueError(f"line {line_number}: LCD window shorter than 60 seconds")
            windows += 1
            total_ms += ms
            displayed += frames
            worst_gap = max(worst_gap, gap)
            size = None
            if " jpeg_bytes=" in message:
                require(fields, ("jpeg_bytes",), line_number)
                size = fields["jpeg_bytes"]
                rx_payload.add(ms, frames, size)
            stages = ""
            if any(f" {key}=" in message for key in RX_STAGE_FIELDS):
                require(fields, RX_STAGE_FIELDS, line_number)
                if fields["xor_repaired"] > fields["assembled"]:
                    raise ValueError(f"line {line_number}: more XOR repairs than assembled frames")
                stage_windows += 1
                for key in RX_STAGE_FIELDS:
                    stage_totals[key] += fields[key]
                stages = " " + " ".join(f"{key}={fields[key]}" for key in RX_STAGE_FIELDS)
            print(f"RX window={windows} at={stamp} ms={ms} displayed={frames} "
                  f"mean_fps={ratio(1000 * frames, ms)} max_gap_ms={gap} "
                  f"jpeg_kbit_s={ratio(8 * size, ms) if size is not None else 'n/a'}{stages}", file=out)
        elif port == camera_port and "camera: TX frame=" in message:
            tx_reports += 1
            fields = read_fields(message)
            keys = ("interval_ms", "sent_delta", "jpeg_bytes")
            if any(f" {key}=" in message for key in keys):
                require(fields, keys, line_number)
                if fields["interval_ms"] == 0:
                    raise ValueError(f"line {line_number}: zero TX interval")
                tx_payload.add(fields["interval_ms"], fields["sent_delta"], fields["jpeg_bytes"])
        elif port == camera_port and "camera: SCENE ms=" in message:
            fields = read_fields(message)
            require(fields, ("ms", "samples", "invalid", "oversized", "max_bytes", "jpeg_bytes"), line_number)
            p95 = fields.get("p95_bytes")
            if p95 is None or p95 < -1 or fields["ms"] < 60000:
                raise ValueError(f"line {line_number}: invalid scene report")
            scenes += 1
            print(f"TX scene={scenes} at={stamp} ms={fields['ms']} samples={fields['samples']} "
                  f"invalid={fields['invalid']} oversized={fields['oversized']} "
                  f"mean_jpeg_B={ratio(fields['jpeg_bytes'], fields['samples'])} "
                  f"p95_bytes={p95 if p95 >= 0 else 'n/a'} max_bytes={fields['max_bytes']}", file=out)

    if windows:
        print(f"RX total windows={windows} ms={total_ms} displayed={displayed} "
              f"mean_fps={ratio(1000 * displayed, total_ms)} max_gap_ms={worst_gap}", file=out)
    else:
        print("RX total windows=0 (no complete LCD WINDOW record)", file=out)
    print(f"RX JPEG windows_with_bytes={rx_payload.reports}/{windows} {rx_payload.describe()}", file=out)
    stages = " ".join(f"{k}={v if stage_windows else 'n/a'}" for k, v in stage_totals.items())
    print(f"RX stages windows_with_counts={stage_windows}/{windows} {stages}", file=out)
    print(f"TX intervals_with_totals={tx_payload.reports}/{tx_reports} {tx_payload.describe()}", file=out)
    print(f"TX completed_scenes={scenes}", file=out)
    return 0 if windows or scenes or tx_payload.reports else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="Log captured by observe.py")
    parser.add_argument("--camera-port", default="COM17")
    parser.add_argument("--screen-port", default="COM18")
    args = parser.parse_args()
    if args.camera_port == args.screen_port:
        parser.error("camera and screen must use different ports")
    try:
        with args.log.open(encoding="utf-8") as log:
            return summarize(log, args.camera_port, args.screen_port, sys.stdout)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"Cannot summarize {args.log}: {exc}\n")


if __name__ == "__main__":
    raise SystemExit(main())
