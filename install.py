#!/usr/bin/env python3
"""PGT installer: builds the compiler and copies it with its libraries into a prefix.

Layout (the compiler finds everything relative to its own binary):

    <prefix>/bin/pgt
    <prefix>/lib/pgt/std/          standard library (documentation is skipped)
    <prefix>/lib/pgt/kernel/       linker scripts and runtime for freestanding builds
    <prefix>/lib/pgt/libpgtrt.a    runtime
    <prefix>/lib/pgt/libpgtstd.a   standard library bundle (used by the self-hosted compiler)

Usage:
    python3 install.py                     build and install into ~/.local
    python3 install.py --prefix /usr/local (run with sudo if the prefix is not writable)
    python3 install.py --no-build          install what is already in build/
    python3 install.py --vscode            also point VS Code's "pgt.compilerPath" at the new binary
    python3 install.py --uninstall
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
DOC_SUFFIXES = {".md", ".markdown", ".txt", ".rst"}
VSCODE_SETTINGS = [
    Path.home() / ".config/Code/User/settings.json",
    Path.home() / ".config/Code - OSS/User/settings.json",
    Path.home() / ".config/VSCodium/User/settings.json",
]


def say(msg):
    print(f"\033[1;34m==>\033[0m {msg}", flush=True)


def warn(msg):
    print(f"\033[1;33mwarning:\033[0m {msg}", file=sys.stderr, flush=True)


def die(msg):
    print(f"\033[1;31merror:\033[0m {msg}", file=sys.stderr, flush=True)
    sys.exit(1)


def run(cmd, **kw):
    print("   $", " ".join(str(c) for c in cmd), flush=True)
    return subprocess.run([str(c) for c in cmd], **kw)


def clean_env():
    """Environment without PGT_* overrides, so tests see what a user would see."""
    return {k: v for k, v in os.environ.items() if not k.startswith("PGT_") or k == "PGT_CACHE"}


# ---------------------------------------------------------------- build

def build(build_dir, jobs):
    for tool in ("cmake", "clang", "ar"):
        if not shutil.which(tool):
            die(f"'{tool}' is required to build PGT")
    gen = ["-G", "Ninja"] if shutil.which("ninja") and not (build_dir / "CMakeCache.txt").exists() else []

    say(f"configuring in {build_dir}")
    if run(["cmake", "-S", ROOT, "-B", build_dir, *gen, "-DCMAKE_BUILD_TYPE=Release"]).returncode:
        die("cmake configure failed")

    say("building the compiler and runtime")
    cmd = ["cmake", "--build", build_dir]
    if jobs:
        cmd += ["-j", str(jobs)]
    if run(cmd).returncode:
        die("build failed")

    say("building the standard library bundle (libpgtstd.a)")
    env = clean_env()
    env["PGT"] = str(build_dir / "pgt")
    if run(["bash", ROOT / "compiler/stdlib/build.sh", build_dir], env=env).returncode:
        warn("libpgtstd.a was not built; only the self-hosted compiler needs it")


# ---------------------------------------------------------------- install

def ignore_docs(_dir, names):
    return [n for n in names if Path(n).suffix.lower() in DOC_SUFFIXES]


def install(prefix, build_dir):
    exe = build_dir / "pgt"
    rt = build_dir / "libpgtrt.a"
    for f in (exe, rt):
        if not f.is_file():
            die(f"{f} not found: build first (run without --no-build)")

    bindir = prefix / "bin"
    libdir = prefix / "lib" / "pgt"
    try:
        bindir.mkdir(parents=True, exist_ok=True)
        libdir.parent.mkdir(parents=True, exist_ok=True)
    except PermissionError:
        die(f"no write access to {prefix}; run with sudo or choose another --prefix")

    # Replace lib/pgt as a whole, so packages removed from std do not linger.
    say(f"installing libraries into {libdir}")
    staging = Path(tempfile.mkdtemp(prefix=".pgt-install-", dir=libdir.parent))
    try:
        shutil.copytree(ROOT / "std", staging / "std", ignore=ignore_docs)
        shutil.copytree(ROOT / "runtime/kernel", staging / "kernel", ignore=ignore_docs)
        shutil.copy2(rt, staging / "libpgtrt.a")
        std_bundle = build_dir / "libpgtstd.a"
        if std_bundle.is_file():
            shutil.copy2(std_bundle, staging / "libpgtstd.a")
        else:
            warn("libpgtstd.a not found; skipped")
        if libdir.exists():
            shutil.rmtree(libdir)
        staging.rename(libdir)
    finally:
        if staging.exists():
            shutil.rmtree(staging, ignore_errors=True)

    # Copy to a temp name and rename: replacing a running binary (e.g. a live `pgt lsp`) is safe.
    say(f"installing the compiler into {bindir}")
    target = bindir / "pgt"
    tmp = bindir / ".pgt.new"
    shutil.copy2(exe, tmp)
    tmp.chmod(0o755)
    tmp.replace(target)
    return target


def uninstall(prefix):
    removed = False
    for p in (prefix / "bin" / "pgt", prefix / "lib" / "pgt"):
        if p.is_dir():
            shutil.rmtree(p)
        elif p.exists():
            p.unlink()
        else:
            continue
        say(f"removed {p}")
        removed = True
    if not removed:
        say(f"nothing to remove in {prefix}")


# ---------------------------------------------------------------- checks

def smoke_test(pgt):
    say("checking the installation")
    env = clean_env()
    out = subprocess.run([pgt, "--version"], capture_output=True, text=True, env=env)
    if out.returncode:
        die(f"{pgt} --version failed:\n{out.stderr}")
    print("   " + out.stdout.strip().replace("\n", "\n   "))

    with tempfile.TemporaryDirectory() as tmp:
        steps = [([pgt, "new", "hello"], "pgt new"), ([pgt, "run", "hello"], "pgt run")]
        for cmd, what in steps:
            r = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True, env=env, timeout=300)
            if r.returncode:
                die(f"{what} failed:\n{r.stdout}{r.stderr}")
        print("   hello project builds and runs:", r.stdout.strip().splitlines()[-1] if r.stdout.strip() else "ok")


def check_path(pgt):
    found = shutil.which("pgt")
    if found is None:
        warn(f"{pgt.parent} is not in PATH; add it to your shell config")
    elif Path(found).resolve() != pgt.resolve():
        warn(f"'pgt' in PATH is {found}, not {pgt}: remove the old one or put {pgt.parent} first in PATH")


def update_vscode(pgt):
    """Set "pgt.compilerPath" and drop a stale "pgt.stdPath" in VS Code user settings."""
    done = False
    for settings in VSCODE_SETTINGS:
        if not settings.is_file():
            continue
        text = settings.read_text(encoding="utf-8")
        value = json.dumps(str(pgt))
        new, n = re.subn(r'("pgt\.compilerPath"\s*:\s*)"(?:[^"\\]|\\.)*"', lambda m: m.group(1) + value, text)
        if n == 0:
            # Insert right after the opening brace of the top-level object.
            new, n = re.subn(r"^(\s*\{)", lambda m: f'{m.group(1)}\n    "pgt.compilerPath": {value},', text, count=1)
        # A stdPath pointing to a missing directory overrides the installed std; remove it.
        m = re.search(r'"pgt\.stdPath"\s*:\s*"((?:[^"\\]|\\.)*)"\s*,?[ \t]*\n?', new)
        if m and not Path(json.loads(f'"{m.group(1)}"')).is_dir():
            new = new[: m.start()] + new[m.end():]
        if new != text:
            shutil.copy2(settings, settings.with_name(settings.name + ".bak"))
            settings.write_text(new, encoding="utf-8")
            say(f"VS Code: {settings} now uses {pgt} (backup: {settings.name}.bak)")
        done = True
    if not done:
        warn("VS Code user settings not found; set \"pgt.compilerPath\" by hand")
    else:
        print('   restart the language server: Ctrl+Shift+P -> "PGT: Restart Language Server" (or reload the window)')


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description="Build and install the PGT compiler and its libraries.")
    ap.add_argument("--prefix", type=Path, default=Path.home() / ".local",
                    help="install prefix (default: ~/.local)")
    ap.add_argument("--build-dir", type=Path, default=ROOT / "build", help="CMake build directory (default: build/)")
    ap.add_argument("--no-build", action="store_true", help="do not build, install the existing build")
    ap.add_argument("-j", "--jobs", type=int, help="parallel build jobs")
    ap.add_argument("--no-test", action="store_true", help="skip the post-install check")
    ap.add_argument("--vscode", action="store_true", help='point VS Code\'s "pgt.compilerPath" at the installed compiler')
    ap.add_argument("--uninstall", action="store_true", help="remove an installation from the prefix")
    args = ap.parse_args()

    prefix = args.prefix.expanduser().resolve()
    if args.uninstall:
        uninstall(prefix)
        return

    build_dir = args.build_dir.expanduser().resolve()
    if not args.no_build:
        build(build_dir, args.jobs)
    pgt = install(prefix, build_dir)
    if not args.no_test:
        smoke_test(pgt)
    check_path(pgt)
    if args.vscode:
        update_vscode(pgt)
    say(f"done: {pgt}")


if __name__ == "__main__":
    main()
