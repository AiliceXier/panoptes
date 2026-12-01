"""Read UART diagnostics. --recovery adds three 10 s RF pauses on the camera."""
import argparse
from datetime import datetime
from pathlib import Path
import queue
import re
import sys
import threading
import time

import serial


def read_port(name, messages, stop, commands):
    try:
        with serial.Serial(port=None, baudrate=115200, timeout=0.12) as port:
            port.dtr = False
            port.rts = False
            port.port = name
            port.open()
            while not stop.is_set():
                if commands is not None:
                    try:
                        port.write(commands.get_nowait())
                    except queue.Empty:
                        pass
                data = port.readline()
                if data:
                    messages.put((name, data.decode("utf-8", errors="replace").strip()))
    except serial.SerialException as exc:
        messages.put((name, f"SERIAL ERROR: {exc}"))


class RecoveryTest:
    def __init__(self, commands):
        self.commands = commands
        self.round = 0
        self.phase = "initial"
        self.resume_time = 0
        self.baseline = None
        self.wait_seen = False
        self.good = True

    def pause(self):
        self.round += 1
        self.phase = "pause"
        self.wait_seen = False
        self.commands.put(b"p")
        return f"REQUEST RF pause round={self.round}"

    def update(self, name, line, now):
        stats = re.search(r"LCD frames=(\d+).*? errors=(\d+).*? live=(\d+)", line)
        if self.phase == "initial" and name == "COM18" and stats and stats[3] == "1":
            return self.pause()
        if name == "COM18" and "WAIT no fresh frame" in line:
            self.wait_seen = True
            if self.phase in ("observe", "baseline"):
                self.good = False
        if self.phase == "pause" and name == "COM17" and "BENCH resume RF" in line:
            self.resume_time = now
            self.phase = "resume"
        elif self.phase == "resume" and name == "COM18" and "LIVE frame=" in line:
            delay = now - self.resume_time
            self.good &= self.wait_seen and delay <= 5
            self.phase = "baseline"
            return f"round={self.round} resume_to_LCD={delay:.3f}s WAIT_seen={self.wait_seen}"
        elif self.phase == "baseline" and stats and name == "COM18":
            self.baseline = now, int(stats[1]), int(stats[2])
            self.phase = "observe"
        elif self.phase == "observe" and stats and name == "COM18":
            start, frames, errors = self.baseline
            if stats[3] != "1":
                self.good = False
            if now-start >= 60:
                count = int(stats[1])-frames
                fps = count/(now-start)
                new_errors = int(stats[2])-errors
                self.good &= fps >= 10 and new_errors == 0
                result = (f"round={self.round} seconds={now-start:.3f} displayed={count} "
                          f"mean_fps={fps:.2f} decode_errors={new_errors}")
                if self.round < 3:
                    return result + " / " + self.pause()
                self.phase = "done"
                return result + (" / BENCH PASS" if self.good else " / BENCH FAIL")
        return None


def main():
    sys.stdout.reconfigure(errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=int)
    parser.add_argument("--out", type=Path, default=Path("bench.log"))
    parser.add_argument("--recovery", action="store_true",
                        help="Send p to COM17 three times. Keep both E28 antennas attached.")
    args = parser.parse_args()
    messages, commands, stop = queue.Queue(), queue.Queue(), threading.Event()
    workers = [threading.Thread(target=read_port,
               args=(port, messages, stop, commands if port == "COM17" else None))
               for port in ("COM17", "COM18")]
    for worker in workers:
        worker.start()
    end = time.monotonic() + (args.seconds or (245 if args.recovery else 70))
    test = RecoveryTest(commands) if args.recovery else None
    failed = False
    try:
        with args.out.open("w", encoding="utf-8") as log:
            def write(port, line):
                text = f"{datetime.now().isoformat(timespec='milliseconds')} {port} {line}"
                print(text, flush=True)
                print(text, file=log, flush=True)
            while time.monotonic() < end:
                try:
                    name, line = messages.get(timeout=0.25)
                except queue.Empty:
                    continue
                write(name, line)
                if line.startswith("SERIAL ERROR:"):
                    failed = True
                    break
                if test:
                    result = test.update(name, line, time.monotonic())
                    if result:
                        write("BENCH", result)
                    if test.phase == "done":
                        break
            if test and test.phase != "done":
                write("BENCH", "TIMEOUT phase=" + test.phase)
    finally:
        stop.set()
        for worker in workers:
            worker.join()
    return int(failed or (test is not None and (not test.good or test.phase != "done")))


if __name__ == "__main__":
    raise SystemExit(main())
