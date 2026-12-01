"""Flash the two registered A3 boards using the independently verified release images."""
from pathlib import Path
import subprocess
import sys

FIRMWARE = Path(__file__).resolve().parents[1] / "firmware"
BOARDS = {"COM18": "28:84:85:8f:26:fc", "COM17": "28:84:85:88:aa:b4"}


def invoke(port, *args, capture=False):
    proc = subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32s3", "-p", port, *args],
                          cwd=FIRMWARE, stdout=subprocess.PIPE if capture else None,
                          stderr=subprocess.STDOUT if capture else None, text=True)
    if capture:
        print(proc.stdout, end="")
    proc.check_returncode()
    return proc.stdout or ""


def main():
    for path in ("bootloader/bootloader.bin", "partition_table/partition-table.bin", "a3_video.bin", "flash_args"):
        if not (FIRMWARE / path).is_file():
            raise SystemExit(f"Missing release file: {path}")
    for port, mac in BOARDS.items():
        if f"mac: {mac}" not in invoke(port, "read_mac", capture=True).lower():
            raise SystemExit(f"{port}: expected {mac}. Check the board and port.")
    for port in BOARDS:
        invoke(port, "-b", "460800", "--before", "default_reset", "--after", "hard_reset",
               "write_flash", "@flash_args")
    print("Both A3 boards verified and flashed. Live video starts automatically.")


if __name__ == "__main__":
    main()

