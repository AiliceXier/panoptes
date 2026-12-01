"""Verify both A3 board MACs before flashing the images packaged with this script."""
import argparse
from pathlib import Path
import subprocess
import sys

FIRMWARE = Path(__file__).resolve().parents[1] / "firmware"
SCREEN_MAC = "28:84:85:8f:26:fc"
CAMERA_MAC = "28:84:85:88:aa:b4"


def invoke(port, *args, capture=False):
    proc = subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32s3", "-p", port, *args],
                          cwd=FIRMWARE, stdout=subprocess.PIPE if capture else None,
                          stderr=subprocess.STDOUT if capture else None, text=True)
    if capture:
        print(proc.stdout, end="")
    proc.check_returncode()
    return proc.stdout or ""


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screen-port", default="COM18", help="Screen board serial port (default: COM18)")
    parser.add_argument("--camera-port", default="COM17", help="Camera board serial port (default: COM17)")
    args = parser.parse_args(argv)
    if Path(args.screen_port) == Path(args.camera_port):
        parser.error("screen and camera must use different ports")
    boards = ((args.screen_port, SCREEN_MAC), (args.camera_port, CAMERA_MAC))
    for path in ("bootloader/bootloader.bin", "partition_table/partition-table.bin", "a3_video.bin", "flash_args"):
        if not (FIRMWARE / path).is_file():
            raise SystemExit(f"Missing release file: {path}")
    for port, mac in boards:
        if f"mac: {mac}" not in invoke(port, "read_mac", capture=True).lower():
            raise SystemExit(f"{port}: expected {mac}. Check the board and port.")
    for port, _ in boards:
        invoke(port, "-b", "460800", "--before", "default_reset", "--after", "hard_reset",
               "write_flash", "@flash_args")
    print("Both A3 boards verified and flashed. Live video starts automatically.")


if __name__ == "__main__":
    main()

