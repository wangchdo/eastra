#!/usr/bin/env python3
#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
# SPDX-License-Identifier: Apache-2.0
#
# Unified verification harness for eastra: style/repo checks, host CTest
# (native or via WSL on Windows), QEMU boot + shell test runner across all
# QEMU-capable boards, and optional real-hardware test runner.
#
# Usage examples:
#   python scripts/verify.py --style
#   python scripts/verify.py --host
#   python scripts/verify.py --qemu all --build
#   python scripts/verify.py --qemu arm64 raspi4b
#   python scripts/verify.py --hw nrf5340dk --port COM7 --build --flash
#   python scripts/verify.py --all --build

import argparse
import glob
import os
import pathlib
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
LOG_DIR = REPO_ROOT / "build" / "verify_logs"

QEMU_TARGETS = {
    "arm64": {
        "board": "qemu/arm64",
        "build_dir": "build/qemu_arm64",
        "exe": "qemu-system-aarch64",
        "args": ["-machine", "virt", "-cpu", "cortex-a53", "-m", "128M", "-smp", "1"],
    },
    "b-l475": {
        "board": "qemu/b-l475",
        "build_dir": "build/qemu_b-l475",
        "exe": "qemu-system-aarch64",
        "args": ["-machine", "b-l475e-iot01a", "-cpu", "cortex-m4"],
    },
    "riscv32": {
        "board": "qemu/riscv32",
        "build_dir": "build/qemu_riscv32",
        "exe": "qemu-system-riscv32",
        "args": ["-machine", "virt", "-bios", "none", "-m", "128M", "-smp", "1"],
    },
    "riscv64": {
        "board": "qemu/riscv64",
        "build_dir": "build/qemu_riscv64",
        "exe": "qemu-system-riscv64",
        "args": [
            "-machine", "virt", "-bios", "none", "-m", "128M", "-smp", "1",
            "-netdev", "user,id=net0", "-device", "e1000,netdev=net0",
        ],
    },
    "raspi4b": {
        "board": "raspi4b",
        "build_dir": "build/raspi4b",
        "exe": "qemu-system-aarch64",
        "args": ["-machine", "raspi4b", "-m", "2G", "-smp", "4"],
    },
}

QEMU_ORDER = ("arm64", "b-l475", "riscv32", "riscv64", "raspi4b")

FAIL_PATTERNS = re.compile(
    r"(^|\n)\s*FAIL:|\bFAILURE\(S\)|ALL FAILED|\bpanic\b|unhandled exception|"
    r"HardFault|UsageFault|BusFault|MemManage",
    re.I,
)


def find_qemu(exe_name):
    found = shutil.which(exe_name)
    if found:
        return found
    hints = []
    if os.environ.get("QEMU_DIR"):
        hints.append(pathlib.Path(os.environ["QEMU_DIR"]))
    if os.name == "nt":
        hints.extend([
            pathlib.Path(r"C:\msys64\ucrt64\bin"),
            pathlib.Path(r"C:\Program Files\qemu"),
        ])
    else:
        hints.append(pathlib.Path("/opt/qemu-10/bin"))
    for d in hints:
        for cand in (d / exe_name, d / f"{exe_name}.exe"):
            if cand.is_file():
                return str(cand)
    return None


def pick_free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def to_wsl_path(path):
    p = pathlib.Path(path).resolve()
    drive = p.drive.rstrip(":").lower()
    rest = p.as_posix()[len(p.drive):]
    return f"/mnt/{drive}{rest}"


def run_style(full_style=False):
    print("=== style & repo checks ===")
    cmd_style = [sys.executable, str(REPO_ROOT / "scripts" / "check_style.py")]
    if not full_style:
        cmd_style.append("--diff")
    r1 = subprocess.run(cmd_style, cwd=REPO_ROOT)
    r2 = subprocess.run(
        [sys.executable, str(REPO_ROOT / "scripts" / "check_repo.py")],
        cwd=REPO_ROOT,
    )
    ok = (r1.returncode == 0) and (r2.returncode == 0)
    print(f"[{'PASS' if ok else 'FAIL'}] style & repo")
    return ok


def run_host(ctest_args=None, force_wsl=False):
    print("=== host unit tests ===")
    ctest_extra = list(ctest_args or [])
    has_native_cc = any(shutil.which(c) for c in ("cc", "gcc", "clang", "cl"))
    use_wsl = force_wsl or (os.name == "nt" and not has_native_cc)

    if use_wsl:
        wsl = shutil.which("wsl.exe") or shutil.which("wsl")
        if not wsl:
            print("[FAIL] host: no native C compiler and wsl.exe not found.")
            return False
        wsl_src = to_wsl_path(REPO_ROOT)
        extra = " ".join(subprocess.list2cmdline([a]) for a in ctest_extra)
        script = (
            "set -euo pipefail; "
            f"SRC='{wsl_src}'; BUILD=/tmp/eastra_host; "
            'if [ ! -f "$BUILD/build.ninja" ]; then '
            '  rm -rf "$BUILD"; cmake -S "$SRC/test/host" -B "$BUILD" -GNinja; '
            "fi; "
            'cmake --build "$BUILD"; '
            f'ctest --test-dir "$BUILD" --output-on-failure {extra}'
        )
        r = subprocess.run([wsl, "-e", "bash", "-lc", script], cwd=REPO_ROOT)
        ok = r.returncode == 0
        print(f"[{'PASS' if ok else 'FAIL'}] host (WSL)")
        return ok

    build_dir = REPO_ROOT / "build_host"
    if not (build_dir / "CMakeCache.txt").exists():
        r = subprocess.run(
            ["cmake", "-S", str(REPO_ROOT / "test" / "host"), "-B", str(build_dir)],
            cwd=REPO_ROOT,
        )
        if r.returncode != 0:
            print("[FAIL] host configure")
            return False
    r = subprocess.run(["cmake", "--build", str(build_dir)], cwd=REPO_ROOT)
    if r.returncode != 0:
        print("[FAIL] host build")
        return False
    r = subprocess.run(
        ["ctest", "--test-dir", str(build_dir), "--output-on-failure", *ctest_extra],
        cwd=REPO_ROOT,
    )
    ok = r.returncode == 0
    print(f"[{'PASS' if ok else 'FAIL'}] host")
    return ok


def build_board(board, full=False):
    action = "--full" if full else "--build"
    cmd = [sys.executable, str(REPO_ROOT / "build.py"), action, board]
    print(f"--- build {board} ({action}) ---")
    r = subprocess.run(cmd, cwd=REPO_ROOT)
    return r.returncode == 0


def evaluate_console(output, commands, booted, all_cmds_returned):
    if not booted:
        return False, "boot prompt '$ ' not seen"
    if not all_cmds_returned:
        return False, "command timed out before prompt returned"
    m = FAIL_PATTERNS.search(output)
    if m:
        return False, f"failure marker matched: {m.group(0).strip()!r}"
    if "test_kernel" in commands and "[test_kernel] ALL PASSED" not in output:
        return False, "missing '[test_kernel] ALL PASSED'"
    return True, "ok"


def run_qemu_target(name, commands, do_build=False, do_full=False,
                    boot_timeout=30, cmd_timeout=150):
    spec = QEMU_TARGETS[name]
    elf = REPO_ROOT / spec["build_dir"] / "eastra.elf"

    if do_build or do_full or not elf.exists():
        if not build_board(spec["board"], full=do_full):
            print(f"[FAIL] qemu/{name}: build failed for {spec['board']}")
            return False

    exe = find_qemu(spec["exe"])
    if not exe:
        print(
            f"[FAIL] qemu/{name}: {spec['exe']} not found on PATH "
            f"(set QEMU_DIR or install QEMU)."
        )
        return False

    port = pick_free_port()
    LOG_DIR.mkdir(parents=True, exist_ok=True)
    log_path = LOG_DIR / f"qemu_{name}.log"

    cmd = [
        exe, *spec["args"],
        "-kernel", str(elf),
        "-display", "none", "-monitor", "none",
        "-serial", f"tcp:127.0.0.1:{port},server=on,wait=on",
    ]
    proc = subprocess.Popen(
        cmd, cwd=elf.parent,
        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
    )

    chunks = []
    sock = None
    booted = False
    all_returned = True
    err_note = ""

    def pump(duration_s):
        end = time.monotonic() + duration_s
        while time.monotonic() < end:
            try:
                data = sock.recv(4096)
                if not data:
                    break
                chunks.append(data.decode("utf-8", "replace"))
            except socket.timeout:
                pass
            except OSError:
                break

    def wait_for(marker, start_len, timeout_s):
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            pump(0.08)
            full = "".join(chunks)
            if full.find(marker, min(start_len, len(full))) >= 0:
                return True
            if proc.poll() is not None:
                return False
        return False

    try:
        deadline = time.monotonic() + 15.0
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                break
            try:
                s = socket.create_connection(("127.0.0.1", port), timeout=1.0)
                s.settimeout(0.05)
                sock = s
                break
            except OSError:
                time.sleep(0.1)

        if sock is None:
            stderr_txt = ""
            if proc.poll() is not None and proc.stderr:
                stderr_txt = proc.stderr.read().decode("utf-8", "replace").strip()
            err_note = f"QEMU did not open serial socket ({stderr_txt or 'timeout'})"
        else:
            booted = wait_for("$ ", 0, boot_timeout)
            if booted:
                for c in commands:
                    mark = len("".join(chunks))
                    sock.sendall((c + "\r").encode("ascii"))
                    if not wait_for("$ ", mark, cmd_timeout):
                        all_returned = False
                        break
                pump(0.3)
    finally:
        if sock is not None:
            try:
                sock.close()
            except OSError:
                pass
        if proc.poll() is None:
            proc.kill()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass

    output = "".join(chunks)
    log_path.write_text(output, encoding="utf-8", newline="\n")

    if err_note:
        ok, reason = False, err_note
    else:
        ok, reason = evaluate_console(output, commands, booted, all_returned)

    if ok:
        print(f"[PASS] qemu/{name} ({', '.join(commands)}) -> {log_path.relative_to(REPO_ROOT)}")
    else:
        print(f"[FAIL] qemu/{name}: {reason}")
        print(f"  log:   {log_path.relative_to(REPO_ROOT)}")
        print(f"  repro: python scripts/verify.py --qemu {name} --commands {','.join(commands)}")
        for line in output.splitlines():
            if FAIL_PATTERNS.search(line):
                print(f"    {line}")
    return ok


def find_jlink():
    found = shutil.which("JLink") or shutil.which("JLinkExe") or shutil.which("JLink.exe")
    if found:
        return found
    if os.name == "nt":
        exes = sorted(glob.glob(r"C:\Program Files\SEGGER\JLink*\JLink.exe"))
        if exes:
            return exes[-1]
    return None


def run_hw(target, port, commands, do_build=False, do_full=False, do_flash=False,
           baud=115200, boot_timeout=40, cmd_timeout=150, retries=3):
    try:
        import serial  # type: ignore
    except ImportError:
        print("[FAIL] hw: pyserial is required (pip install pyserial).")
        return False

    board = "nrf5340dk" if target == "nrf5340dk" else "stm32f407zg-explorer"
    build_dir = REPO_ROOT / "build" / board

    if do_build or do_full:
        if not build_board(board, full=do_full):
            print(f"[FAIL] hw/{target}: build failed")
            return False

    if do_flash:
        print(f"--- flash {board} ---")
        r = subprocess.run(["cmake", "--build", str(build_dir), "--target", "flash"], cwd=REPO_ROOT)
        if r.returncode != 0:
            print(f"[FAIL] hw/{target}: flash failed")
            return False

    try:
        ser = serial.Serial(port, baud, timeout=0.1)
    except Exception as exc:  # noqa: BLE001
        print(
            f"[FAIL] hw/{target}: cannot open {port}: {exc}\n"
            f"  Hint: close any serial monitor (MobaXterm / VS Code / PuTTY) holding {port}."
        )
        return False

    chunks = []
    lock = threading.Lock()
    stop = threading.Event()

    def reader():
        while not stop.is_set():
            try:
                data = ser.read(4096)
            except Exception:
                break
            if data:
                with lock:
                    chunks.append(data.decode("utf-8", "replace"))

    def whole():
        with lock:
            return "".join(chunks)

    def wait_prompt(start_len, timeout_s):
        end = time.monotonic() + timeout_s
        while time.monotonic() < end:
            s = whole()
            if s.find("$ ", min(start_len, len(s))) >= 0:
                return True
            time.sleep(0.1)
        return False

    tmp_jlink = None
    try:
        if target == "stm32":
            reset_cmd = [
                "openocd", "-f", "interface/stlink.cfg", "-f", "target/stm32f4x.cfg",
                "-c", "init", "-c", "reset halt",
                "-c", "resume [expr {[mrw 0x08000004] & ~1}]", "-c", "shutdown",
            ]
            reset_cwd = build_dir if build_dir.exists() else REPO_ROOT
        else:
            jlink = find_jlink()
            if not jlink:
                print("[FAIL] hw/nrf5340dk: JLink executable not found.")
                return False
            fd, tmp_jlink = tempfile.mkstemp(prefix="eastra_reset_", suffix=".jlink")
            os.close(fd)
            pathlib.Path(tmp_jlink).write_text("r\ng\nexit\n", encoding="ascii")
            reset_cmd = [
                jlink, "-device", "nrf5340_xxaa_app", "-if", "swd",
                "-speed", "4000", "-CommandFile", tmp_jlink,
            ]
            reset_cwd = REPO_ROOT

        t = threading.Thread(target=reader, daemon=True)
        t.start()

        mark = len(whole())
        r = subprocess.run(reset_cmd, cwd=reset_cwd, capture_output=True, text=True, timeout=90)
        if r.returncode != 0:
            print(f"[WARN] hw/{target}: reset rc={r.returncode}\n{(r.stderr or '')[-400:]}")

        booted = wait_prompt(mark, boot_timeout)
        all_returned = True
        if booted:
            for c in commands:
                cmd_ok = False
                for attempt in range(1, retries + 1):
                    m = len(whole())
                    ser.write((c + "\r").encode("ascii"))
                    if not wait_prompt(m, cmd_timeout):
                        all_returned = False
                        break
                    seg = whole()[m:]
                    # nRF JLink CDC UART can occasionally drop a character in
                    # scripted input, resulting in "unknown command".
                    if "unknown command" in seg.lower() and attempt < retries:
                        print(f"  [retry {attempt}/{retries}] garbled command on {port}, resending {c!r}")
                        continue
                    cmd_ok = True
                    break
                if not cmd_ok:
                    all_returned = False
                    break
            time.sleep(0.4)
    finally:
        stop.set()
        ser.close()
        if tmp_jlink and os.path.exists(tmp_jlink):
            os.remove(tmp_jlink)

    output = whole()
    LOG_DIR.mkdir(parents=True, exist_ok=True)
    log_path = LOG_DIR / f"hw_{target}.log"
    log_path.write_text(output, encoding="utf-8", newline="\n")

    ok, reason = evaluate_console(output, commands, booted, all_returned)
    if ok:
        print(f"[PASS] hw/{target} on {port} ({', '.join(commands)}) -> {log_path.relative_to(REPO_ROOT)}")
    else:
        print(f"[FAIL] hw/{target} on {port}: {reason}")
        print(f"  log: {log_path.relative_to(REPO_ROOT)}")
    return ok


def main():
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(line_buffering=True)
    ap = argparse.ArgumentParser(
        description="Unified eastra verification runner (style/repo, host CTest, QEMU, hardware)."
    )
    ap.add_argument("--all", action="store_true",
                    help="run --style, --host, and --qemu all")
    ap.add_argument("--style", action="store_true",
                    help="run check_style.py --diff and check_repo.py")
    ap.add_argument("--full-style", action="store_true",
                    help="with --style, run check_style.py over the whole tree")
    ap.add_argument("--host", action="store_true",
                    help="build and run test/host via CTest (auto-WSL on Windows)")
    ap.add_argument("--wsl", action="store_true",
                    help="force WSL for --host")
    ap.add_argument("--ctest-args", default="",
                    help="extra arguments forwarded to ctest (e.g. '-R test_mutex')")
    ap.add_argument("--qemu", nargs="*", metavar="TARGET",
                    help=f"run QEMU targets: 'all' or subset of {', '.join(QEMU_ORDER)}")
    ap.add_argument("--hw", choices=("nrf5340dk", "stm32"),
                    help="reset and run shell tests on connected real hardware")
    ap.add_argument("--port", default="",
                    help="serial port for --hw (e.g. COM7 for nrf5340dk, COM8 for stm32)")
    ap.add_argument("--build", action="store_true",
                    help="run incremental build.py --build before --qemu / --hw")
    ap.add_argument("--full", action="store_true",
                    help="run build.py --full before --qemu / --hw")
    ap.add_argument("--flash", action="store_true",
                    help="with --hw, flash the board before resetting")
    ap.add_argument("--commands", default="test_kernel",
                    help="comma-separated shell commands to run (default: test_kernel)")
    ap.add_argument("--timeout", type=int, default=150,
                    help="per-command timeout in seconds (default: 150)")
    ap.add_argument("--boot-timeout", type=int, default=30,
                    help="boot prompt timeout in seconds (default: 30)")
    args = ap.parse_args()

    if not (args.all or args.style or args.host or args.qemu is not None or args.hw):
        ap.print_help()
        return 2

    commands = [c.strip() for c in args.commands.split(",") if c.strip()]
    results = []

    if args.all or args.style:
        results.append(("style", run_style(full_style=args.full_style)))

    if args.all or args.host:
        extra = args.ctest_args.split() if args.ctest_args else []
        results.append(("host", run_host(ctest_args=extra, force_wsl=args.wsl)))

    qemu_list = None
    if args.all:
        qemu_list = list(QEMU_ORDER)
    elif args.qemu is not None:
        if not args.qemu or "all" in args.qemu:
            qemu_list = list(QEMU_ORDER)
        else:
            bad = [t for t in args.qemu if t not in QEMU_TARGETS]
            if bad:
                print(f"error: unknown QEMU target(s): {', '.join(bad)} "
                      f"(valid: {', '.join(QEMU_ORDER)}, all)", file=sys.stderr)
                return 2
            qemu_list = args.qemu

    if qemu_list:
        print("=== QEMU targets ===")
        for name in qemu_list:
            ok = run_qemu_target(
                name, commands,
                do_build=args.build, do_full=args.full,
                boot_timeout=args.boot_timeout, cmd_timeout=args.timeout,
            )
            results.append((f"qemu/{name}", ok))

    if args.hw:
        if not args.port:
            print("error: --hw requires --port (e.g. --port COM7)", file=sys.stderr)
            return 2
        print(f"=== hardware ({args.hw}) ===")
        ok = run_hw(
            args.hw, args.port, commands,
            do_build=args.build, do_full=args.full, do_flash=args.flash,
            boot_timeout=max(args.boot_timeout, 40), cmd_timeout=args.timeout,
        )
        results.append((f"hw/{args.hw}", ok))

    passed = sum(1 for _, ok in results if ok)
    total = len(results)
    print(f"\nverify summary: {passed}/{total} passed")
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())
