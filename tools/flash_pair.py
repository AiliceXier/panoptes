"""Check the packaged images, verify both A3 board MACs, and flash the pair."""
import argparse
import hashlib
from pathlib import Path, PurePosixPath
import re
import shlex
import subprocess
import sys

FIRMWARE = Path(__file__).resolve().parents[1] / "firmware"
SCREEN_MAC = "28:84:85:8f:26:fc"
CAMERA_MAC = "28:84:85:88:aa:b4"

# The source tree contains these four archived files from upstream commit 90b58eb.
BASELINE = {
    "firmware/flash_args": "10955a41cc458ac08a50651fc470de3f8bb4fe50cecd5cbc3576059b771e5d9c",
    "firmware/a3_video.bin": "2e0989da5f9a8d88790f6d41d3c95bfd5d66a3ccf53c49a53ac002ec9df9764d",
    "firmware/bootloader/bootloader.bin": "98411b1629144eb414a7ceb1af09a7e8070fd012e1855b051d02f9b54bf6de18",
    "firmware/partition_table/partition-table.bin": "7f00b6c042a89b15b0cac534f82ed988caf29278ff5700b0c511eb1b5bb7c820",
}


def package_path(root, name):
    path = PurePosixPath(name)
    if (not path.parts or path.is_absolute() or ".." in path.parts or path.as_posix() != name
            or "\\" in name or ":" in name or root not in (root / path).resolve().parents):
        raise ValueError(f"Invalid package path: {name!r}")
    return root / path


def read_manifest(root):
    checksums = {}
    for line in package_path(root, "SHA256SUMS").read_text(encoding="utf-8").splitlines():
        entry = re.fullmatch(r"([0-9a-fA-F]{64}) [ *](.+)", line)
        if not entry:
            raise ValueError("Invalid SHA256SUMS entry")
        digest, name = entry.groups()
        package_path(root, name)
        if name in checksums:
            raise ValueError(f"Duplicate SHA256SUMS entry: {name}")
        checksums[name] = digest.lower()
    return checksums


def flash_images(root):
    # esptool 4.x expands @files with shlex.split on each line. IDF emits option/value
    # pairs followed by address/image pairs; every image must appear in the manifest.
    args = [arg for line in (root / "firmware/flash_args").read_text(encoding="utf-8").splitlines()
            for arg in shlex.split(line)]
    if len(args) % 2:
        raise ValueError("Incomplete option or address/image pair in flash_args")
    images = set()
    for option, value in zip(args[::2], args[1::2]):
        if option.startswith("--") and option[2:].replace("-", "_") in ("flash_mode", "flash_freq", "flash_size"):
            continue
        if not re.fullmatch(r"0[xX][0-9a-fA-F]+|[0-9]+", option) or value.startswith(("-", "@")):
            raise ValueError(f"Unexpected option or address in flash_args: {option}")
        package_path(root / "firmware", value)
        images.add(f"firmware/{value}")
    required = BASELINE.keys() - {"firmware/flash_args"}
    if not required <= images:
        raise ValueError("Missing A3 image in flash_args: " + ", ".join(sorted(required - images)))
    return images


def verify_package():
    root = FIRMWARE.parent.resolve()
    manifest = root / "SHA256SUMS"
    build = root / "BUILD.txt"
    baseline = not manifest.exists() and not build.exists()
    if baseline:
        checksums = BASELINE
    else:
        if not manifest.is_file() or not build.is_file():
            raise ValueError("The firmware package needs both BUILD.txt and SHA256SUMS")
        checksums = read_manifest(root)
        if not {"BUILD.txt", "firmware/flash_args"} <= checksums.keys():
            raise ValueError("SHA256SUMS must cover BUILD.txt and firmware/flash_args")

    for name, digest in checksums.items():
        data = package_path(root, name).read_bytes()
        if baseline and name == "firmware/flash_args":
            data = data.replace(b"\r\n", b"\n")  # Git for Windows may check out text as CRLF.
        if hashlib.sha256(data).hexdigest() != digest:
            source = "archived baseline" if baseline else "SHA256SUMS"
            raise ValueError(f"{name} does not match {source}")
    if baseline:
        return "Verified archived firmware (11/28 baseline)."

    missing = flash_images(root) - checksums.keys()
    if missing:
        raise ValueError("Flash images missing from SHA256SUMS: " + ", ".join(sorted(missing)))
    elf_ids = [line[len("elf_sha256="):] for line in build.read_text(encoding="utf-8").splitlines()
               if line.startswith("elf_sha256=")]
    with (root / "firmware/a3_video.bin").open("rb") as image:
        image.seek(0xb0)  # ESP-IDF 5.5.5 app descriptor's 32-byte ELF hash.
        embedded = image.read(32)
    if len(embedded) != 32 or elf_ids != [embedded.hex()]:
        raise ValueError("BUILD.txt elf_sha256 does not match the packaged a3_video.bin")
    return f"Verified firmware package: elf_sha256={embedded.hex()}"


def firmware_mode():
    build = FIRMWARE.parent / "BUILD.txt"
    if not build.exists():
        return "archived"
    modes = [line[5:] for line in build.read_text(encoding="utf-8").splitlines() if line.startswith("mode=")]
    if len(modes) != 1 or (modes[0] not in ("VGA-PROBE", "VGA-SWEEP", "FHSS") and not re.fullmatch(r"FIX-\d+", modes[0])):
        raise ValueError("Missing or invalid firmware mode in BUILD.txt")
    return modes[0]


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
    parser.add_argument("--check-only", action="store_true", help="Check the package without accessing serial ports")
    parser.add_argument("--probe", action="store_true", help="Flash the camera only with a VGA diagnostic package")
    parser.add_argument("--screen-port", default="COM18", help="Screen board serial port (default: COM18)")
    parser.add_argument("--camera-port", default="COM17", help="Camera board serial port (default: COM17)")
    args = parser.parse_args(argv)
    if not args.check_only and not args.probe and Path(args.screen_port) == Path(args.camera_port):
        parser.error("screen and camera must use different ports")
    try:
        print(verify_package())
        mode = firmware_mode()
        probe = mode in ("VGA-PROBE", "VGA-SWEEP")
    except (OSError, ValueError) as exc:
        raise SystemExit(f"Firmware verification failed: {exc}") from None
    if args.check_only:
        return
    if probe != args.probe:
        parser.error(f"{mode} requires --probe and can only be flashed to the camera"
                     if probe else "--probe requires a VGA-PROBE or VGA-SWEEP package")
    boards = [(args.camera_port, CAMERA_MAC)]
    if not probe:
        boards.insert(0, (args.screen_port, SCREEN_MAC))
    for port, mac in boards:
        if f"mac: {mac}" not in invoke(port, "read_mac", capture=True).lower():
            raise SystemExit(f"{port}: expected {mac}. Check the board and port.")
    for port, _ in boards:
        invoke(port, "-b", "460800", "--before", "default_reset", "--after", "hard_reset",
               "write_flash", "@flash_args")
    if probe:
        print(f"{mode} flashed to the A3 camera only. No live video. Restore the live pair after testing.")
    else:
        print("Both A3 boards verified and flashed. Live video starts automatically.")


if __name__ == "__main__":
    main()

