"""Run one synthetic A4 radio bench trial on two dedicated boards at 115200 baud."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import re
import secrets
import time


READY = re.compile(r"A4 READY elf_sha256=([0-9a-f]{64})")
REBOOT = re.compile(r"ESP-ROM|\brst:|Rebooting|Guru Meditation")


def port_id(port):
    if re.fullmatch(r"COM[0-9]+", port, re.I):
        return port.upper()
    return str(Path(port).resolve()).replace("/dev/tty.", "/dev/cu.")


def record(ports, logs, mode, hop, seconds, run):
    """Read both UARTs throughout the handshake and trial, including partial lines."""
    args = f"{mode} {hop} {seconds} {run}"
    digest, started, ended = {}, set(), set()
    pending = {role: bytearray() for role in ports}
    awaiting = "READY"
    deadline = time.monotonic() + 20

    def request(role):
        command = f"{role} {args}\n".encode("ascii")
        if ports[role].write(command) != len(command):
            raise ValueError(f"{role}: short bench command write")

    while len(ended) < 2:
        if time.monotonic() >= deadline:
            raise ValueError(f"bench timeout waiting for {awaiting}, partial logs retained")
        for role, port in ports.items():
            if role in ended:
                continue
            data = port.readline(512)
            if not data:
                continue
            logs[role].write(data)
            pending[role].extend(data)
            if len(pending[role]) > 4096:
                raise ValueError(f"{role}: unterminated bench log record")
            if not data.endswith(b"\n"):
                continue
            line = pending[role].decode("utf-8", "replace").rstrip("\r\n")
            pending[role].clear()
            if "A4 ERROR" in line or (role in digest and REBOOT.search(line)):
                raise ValueError(f"{role}: bench fault or reset: {line}")
            if "A4 " not in line:
                continue
            ready = READY.fullmatch(line)
            if ready:
                if (role in started or ready[1] in ("0"*64, "f"*64)
                        or digest.setdefault(role, ready[1]) != ready[1]):
                    raise ValueError(f"{role}: unexpected bench restart or invalid ELF digest")
                if len(digest) == 2 and awaiting == "READY":
                    if digest["RX"] != digest["TX"]:
                        raise ValueError("bench ELF digests differ, neither board started")
                    print(f"A4 bench run={run} mode={mode} hop={hop} seconds={seconds} "
                          f"elf_sha256={digest['TX']}", flush=True)
                    request("RX")
                    awaiting, deadline = "RX START", time.monotonic() + 10
                continue
            if line.startswith("A4 START"):
                expected = f"A4 START role={role} run={run} mode={mode} hop={hop} seconds={seconds}"
                if awaiting != role + " START" or line != expected:
                    raise ValueError(f"{role}: unexpected bench START: {line}")
                started.add(role)
                if role == "RX":
                    request("TX")
                    awaiting, deadline = "TX START", time.monotonic() + 10
                else:
                    awaiting, deadline = "both ENDs", time.monotonic() + seconds + 45
                continue
            if role not in started:
                raise ValueError(f"{role}: unexpected bench record before START: {line}")
            if line.startswith("A4 END"):
                if len(started) != 2 or not re.fullmatch(
                        rf"A4 END role={role} run={run} elapsed_us=[1-9][0-9]*", line):
                    raise ValueError(f"{role}: unexpected bench END: {line}")
                ended.add(role)
                print(f"Bench received {line}", flush=True)
            elif not line.startswith(f"A4 {role} run={run} "):
                raise ValueError(f"{role}: unexpected bench record: {line}")


def capture(tx_port, rx_port, out, mode, hop, seconds):
    if not tx_port.strip() or not rx_port.strip() or port_id(tx_port) == port_id(rx_port):
        raise ValueError("use two different bench ports")
    try:
        import serial
    except ImportError as exc:
        raise ValueError("install pyserial to capture the A4 bench") from exc
    out.mkdir(parents=True, exist_ok=False)
    with ExitStack() as stack:
        ports, logs = {}, {}
        for role, name in (("RX", rx_port), ("TX", tx_port)):
            logs[role] = stack.enter_context((out / (role.lower() + ".log")).open("xb", buffering=0))
            port = serial.Serial(port=None, baudrate=115200, timeout=0.01, write_timeout=1)
            stack.callback(port.close)
            port.dtr = port.rts = False
            port.port = name
            port.open()
            ports[role] = port
        print(f"A4 synthetic bench only. Waiting for both READY banners. Logs: {out}", flush=True)
        record(ports, logs, mode, hop, seconds, secrets.randbelow(2**32 - 1) + 1)
    print(f'Bench capture complete. Check with python3 tools/a4_bench.py "{out / "tx.log"}" "{out / "rx.log"}"')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tx-port", required=True)
    parser.add_argument("--rx-port", required=True)
    parser.add_argument("--out", type=Path, required=True, help="new folder for tx.log and rx.log")
    parser.add_argument("--mode", choices=("A", "B", "M", "S"), required=True,
                        help="single A/B, mirror M or stripe S")
    parser.add_argument("--hop", type=int, choices=(0, 1), required=True, help="0 fixed, 1 hopping")
    parser.add_argument("--seconds", type=int, choices=(60, 900), required=True,
                        help="TX duration, RX runs 30 s longer")
    args = parser.parse_args(argv)
    try:
        capture(args.tx_port, args.rx_port, args.out, args.mode, args.hop, args.seconds)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
