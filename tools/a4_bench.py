"""Compare raw A4 bench TX and RX serial logs for one synthetic 12,500-byte run."""
import argparse
from dataclasses import dataclass
from pathlib import Path
import re
from typing import NamedTuple


ANSI = re.compile(r"\x1b\[[0-9;]*m")
REBOOT = re.compile(r"ESP-ROM|\brst:|Rebooting|Guru Meditation")
READY = re.compile(r"READY(?: elf_sha256=([0-9a-fA-F]{64}))?")
START = re.compile(r"START role=(TX|RX) run=([0-9]{1,10}) mode=([SABM]) hop=([01]) seconds=(60|900)")
END = re.compile(r"END role=(TX|RX) run=([0-9]{1,10}) elapsed_us=([0-9]{1,19})")
TX = re.compile(r"TX run=([0-9]{1,10}) id=([0-9]{1,5}) a=([0-9]{1,2}) b=([0-9]{1,2}) "
                r"service_us=([0-9]{1,10}) slot_max_us=([0-9]{1,10}) skew_max_us=([0-9]{1,10})")
RX = re.compile(r"RX run=([0-9]{1,10}) id=([0-9]{1,5}) a=([0-9a-fA-F]{1,16}) b=([0-9a-fA-F]{1,16}) ok=([01])")
FRAME_BYTES = 12500


@dataclass(frozen=True)
class Config:
    run: int
    mode: str
    hop: int
    seconds: int

    @property
    def frames(self):
        return self.seconds * 15 // (1 if self.mode == "S" else 2)

    @property
    def slots(self):
        return 32 if self.mode == "S" else 64


class Sent(NamedTuple):
    a: int
    b: int
    service: int
    slot_max: int
    skew_max: int


class Received(NamedTuple):
    a: int
    b: int
    ok: int


def read_log(lines, role):
    config = elapsed = fingerprint = None
    rows = {}
    last = -1
    for number, raw in enumerate(lines, 1):
        line = ANSI.sub("", raw).strip()
        where = f"{role} line {number}"
        if config and elapsed is None and REBOOT.search(line):
            raise ValueError(f"{where}: reboot during run")
        if "A4 ERROR" in line:
            raise ValueError(f"{where}: {line}")
        if "A4 " not in line:
            continue
        message = line.split("A4 ", 1)[1]
        ready = READY.fullmatch(message)
        if ready and config is None:
            if ready[1]:
                value = ready[1].lower()
                if fingerprint and fingerprint != value:
                    raise ValueError(f"{where}: firmware changed during capture")
                fingerprint = value
            continue
        start = START.fullmatch(message)
        if start:
            if config or start[1] != role or not 1 <= int(start[2]) < 2**32:
                raise ValueError(f"{where}: duplicate START, wrong role or invalid run")
            config = Config(int(start[2]), start[3], int(start[4]), int(start[5]))
            continue
        if not config or elapsed is not None:
            raise ValueError(f"{where}: expected one uninterrupted START to END run")
        end = END.fullmatch(message)
        if end:
            elapsed = int(end[3])
            if end[1] != role or int(end[2]) != config.run or not 0 < elapsed < 2**63:
                raise ValueError(f"{where}: inconsistent END")
            continue
        record = (TX if role == "TX" else RX).fullmatch(message)
        if not record or int(record[1]) != config.run:
            raise ValueError(f"{where}: malformed record, wrong role or run")
        i = int(record[2])
        if not last < i < config.frames or (role == "TX" and i != last+1):
            raise ValueError(f"{where}: missing, repeated or out-of-order frame id={i}")
        last = i
        if role == "TX":
            row = Sent(*map(int, record.groups()[2:]))
            n = max(row.a, row.b)
            if (n > config.slots or row.a != (0 if config.mode == "B" else n) or
                    row.b != (0 if config.mode == "A" else n) or
                    not row.slot_max <= row.service < 2**32 or (n and not row.slot_max) or
                    row.skew_max > row.service or (config.mode in "AB" and row.skew_max)):
                raise ValueError(f"{where}: inconsistent slot count or timing")
        else:
            row = Received(int(record[3], 16), int(record[4], 16), int(record[5]))
        rows[i] = row
    if elapsed is None or (role == "TX" and len(rows) != config.frames):
        raise ValueError(f"{role}: missing START, END or TX frames")
    return config, rows, elapsed, fingerprint


def count(bits):
    return bin(bits).count("1")  # Python 3.9


def recoverable(mode, a, b):
    # Exactly four 14+2 groups, interleaved in slot order. Each group needs
    # 14 distinct symbols. A mirror copy never contributes a second symbol.
    for g in range(4):
        mask = 0x1111111111111111 << g
        n = count(a & mask) + count(b & mask) if mode == "S" else count((a | b) & mask)
        if n < 14:
            return False
    return True


def report(tx, rx):
    cfg, sent, tx_us, tx_elf = read_log(tx, "TX")
    other, received, rx_us, rx_elf = read_log(rx, "RX")
    if cfg != other:
        raise ValueError("TX and RX must match run, mode, hop and seconds")
    if tx_elf and rx_elf and tx_elf != rx_elf:
        raise ValueError("TX and RX firmware fingerprints differ")
    copies = lost_both = paired = 0
    got_a = got_b = good = expired = 0
    services = []
    for i, row in sent.items():
        a, b, ok = received.get(i, Received(0, 0, 0))
        if a >> row.a or b >> row.b:
            raise ValueError(f"RX id={i}: received a slot that TX never sent")
        if ok and not recoverable(cfg.mode, a, b):
            raise ValueError(f"RX id={i}: impossible recovery from these slot masks")
        good += ok
        got_a += count(a)
        got_b += count(b)
        copies += count(a & b) if cfg.mode == "M" else 0
        if row.a and row.b:
            paired += row.a
            lost_both += row.a - count(a | b)
        if max(row.a, row.b) == cfg.slots:
            services.append(row.service)
        if row.service * cfg.frames > cfg.seconds * 1_000_000:
            expired += 1

    # Unfinished services sort beyond all completed ones. Dropped or empty
    # attempts cannot improve P95 by reporting zero or being filtered out.
    rank = cfg.frames - cfg.frames//20
    p95 = sorted(services)[rank-1] if len(services) >= rank else None
    unique_a, unique_b = got_a - copies, got_b - copies
    paired_loss = f"{lost_both}/{paired}" if paired else "n/a"
    full_window = min(tx_us, rx_us) >= cfg.seconds*1_000_000
    passed = (cfg.mode == "S" and cfg.hop == 1 and cfg.seconds == 900 and full_window and
              good*1_000_000 >= 14*tx_us and p95 is not None and p95 <= 66666 and min(got_a, got_b) > 0)
    print(f"A4 run={cfg.run} mode={cfg.mode} hop={cfg.hop} seconds={cfg.seconds} "
          f"TX_elapsed_us={tx_us} RX_elapsed_us={rx_us} full_window={int(full_window)} "
          f"elf_sha256={tx_elf if tx_elf and rx_elf else 'unverified'}")
    print(f"TX scheduled={cfg.frames} incomplete={cfg.frames-len(services)} over_period={expired} "
          f"service_p95_us={p95 if p95 is not None else 'n/a'} "
          f"slot_max_us={max(r.slot_max for r in sent.values())} skew_max_us={max(r.skew_max for r in sent.values())}")
    print(f"RX verified={good} no_sync={cfg.frames-len(received)} failed_after_sync={len(received)-good} "
          f"verified_fps={good*1_000_000/tx_us:.5f} unique_Bps={good*FRAME_BYTES*1_000_000/tx_us:.2f}")
    print(f"RX packets A={got_a}/{sum(r.a for r in sent.values())} B={got_b}/{sum(r.b for r in sent.values())} "
          f"unique_A={unique_a} unique_B={unique_b} mirrored_both={copies} both_missing={paired_loss}")
    print("Synthetic payload only. Missing sync counts as no packets. Check RF overlap separately with instruments.")
    print("BENCH PASS" if passed else "PREVIEW / TARGET NOT MET")
    return 0 if passed else 1


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tx", type=Path, help="transmitter log")
    parser.add_argument("rx", type=Path, help="receiver log from the same run")
    args = parser.parse_args(argv)
    try:
        with args.tx.open(encoding="utf-8", errors="replace") as tx, args.rx.open(encoding="utf-8", errors="replace") as rx:
            return report(tx, rx)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    raise SystemExit(main())
