#!/usr/bin/env python3
#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#
# Populate a Raspberry Pi 4B boot card with everything eastra needs
# -- one implementation for every host OS (replaces the former
# raspi4b_sdcard.ps1 / raspi4b_sdcard.sh pair).
#
# Usage:
#   python scripts/raspi4b_sdcard.py [--build-dir DIR] [--prepare-disk]
#                                    [--force] [--dry-run] <boot-dir>
#
# <boot-dir>   the card's FAT32 boot partition: a drive letter (G,
#              G:\) on Windows, a mount point elsewhere -- or any
#              plain directory used to stage the files.
# --build-dir  eastra build tree holding kernel8.img, relative to
#              this checkout or the cwd (default build/hello, i.e.
#              "python build.py --app hello raspi4b").
#
# The default run only fills an existing FAT32 volume (one partition
# is enough, no rootfs needed) with:
#
#   start4.elf, fixup4.dat,                  VideoCore firmware and the board
#   bcm2711-rpi-4-b.dtb                      DTB, downloaded from
#                                            raspberrypi/firmware into
#                                            .cache/pi4_firmware
#   config.txt                               boards/raspi4b/config.txt
#   kernel8.img                              <build-dir>/kernel8.img
#
# Following NuttX and Zephyr, the firmware files are not part of the
# tree: the board directory holds what eastra builds and configures,
# and the download lives in the checkout's ignored .cache/ directory
# -- never inside a build tree, which "build.py --full" deletes --
# where this script refills it on demand.  eastra reads none of the
# three at run time (it muxes its own console pins, and its device
# tree is compiled in at build time), but every boot card known to
# work on this board carries them, so eastra's does too.
# bootcode.bin and overlays are not needed: the Pi 4 bootloader lives
# in the EEPROM.
#
# --prepare-disk erases the *whole disk* behind <boot-dir> first and
# recreates it as one FAT32 (LBA) partition -- the layout the Pi
# firmware expects: it boots the card's first FAT partition, at
# whatever offset, active flag or not.  Partitioning is the one step
# without a portable API, so it is automated where it can be and
# described where it cannot:
#
#   Windows   diskpart, from an elevated shell (checked up front)
#   Linux     prints the equivalent sfdisk + mkfs.vfat commands
#   macOS     prints the equivalent diskutil command
#
# --dry-run prints the plan and exits without touching disk or
# network; --force skips the --prepare-disk confirmation.
#
# Downloads use urllib, which honours the HTTPS_PROXY family of
# variables; when that fails on Windows the script retries through
# PowerShell, because a PAC-configured system proxy (invisible to
# urllib) is the common desktop setup and often the only route to
# GitHub.
#
# Exit code: 0 on success, 1 on failure (card not found, image not
# built, download failed, diskpart failed, user aborted).

import argparse
import ctypes
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
FIRMWARE_URL = "https://raw.githubusercontent.com/raspberrypi/firmware/master/boot"

# The checkout's ignored tool cache (".cache/" in .gitignore): the one
# place that is neither source nor a build tree, and survives
# "build.py --full".
CACHE_DIR = REPO_ROOT / ".cache" / "pi4_firmware"

# Repository-relative name -> smallest plausible size in bytes: a
# truncated file or an HTML error page saved under the name fails it.
FIRMWARE = {
    "start4.elf": 500_000,
    "fixup4.dat": 1_000,
    "bcm2711-rpi-4-b.dtb": 20_000,
}

# What counts as "a removable card" before anything destructive.
DISK_MIN_BYTES = 256 * 1024 * 1024
DISK_MAX_BYTES = 128 * 1024 * 1024 * 1024

LABEL = "EAstra_PI4B"


def step(msg):
    print(f"== {msg}")


def fail(msg):
    sys.exit(f"raspi4b_sdcard.py: {msg}")


# ---- boot directory / disk resolution -----------------------------------

def drive_root(spec):
    """'G', 'G:' or 'G:\\' -> 'G:\\' on Windows; anything else as given."""
    m = re.fullmatch(r"([A-Za-z])(?::[\\/]?)?", spec)
    if m and os.name == "nt":
        return f"{m.group(1).upper()}:\\"
    return spec


def windows_disk_of(root):
    """(disk number, description) of the disk holding drive `root`,
    through the PowerShell storage cmdlets."""
    letter = root[0]
    # BusType is an enum; spell it out so JSON carries a name, not a number.
    script = (
        f"$p = Get-Partition -DriveLetter {letter} -ErrorAction SilentlyContinue; "
        "if (-not $p) { exit 3 }; "
        "$d = Get-Disk -Number $p.DiskNumber; "
        "@{Number = $d.Number; FriendlyName = $d.FriendlyName; Size = $d.Size; "
        "BusType = \"$($d.BusType)\"} | ConvertTo-Json -Compress"
    )
    out = subprocess.run(["powershell", "-NoProfile", "-Command", script],
                         capture_output=True, text=True)
    if out.returncode != 0:
        fail(f"no partition carries drive letter {letter}")
    return json.loads(out.stdout.strip())


def windows_is_admin():
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except AttributeError:
        return False


def confirm_disk(disk, force):
    size_gb = disk["Size"] / 1024 ** 3
    print()
    print(f"About to ERASE disk {disk['Number']}: {disk['FriendlyName']}, "
          f"{size_gb:.2f} GB, {disk['BusType']}")
    print("Everything on the card is lost.")
    if force:
        return True
    return input("Type ERASE to continue: ").strip() == "ERASE"


def windows_prepare(disk, root, force, dry_run):
    """Repartition + format the disk as one FAT32 partition."""
    if not windows_is_admin():
        fail("--prepare-disk repartitions the card and needs an elevated "
             "shell (Run as administrator), or partition it by hand and "
             "rerun without --prepare-disk")
    if (disk["Number"] == 0 or disk["BusType"] not in ("USB", "SD")
            or not DISK_MIN_BYTES <= disk["Size"] <= DISK_MAX_BYTES):
        fail(f"refusing to repartition disk {disk['Number']} "
             f"({disk['FriendlyName']}, {disk['BusType']}): not a removable card")
    if not confirm_disk(disk, force):
        fail("aborted")
    letter = root[0]
    script = "\n".join([
        f"select disk {disk['Number']}",
        "clean",
        "create partition primary",
        f"format fs=fat32 quick label={LABEL}",
        "active",
        f"assign letter={letter}",
    ])
    if dry_run:
        step(f"would run diskpart on disk {disk['Number']}:\n{script}")
        return
    # diskpart takes its commands from a file, and the file in a
    # place it can read whatever the elevation changed the cwd to.
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
        f.write(script + "\n")
        script_path = f.name
    step(f"erasing disk {disk['Number']} (diskpart)")
    try:
        out = subprocess.run(["diskpart", "/s", script_path], capture_output=True)
    finally:
        os.unlink(script_path)
    # Wait for the volume to come back before trusting the exit code.
    for _ in range(50):
        if os.path.isdir(root):
            break
        time.sleep(0.2)
    if out.returncode != 0 or not os.path.isdir(root):
        fail("diskpart failed to recreate the volume; run an elevated "
             "shell interactively and check 'diskpart' output")


def manual_prepare_hint(root):
    """Other systems: the commands that do what --prepare-disk does."""
    if platform.system() == "Linux":
        print(f"--prepare-disk is automated on Windows only.  On Linux, with the\n"
              f"card's disk device in hand (lsblk), run as root:\n"
              f"\n"
              f"    sudo umount {root}\n"
              f"    echo 'label: dos, type=c' | sudo sfdisk /dev/sdX\n"
              f"    sudo mkfs.vfat -F 32 -n {LABEL} /dev/sdX1\n"
              f"\n"
              f"then mount the partition again and rerun without --prepare-disk.")
    else:
        print(f"--prepare-disk is automated on Windows only.  On macOS, with the\n"
              f"card's disk number in hand (diskutil list), run:\n"
              f"\n"
              f"    diskutil eraseDisk MS-DOS {LABEL} MBR diskN\n"
              f"\n"
              f"then rerun without --prepare-disk.")
    sys.exit(1)


# ---- firmware -----------------------------------------------------------

def _download_urllib(url, tmp):
    req = urllib.request.Request(url, headers={"User-Agent": "eastra-raspi4b-sdcard"})
    with urllib.request.urlopen(req, timeout=60) as r, open(tmp, "wb") as f:
        shutil.copyfileobj(r, f)


def _download_powershell(url, tmp):
    script = (f"Invoke-WebRequest -Uri '{url}' -UseBasicParsing "
              f"-TimeoutSec 120 -OutFile '{tmp}'")
    subprocess.run(["powershell", "-NoProfile", "-Command", script],
                   capture_output=True, check=True)


def download(url, tmp):
    """Fetch @p url into @p tmp.  urllib honours the HTTPS_PROXY family
    of variables; a PAC-configured system proxy -- the usual setup on
    Windows desktops, and the only way out on networks that reset
    direct connections to GitHub -- is invisible to it, so there
    PowerShell's Invoke-WebRequest steps in (it uses the system
    settings, PAC included)."""
    try:
        _download_urllib(url, tmp)
    except OSError:
        if os.name != "nt":
            raise
        _download_powershell(url, tmp)


def fetch(rel, dry_run):
    """Path of the firmware file in the local cache, downloading it
    on first use."""
    dst = CACHE_DIR / rel
    if dst.is_file() and dst.stat().st_size >= FIRMWARE[rel]:
        return dst
    url = f"{FIRMWARE_URL}/{rel}"
    if dry_run:
        step(f"would download {rel}")
        return dst
    dst.parent.mkdir(parents=True, exist_ok=True)
    step(f"downloading {rel}")
    tmp = dst.with_suffix(dst.suffix + ".part")
    for attempt in range(1, 4):
        try:
            download(url, tmp)
            if tmp.stat().st_size < FIRMWARE[rel]:
                raise OSError(f"too short ({tmp.stat().st_size} bytes)")
            os.replace(tmp, dst)
            return dst
        except (OSError, subprocess.CalledProcessError) as e:
            if attempt == 3:
                fail(f"could not download {rel} ({e}); fetch it by hand "
                     f"from {url} into {dst}, or set HTTPS_PROXY to a "
                     f"reachable proxy")
            print(f"   retry {attempt}/3: {e}")
            time.sleep(2)


# ---- populate -----------------------------------------------------------

def populate(root, kernel, dry_run):
    """Copy firmware, config and kernel onto the volume."""
    config = REPO_ROOT / "boards" / "raspi4b" / "config.txt"
    plan = [(fetch(rel, dry_run), Path(rel)) for rel in FIRMWARE]
    plan += [(kernel, Path("kernel8.img")), (config, Path("config.txt"))]

    for src, rel in plan:
        dst = root / rel
        step(f"{'would copy' if dry_run else 'copying'} {rel}")
        if dry_run:
            continue
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dst)
        if dst.stat().st_size != src.stat().st_size:
            fail(f"copy of {rel} came out short")
    if dry_run:
        return

    flush_volume(root)

    step("card contents:")
    for src, rel in plan:
        print(f"{(root / rel).stat().st_size:12,d}  {rel}")
    step(f"done -- eject '{root}' safely, put the card in the Pi, "
         f"open the console at 115200 8N1")


def flush_volume(root):
    """Best-effort flush of the card's volume (what "Safely Remove
    Hardware" does, minus the unmount).  Only for a drive's root: a
    staging directory is flushed by the OS like any other folder, and
    elsewhere than Windows the eject procedure is the user's."""
    if os.name != "nt" or root.parent != root:
        return
    try:
        path = f"\\\\.\\{root.drive}"
        handle = ctypes.windll.kernel32.CreateFileW(
            path, 0xC0000000, 0x3, None, 3, 0, None)
        if handle != -1:
            ctypes.windll.kernel32.FlushFileBuffers(handle)
            ctypes.windll.kernel32.CloseHandle(handle)
    except OSError:
        pass


# ---- main ---------------------------------------------------------------

def build_parser():
    p = argparse.ArgumentParser(
        prog="raspi4b_sdcard.py",
        description="Prepare a Raspberry Pi 4B boot card for eastra.",
    )
    p.add_argument("boot_dir", metavar="<boot-dir>",
                   help="drive letter / mount point of the card's FAT32 "
                        "partition, or any directory to stage the files in")
    p.add_argument("--build-dir", metavar="DIR", default="build/hello",
                   help="eastra build tree holding kernel8.img "
                        "(default build/hello)")
    p.add_argument("--prepare-disk", action="store_true",
                   help="erase and repartition the whole disk behind "
                        "<boot-dir> as one active FAT32 partition first")
    p.add_argument("--force", action="store_true",
                   help="no confirmation with --prepare-disk")
    p.add_argument("--dry-run", action="store_true",
                   help="print the plan, touch nothing")
    return p


def find_kernel(build_dir):
    """kernel8.img in a build tree given relative to the checkout or
    the cwd."""
    for base in (REPO_ROOT, Path.cwd()):
        k = base / build_dir / "kernel8.img"
        if k.is_file():
            return k
    fail(f"kernel8.img not found under '{build_dir}' -- build first: "
         f"python build.py --app hello raspi4b")


def main():
    ns = build_parser().parse_args()
    kernel = find_kernel(ns.build_dir)

    if ns.prepare_disk and ns.dry_run:
        # Nothing is resolved or written; report and stop early.
        step(f"dry run: kernel {kernel}")
        root = drive_root(ns.boot_dir)
        step(f"would prepare the disk behind '{root}' and populate it")
        return
    if ns.prepare_disk and os.name != "nt":
        manual_prepare_hint(drive_root(ns.boot_dir))

    root = drive_root(ns.boot_dir)
    if ns.prepare_disk:
        disk = windows_disk_of(root)
        step(f"'{root}' is disk {disk['Number']} "
             f"({disk['FriendlyName']}, {disk['Size'] / 1024 ** 3:.2f} GB, "
             f"{disk['BusType']})")
        windows_prepare(disk, root, ns.force, ns.dry_run)
    if not os.path.isdir(root):
        fail(f"'{root}' is not a directory")
    populate(Path(root), kernel, ns.dry_run)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit("raspi4b_sdcard.py: interrupted")
