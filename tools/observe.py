"""Capture both UARTs or evaluate the three-round RF recovery bench test."""
import argparse
from datetime import datetime, timedelta
from pathlib import Path
import queue
import re
import sys
import threading
import time


CAMERA_EVENT = re.compile(r"\((\d+)\) camera: BENCH (pause RF 10s|resume RF)\b")
LCD_LIVE = re.compile(r"\((\d+)\) screen: LIVE frame=")
LCD_STATS = re.compile(r"\((\d+)\) screen: LCD frames=(\d+).*? errors=(\d+).*? live=([01])\b")
# LCD stats run every 1 s. Allow 0.5 s for panel and task latency, below two report periods.
MAX_LCD_REPORT_GAP_MS = 1500


def read_port(serial, name, messages, stop, commands):
    def report(line):
        # Timestamp when UART delivered the line, before disk or console I/O.
        messages.put((name, line, time.monotonic()))

    try:
        with serial.Serial(port=None, baudrate=115200, timeout=0.12) as port:
            port.dtr = False
            port.rts = False
            port.port = name
            port.open()
            pending = bytearray()
            while not stop.is_set():
                if commands is not None:
                    try:
                        port.write(commands.get_nowait())
                    except queue.Empty:
                        pass
                data = port.readline()
                pending.extend(data)
                if data.endswith(b"\n"):
                    report(pending.decode("utf-8", errors="replace").strip())
                    pending.clear()
    except (serial.SerialException, OSError) as exc:
        report(f"SERIAL ERROR: {exc}")


def counter_delta(current, previous):
    """Forward change of a uint32 counter, rejecting a reset during the test."""
    delta = (current - previous) & 0xffffffff
    return delta if delta < (1 << 31) else None


class RecoveryTest:
    def __init__(self, commands, camera_port, screen_port):
        self.commands = commands
        self.camera_port = camera_port
        self.screen_port = screen_port
        self.round = 0
        self.phase = "initial"
        self.good = True

    def pause(self):
        self.round += 1
        self.phase = "request"
        self.wait_seen = False
        self.continuous_live = True
        if self.commands is not None:
            self.commands.put(b"p")
        return f"REQUEST RF pause round={self.round}"

    def fail(self, reason):
        self.good = False
        self.phase = "done"
        return f"round={self.round} BENCH FAIL {reason}"

    def update(self, name, line, now):
        if name == self.camera_port:
            event = CAMERA_EVENT.search(line)
            if event and self.phase == "request" and event[2] == "pause RF 10s":
                self.pause_tick = int(event[1])
                self.phase = "pause"
            elif event and event[2] == "resume RF" and self.phase in ("request", "pause"):
                if self.phase == "request":
                    return self.fail("missing camera pause acknowledgement")
                pause_ms = counter_delta(int(event[1]), self.pause_tick)
                if pause_ms is None or pause_ms < 10000 or not self.wait_seen:
                    return self.fail(f"RF_pause_ms={pause_ms} WAIT_seen={self.wait_seen}")
                self.resume_time = now
                self.phase = "resume"
                return f"round={self.round} RF_pause_ms={pause_ms} WAIT_seen=True"
            return None

        if name != self.screen_port:
            return None
        if "screen: WAIT no fresh frame" in line:
            if self.phase == "pause":
                self.wait_seen = True
            elif self.phase in ("baseline", "observe"):
                self.continuous_live = False
        live_event = LCD_LIVE.search(line)
        if live_event:
            if self.phase == "pause" and self.wait_seen:
                return self.fail("LCD returned to LIVE before RF resumed")
            if self.phase == "resume":
                delay = now - self.resume_time
                self.good &= 0 <= delay <= 5
                self.last_lcd_tick = int(live_event[1])
                self.phase = "baseline"
                return f"round={self.round} resume_to_LCD={delay:.3f}s WAIT_seen=True"
            if self.phase in ("baseline", "observe"):
                # The LCD only emits LIVE on a transition out of WAIT.
                self.continuous_live = False

        stats = LCD_STATS.search(line)
        if not stats:
            return None
        tick, frames, errors, live = map(int, stats.groups())
        if self.phase == "initial" and live:
            return self.pause()
        if self.phase not in ("baseline", "observe"):
            return None
        report_gap = counter_delta(tick, self.last_lcd_tick)
        if report_gap is None:
            return self.fail("LCD uptime reset during observation")
        if report_gap > MAX_LCD_REPORT_GAP_MS:
            self.good = False
            self.phase = "done"
            return f"INCOMPLETE round={self.round} LCD_report_gap_ms={report_gap}"
        self.last_lcd_tick = tick
        self.continuous_live &= bool(live)
        if self.phase == "baseline":
            self.baseline = tick, frames, errors
            self.phase = "observe"
            return None

        start, first_frame, first_error = self.baseline
        elapsed_ms = counter_delta(tick, start)
        count = counter_delta(frames, first_frame)
        new_errors = counter_delta(errors, first_error)
        if None in (elapsed_ms, count, new_errors):
            return self.fail("LCD uptime or counters reset during observation")
        if elapsed_ms < 60000:
            return None
        fps = count * 1000 / elapsed_ms
        self.good &= self.continuous_live and fps >= 10 and new_errors == 0
        result = (f"round={self.round} seconds={elapsed_ms / 1000:.3f} displayed={count} "
                  f"mean_fps={fps:.2f} decode_errors={new_errors} continuous_live={self.continuous_live}")
        if self.round < 3:
            return result + " / " + self.pause()
        self.phase = "done"
        return result + (" / BENCH PASS" if self.good else " / BENCH FAIL")


def replay(path, test):
    origin = None
    with path.open(encoding="utf-8") as log:
        for row in log:
            parts = row.rstrip("\r\n").split(" ", 2)
            if len(parts) != 3 or parts[1] not in (test.camera_port, test.screen_port):
                continue
            stamp, port, line = parts
            if line.startswith("SERIAL ERROR:"):
                print(line, file=sys.stderr)
                return 1
            when = datetime.fromisoformat(stamp)
            if origin is None:
                origin = when
            result = test.update(port, line, (when - origin).total_seconds())
            if result:
                print(result)
            if test.phase == "done":
                return int(not test.good)
    print(f"INCOMPLETE round={test.round} phase={test.phase}", file=sys.stderr)
    return 1


def main():
    sys.stdout.reconfigure(errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=int, help="Capture duration or recovery deadline")
    parser.add_argument("--out", type=Path, help="Capture output (default: bench.log)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--recovery", action="store_true", help="Send p to the camera for three RF pauses")
    mode.add_argument("--replay", type=Path, help="Re-evaluate a recorded recovery log offline")
    parser.add_argument("--camera-port", default="COM17")
    parser.add_argument("--screen-port", default="COM18")
    args = parser.parse_args()
    if args.camera_port == args.screen_port:
        parser.error("camera and screen must use different ports")
    if args.replay is not None:
        if args.seconds is not None or args.out is not None:
            parser.error("--seconds and --out are for live capture only")
        try:
            return replay(args.replay, RecoveryTest(None, args.camera_port, args.screen_port))
        except (OSError, ValueError) as exc:
            parser.exit(1, f"Cannot replay {args.replay}: {exc}\n")
    if args.seconds is not None and args.seconds <= 0:
        parser.error("--seconds must be positive")
    try:
        import serial
    except ImportError:
        parser.exit(1, "Live capture requires pyserial. Use the ESP-IDF Python environment.\n")
    messages, commands, stop = queue.Queue(), queue.Queue(), threading.Event()
    test = RecoveryTest(commands, args.camera_port, args.screen_port) if args.recovery else None
    workers = [threading.Thread(target=read_port, args=(serial, name, messages, stop, outgoing))
               for name, outgoing in ((args.camera_port, commands), (args.screen_port, None))]
    failed = False
    with (args.out or Path("bench.log")).open("w", encoding="utf-8") as log:
        # Keep replay on the same clock as live evaluation if the host clock is adjusted.
        start_wall = datetime.now()
        start_mono = time.monotonic()

        def write(received, port, line):
            stamp = start_wall + timedelta(seconds=received - start_mono)
            text = f"{stamp.isoformat(timespec='microseconds')} {port} {line}"
            print(text, flush=True)
            print(text, file=log, flush=True)

        for worker in workers:
            worker.start()
        end = time.monotonic() + (args.seconds or (245 if args.recovery else 70))
        try:
            while time.monotonic() < end:
                try:
                    name, line, received = messages.get(timeout=0.25)
                except queue.Empty:
                    continue
                write(received, name, line)
                if line.startswith("SERIAL ERROR:"):
                    failed = True
                    break
                if test:
                    result = test.update(name, line, received)
                    if result:
                        write(received, "BENCH", result)
                    if test.phase == "done":
                        break
            if test and test.phase != "done":
                write(time.monotonic(), "BENCH", f"INCOMPLETE round={test.round} phase={test.phase}")
        finally:
            stop.set()
            for worker in workers:
                worker.join()
    return int(failed or (test is not None and (not test.good or test.phase != "done")))


if __name__ == "__main__":
    raise SystemExit(main())
