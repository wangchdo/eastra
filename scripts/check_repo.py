#!/usr/bin/env python3
#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
# SPDX-License-Identifier: Apache-2.0
#
# Repository architectural and hygiene checker for eastra.
#
# Mechanically enforces the rules documented in ARCHITECTURE.md and
# docs/invariants.md, plus doc-link freshness and LF hygiene on changed
# files.  Every failure prints the rule and how to fix it.
#
# Usage:
#   python scripts/check_repo.py [--all-crlf]

import argparse
import pathlib
import re
import subprocess
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent

INCLUDE_RE = re.compile(r'^\s*#\s*include\s+[<"]([^>"]+)[>"]', re.M)
COMMENT_BLOCK_RE = re.compile(r'/\*.*?\*/', re.S)
COMMENT_LINE_RE = re.compile(r'//[^\n]*')
STRING_LIT_RE = re.compile(r'"(?:\\.|[^"\\])*"')

# Forbidden <eas/...> prefixes inside kernel/.
KERNEL_FORBIDDEN_INCLUDES = (
    "eas/drivers/",
    "eas/device.h",
    "eas/net/",
    "eas/audio/",
    "eas/bluetooth.h",
    "eas/shell.h",
    "eas/console.h",
    "eas/log.h",
    "eas/sd/",
    "eas/ipc/",
    "eas/input.h",
    "eas/app.h",
)

# Forbidden <eas/...> prefixes inside lib/ (console.h and log.h are allowed).
LIB_FORBIDDEN_INCLUDES = (
    "eas/drivers/",
    "eas/device.h",
    "eas/net/",
    "eas/audio/",
    "eas/bluetooth.h",
    "eas/shell.h",
    "eas/sd/",
    "eas/ipc/",
    "eas/input.h",
    "eas/app.h",
)

# The only eas/drivers/* headers arch/ may include (interrupt controllers).
ARCH_ALLOWED_DRIVER_INCLUDES = {
    "eas/drivers/gic_v2.h",
    "eas/drivers/plic_sifive.h",
}

# Subsystem headers drivers must not include unless explicitly designated.
DRIVER_SUBSYS_INCLUDES = (
    "eas/net/",
    "eas/input.h",
    "eas/sd/",
    "eas/shell.h",
    "eas/console.h",
    "eas/audio/",
    "eas/ipc/",
    "eas/bluetooth.h",
)

DRIVER_ALLOWED_SUBSYS = {
    "drivers/ethernet": ("eas/net/",),
    "drivers/input": ("eas/input.h",),
    "drivers/sd": ("eas/sd/",),
}

# Known legacy relative include allowlist (do not add new entries).
RELATIVE_INCLUDE_ALLOWLIST = {
    ("subsys/lvgl/font_file.c", "../fs/fatfs/ffconf.h"),
}

# Backticked paths in docs that intentionally refer to external projects
# (e.g. Zephyr / NCS files cited for comparison).
EXTERNAL_DOC_PATH_ALLOWLIST = {
    ("docs/nrf5340dk-bluetooth.md", "soc/nordic/nrf53/soc.c"),
}

SOURCE_LAYERS = (
    "lib",
    "arch",
    "kernel",
    "drivers",
    "subsys",
    "soc",
    "boards",
    "samples",
)

DOC_FILES = (
    "AGENTS.md",
    "ARCHITECTURE.md",
    "REVIEW.md",
)

# Backticked repo-relative paths checked for freshness in docs.
REPO_PATH_PREFIXES = (
    "docs/",
    "boards/",
    "scripts/",
    "kernel/",
    "arch/",
    "drivers/",
    "subsys/",
    "soc/",
    "include/",
    "samples/",
    "test/",
    "cmake/",
    ".githooks/",
)

REPO_ROOT_FILES = {
    "AGENTS.md",
    "ARCHITECTURE.md",
    "REVIEW.md",
    "README.md",
    "build.py",
    "CMakeLists.txt",
    "eas-config.cmake",
    ".gitattributes",
    ".clang-format",
}

BINARY_SUFFIXES = {
    ".png", ".jpg", ".jpeg", ".gif", ".bin", ".hex",
    ".elf", ".a", ".o", ".lib", ".pyc", ".pdf",
}


def iter_c_files(rel_dir):
    base = REPO_ROOT / rel_dir
    if not base.exists():
        return []
    return sorted(p for p in base.rglob("*") if p.suffix in (".c", ".h"))


def strip_c_comments_and_strings(text):
    text = COMMENT_BLOCK_RE.sub(lambda m: "\n" * m.group(0).count("\n"), text)
    text = COMMENT_LINE_RE.sub("", text)
    text = STRING_LIT_RE.sub('""', text)
    return text


def matches_prefix(inc, prefixes):
    return any(inc == p or inc.startswith(p) for p in prefixes)


def check_arch_deps():
    errors = []

    # 1. kernel/ must stay pure.
    for path in iter_c_files("kernel"):
        rel = path.relative_to(REPO_ROOT).as_posix()
        txt = path.read_text(encoding="utf-8", errors="replace")
        for inc in INCLUDE_RE.findall(txt):
            if matches_prefix(inc, KERNEL_FORBIDDEN_INCLUDES):
                errors.append(
                    f"[arch-deps] {rel}: forbidden include <{inc}> in kernel/.\n"
                    f"  Fix: keep kernel/ decoupled from drivers/subsystems "
                    f"(see ARCHITECTURE.md section 4, rule 1)."
                )

    # 2. lib/ stays foundational.
    for path in iter_c_files("lib"):
        rel = path.relative_to(REPO_ROOT).as_posix()
        txt = path.read_text(encoding="utf-8", errors="replace")
        for inc in INCLUDE_RE.findall(txt):
            if matches_prefix(inc, LIB_FORBIDDEN_INCLUDES):
                errors.append(
                    f"[arch-deps] {rel}: forbidden include <{inc}> in lib/.\n"
                    f"  Fix: keep lib/ below drivers and subsystems "
                    f"(see ARCHITECTURE.md section 4, rule 3)."
                )

    # 3. arch/ may touch eas/drivers/ only for interrupt controllers.
    for path in iter_c_files("arch"):
        rel = path.relative_to(REPO_ROOT).as_posix()
        txt = path.read_text(encoding="utf-8", errors="replace")
        for inc in INCLUDE_RE.findall(txt):
            if inc.startswith("eas/drivers/") and inc not in ARCH_ALLOWED_DRIVER_INCLUDES:
                errors.append(
                    f"[arch-deps] {rel}: arch/ may not include <{inc}>.\n"
                    f"  Fix: only interrupt controller headers "
                    f"({', '.join(sorted(ARCH_ALLOWED_DRIVER_INCLUDES))}) "
                    f"are allowed in arch/ (see ARCHITECTURE.md section 4, rule 5)."
                )

    # 4. Kernel-private headers (kernel/sched.h, kernel/mutex.h) must not leak.
    for layer in ("lib", "drivers", "subsys", "boards", "samples", "arch"):
        for path in iter_c_files(layer):
            rel = path.relative_to(REPO_ROOT).as_posix()
            txt = path.read_text(encoding="utf-8", errors="replace")
            for inc in INCLUDE_RE.findall(txt):
                if inc in ("mutex.h", "kernel/mutex.h"):
                    errors.append(
                        f"[arch-deps] {rel}: includes kernel-private header '{inc}'.\n"
                        f"  Fix: use public <eas/mutex.h> "
                        f"(see ARCHITECTURE.md section 4, rule 4)."
                    )
                elif inc in ("sched.h", "kernel/sched.h"):
                    if not (layer == "arch" and path.name == "trap.c"):
                        errors.append(
                            f"[arch-deps] {rel}: includes kernel-private header '{inc}'.\n"
                            f"  Fix: use public <eas/sched.h> or <eas/thread.h> "
                            f"(see ARCHITECTURE.md section 4, rule 4)."
                        )

    # 5. drivers/ must not use EAS_SYS_INIT, and stays below subsys/ except
    #    the three designated backend classes (ethernet, input, sd).
    for path in iter_c_files("drivers"):
        rel = path.relative_to(REPO_ROOT).as_posix()
        parts = path.relative_to(REPO_ROOT).parts
        drv_class = f"drivers/{parts[1]}" if len(parts) >= 2 else "drivers"
        raw = path.read_text(encoding="utf-8", errors="replace")
        txt = strip_c_comments_and_strings(raw)
        if re.search(r'\bEAS_SYS_INIT\b', txt):
            errors.append(
                f"[arch-deps] {rel}: EAS_SYS_INIT is forbidden under drivers/.\n"
                f"  Fix: initialize drivers through devicetree templates "
                f"(dt_init_early/dt_init_late; see docs/boot-init.md)."
            )
        allowed = DRIVER_ALLOWED_SUBSYS.get(drv_class, ())
        for inc in INCLUDE_RE.findall(raw):
            if matches_prefix(inc, DRIVER_SUBSYS_INCLUDES) and not matches_prefix(inc, allowed):
                errors.append(
                    f"[arch-deps] {rel}: driver class '{drv_class}' may not include <{inc}>.\n"
                    f"  Fix: keep drivers below subsystems; only ethernet/input/sd "
                    f"register into their own subsystem (see ARCHITECTURE.md section 4, rule 7)."
                )

    # 6. soc/ stays declarative only (no C/H/ASM sources).
    soc_dir = REPO_ROOT / "soc"
    if soc_dir.exists():
        for path in sorted(soc_dir.rglob("*")):
            if path.is_file() and path.suffix in (".c", ".h", ".S", ".s"):
                rel = path.relative_to(REPO_ROOT).as_posix()
                errors.append(
                    f"[arch-deps] {rel}: source file under soc/.\n"
                    f"  Fix: soc/ is declarative only (.dtsi, Kconfig); move code to "
                    f"drivers/ or arch/ (see ARCHITECTURE.md section 4, rule 8)."
                )

    # 7. No new cross-directory relative includes (../).
    for layer in SOURCE_LAYERS:
        for path in iter_c_files(layer):
            rel = path.relative_to(REPO_ROOT).as_posix()
            txt = path.read_text(encoding="utf-8", errors="replace")
            for inc in INCLUDE_RE.findall(txt):
                if inc.startswith("../") and (rel, inc) not in RELATIVE_INCLUDE_ALLOWLIST:
                    errors.append(
                        f"[arch-deps] {rel}: relative parent include '{inc}'.\n"
                        f"  Fix: expose a public header under include/eas/ instead "
                        f"of traversing with '../' (see ARCHITECTURE.md section 4, rule 9)."
                    )

    return errors


def check_kernel_no_fp():
    errors = []
    fp_re = re.compile(r'\b(float|double)\b')
    for path in iter_c_files("kernel"):
        rel = path.relative_to(REPO_ROOT).as_posix()
        txt = strip_c_comments_and_strings(
            path.read_text(encoding="utf-8", errors="replace")
        )
        for m in fp_re.finditer(txt):
            line = txt[:m.start()].count("\n") + 1
            errors.append(
                f"[kernel-no-fp] {rel}:{line}: floating-point type '{m.group(0)}' "
                f"in kernel/.\n"
                f"  Fix: kernel/ must stay integer-only; keep FP/SIMD confined to "
                f"arch/ (see docs/invariants.md)."
            )
    return errors


def check_doc_links():
    errors = []
    docs = [REPO_ROOT / f for f in DOC_FILES if (REPO_ROOT / f).exists()]
    docs_dir = REPO_ROOT / "docs"
    if docs_dir.exists():
        # Check tracked docs plus our canonical docs; skip untracked WIP notes
        # (such as docs/arm64-smp.md) that may mention planned files.
        tracked = set(
            subprocess.check_output(
                ["git", "ls-files", "docs"], cwd=REPO_ROOT, text=True
            ).splitlines()
        )
        for p in sorted(docs_dir.glob("*.md")):
            rel = p.relative_to(REPO_ROOT).as_posix()
            if rel in tracked or p.name in (
                "configuration.md", "boot-init.md", "invariants.md",
            ):
                docs.append(p)

    backtick_re = re.compile(r'`([^`\n]+)`')
    for doc in docs:
        rel_doc = doc.relative_to(REPO_ROOT).as_posix()
        txt = doc.read_text(encoding="utf-8", errors="replace")
        in_fence = False
        for lineno, line in enumerate(txt.splitlines(), 1):
            if line.strip().startswith("```"):
                in_fence = not in_fence
                continue
            if in_fence:
                continue
            for token in backtick_re.findall(line):
                token = token.strip()
                if any(ch in token for ch in (" ", "<", ">", "*", "{", "}", "$", ":")):
                    continue
                is_candidate = (
                    token in REPO_ROOT_FILES
                    or token.startswith(REPO_PATH_PREFIXES)
                )
                if not is_candidate:
                    continue
                if (rel_doc, token) in EXTERNAL_DOC_PATH_ALLOWLIST:
                    continue
                target = REPO_ROOT / token.rstrip("/")
                if not target.exists():
                    errors.append(
                        f"[doc-links] {rel_doc}:{lineno}: broken path reference "
                        f"`{token}`.\n"
                        f"  Fix: update the reference in {rel_doc} or restore "
                        f"the target path."
                    )
    return errors


def check_crlf(all_files=False):
    errors = []
    if all_files:
        candidates = subprocess.check_output(
            ["git", "ls-files"], cwd=REPO_ROOT, text=True
        ).splitlines()
    else:
        diff_out = subprocess.check_output(
            ["git", "diff", "--name-only", "HEAD"], cwd=REPO_ROOT, text=True
        ).splitlines()
        untracked_out = subprocess.check_output(
            ["git", "ls-files", "--others", "--exclude-standard"],
            cwd=REPO_ROOT, text=True,
        ).splitlines()
        candidates = sorted(set(diff_out) | set(untracked_out))

    for rel in candidates:
        p = REPO_ROOT / rel
        if not p.is_file() or p.suffix.lower() in BINARY_SUFFIXES:
            continue
        if b"\r\n" in p.read_bytes():
            errors.append(
                f"[crlf] {rel}: contains CRLF line endings.\n"
                f"  Fix: convert to LF (e.g. after running check_style.py --fix-c "
                f"on Windows; .gitattributes enforces eol=lf)."
            )
    return errors


def main():
    ap = argparse.ArgumentParser(
        description="Check eastra architecture boundaries, invariants, doc links, and LF endings."
    )
    ap.add_argument(
        "--all-crlf", action="store_true",
        help="check LF line endings across every tracked file (default: changed/untracked only)",
    )
    args = ap.parse_args()

    checks = [
        ("arch-deps", check_arch_deps),
        ("kernel-no-fp", check_kernel_no_fp),
        ("doc-links", check_doc_links),
        ("crlf", lambda: check_crlf(all_files=args.all_crlf)),
    ]

    total_errors = 0
    for name, fn in checks:
        errs = fn()
        if errs:
            total_errors += len(errs)
            for e in errs:
                print(e)
        else:
            print(f"[ok] {name}")

    if total_errors:
        print(f"\ncheck_repo: {total_errors} issue(s) found.")
        return 1
    print("check_repo: all checks passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
