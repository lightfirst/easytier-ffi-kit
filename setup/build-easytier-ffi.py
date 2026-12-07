#!/usr/bin/env python3
"""Build EasyTier's easytier-ffi cdylib for ss-delta.

EasyTier (https://github.com/EasyTier/EasyTier) is an LGPL-3.0 licensed
decentralized VPN. ss-delta loads its `easytier-ffi` crate at run time for
online Ad Hoc Play in no-tun mode, so the game needs the cdylib next to the
executable (or an absolute path in the multiplayer easytier_dll).

Usage, desktop (the machine the game runs on):
    python tools/build-easytier-ffi.py
    python tools/build-easytier-ffi.py --bin-dir build/vita3k/bin/RelWithDebInfo
    python tools/build-easytier-ffi.py --output build/easytier

Usage, Android (cross-compiles with the NDK; the game's APK is arm64-v8a):
    python tools/build-easytier-ffi.py --android
    python tools/build-easytier-ffi.py --android --bin-dir build/android/bin
    python tools/build-easytier-ffi.py --android --abi arm64-v8a,x86_64 --jni-libs build/jniLibs

Android needs an NDK (ANDROID_NDK_HOME, ANDROID_NDK_ROOT, NDK_HOME, an NDK
inside ANDROID_HOME/ANDROID_SDK_ROOT, or --ndk) and the Rust Android targets
(the script runs `rustup target add`). Plain cargo does the cross-compiling:
the script derives the NDK's clang wrappers (API 28 = the APK's minSdk by
default) and BINDGEN_EXTRA_CLANG_ARGS itself, so neither cargo-ndk nor exported
CC_* variables are needed. The BINDGEN arguments matter: kcp-sys's build script
hands bindgen the bare Rust triple (--target=aarch64-linux-android), and the
NDK's sysroot rejects an unversioned android triple since r26
(sys/cdefs.h: "Unversioned target triples are not supported!"); bindgen applies
the environment's arguments after the build script's own, so the script's
versioned --target (aarch64-linux-android28) wins. Any CC_*/CARGO_TARGET_*
variables left over from another NDK are overridden with a note. The libraries
land in <output>/<abi>/libeasytier_ffi.so, the layout CMake's EASYTIER_FFI_DIR
accepts for Android; the game's own Gradle project packs them into the APK next
to libss-delta.so (ss-delta docs/09-android.md, docs/EASYTIER.md, and
tools/build-android-apk.sh for the whole APK in one command).

Requirements: Rust (cargo), a C/C++ toolchain, CMake and protoc (EasyTier's
protobuf bindings are built with it); on Android additionally libclang (kcp-sys
generates its bindings with bindgen at build time). The NDK for the game's C++
side must be r27 or newer (docs/EASYTIER.md); the FFI itself links with older
ones too. EasyTier's default features pull in `tun`, `quic`, `kcp`,
`wireguard` and `upnp`; if a dependency fails to build, install its system
package (for example libclang for bindgen, or perl for openssl) and retry. The
resulting library is self-contained apart from the platform runtime.

The commit below is the one the integration was written against. It contains
the data-plane ABI v3 used by vita3k/net/online/et_dataplane.cpp.
"""

from __future__ import annotations

import argparse
import ctypes.util
import glob
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

PINNED_COMMIT = "dbd665d247bfdb50a5a31e9897c72dc0a3e44154"
REPO = "https://github.com/EasyTier/EasyTier.git"

# The APK's ABIs (android/app/build.gradle: arm64-v8a, x86_64; ss-delta's own app: arm64-v8a)
# ABI -> (rust target, clang target prefix, sysroot include triple). The clang
# triple differs from rust's on armeabi-v7a: the NDK's wrappers and headers use
# armv7a-linux-androideabi<api> and arm-linux-androideabi.
ANDROID_ABIS = {
    "arm64-v8a": ("aarch64-linux-android", "aarch64-linux-android", "aarch64-linux-android"),
    "armeabi-v7a": ("armv7-linux-androideabi", "armv7a-linux-androideabi", "arm-linux-androideabi"),
    "x86_64": ("x86_64-linux-android", "x86_64-linux-android", "x86_64-linux-android"),
}
# Android's smallest page size a shared library must be aligned for (4 KiB devices run 16 KiB
# aligned code too, 16 KiB devices refuse 4 KiB aligned code: Android 15 and newer)
PAGE_ALIGN_FLAG = "-C link-arg=-Wl,-z,max-page-size=16384"


def run(cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None) -> None:
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=str(cwd) if cwd else None, check=True, env=env)


def artifact_names() -> list[str]:
    if sys.platform == "win32":
        return ["easytier_ffi.dll"]
    if sys.platform == "darwin":
        return ["libeasytier_ffi.dylib"]
    return ["libeasytier_ffi.so"]


def find_artifact(target_dir: Path) -> Path | None:
    for name in artifact_names():
        candidate = target_dir / name
        if candidate.is_file():
            return candidate
    return None


def check_protoc() -> bool:
    if os.environ.get("PROTOC") or shutil.which("protoc"):
        return True
    print("error: protoc not found. EasyTier's build generates its protobuf types with it;\n"
          "       install protobuf-compiler (Debian/Ubuntu), protobuf (Homebrew) or set PROTOC.",
          file=sys.stderr)
    return False


def find_ndk(explicit: str) -> Path | None:
    """The NDK to cross-compile with: --ndk, then the usual environment variables."""
    if explicit:
        ndk = Path(explicit).resolve()
        return ndk if ndk.is_dir() else None
    for var in ("ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "NDK_HOME"):
        value = os.environ.get(var)
        if value and Path(value).is_dir():
            return Path(value).resolve()
    for var in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        sdk = os.environ.get(var)
        if not sdk:
            continue
        ndks = Path(sdk) / "ndk"
        if ndks.is_dir():
            found = sorted((d for d in ndks.iterdir() if d.is_dir()), reverse=True)
            if found:
                return found[0]
    return None


def ndk_major(ndk: Path | None) -> int:
    """The NDK's r-number from source.properties (Pkg.Revision), 0 when unknown."""
    if not ndk:
        return 0
    properties = ndk / "source.properties"
    try:
        for line in properties.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.strip().startswith("Pkg.Revision"):
                return int(line.split("=")[1].strip().split(".")[0])
    except (OSError, ValueError, IndexError):
        pass
    return 0


def ndk_host_tag(ndk: Path) -> str | None:
    prebuilt = ndk / "toolchains" / "llvm" / "prebuilt"
    if not prebuilt.is_dir():
        return None
    for tag in ("linux-x86_64", "darwin-x86_64", "darwin-arm64", "windows-x86_64"):
        if (prebuilt / tag / "sysroot").is_dir():
            return tag
    return None


def libclang_available() -> bool:
    """Whether bindgen can load a libclang. A soft check: find_library misses
    versioned installs (libclang-18.so.18), so a miss is a warning, not an error."""
    if ctypes.util.find_library("clang"):
        return True
    for pattern in ("/usr/lib/llvm-*/lib*/libclang.so*",
                    "/usr/lib/*/libclang.so*",
                    "/usr/local/lib/libclang.so*",
                    "/opt/homebrew/lib/libclang.so*",
                    "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/libclang.dylib"):
        if glob.glob(pattern):
            return True
    return os.environ.get("LIBCLANG_PATH", "")


def android_build_env(ndk: Path, host_tag: str, platform: int,
                      specs: list[tuple[str, str, str]]) -> tuple[dict[str, str], list[str]]:
    """The environment for a cross cargo build: the NDK's clang wrappers for every
    target, plus BINDGEN_EXTRA_CLANG_ARGS with a versioned android triple.

    specs: per-ABI (rust target, clang target prefix, sysroot include triple).
    Returns (env, notes); notes lists the variables that came from the environment
    with another value (stale wrappers of another NDK, usually) and were replaced.
    """
    env = dict(os.environ)
    notes: list[str] = []
    toolchain = ndk / "toolchains" / "llvm" / "prebuilt" / host_tag
    sysroot = toolchain / "sysroot"

    for rust, clang_prefix, _include in specs:
        clang = toolchain / "bin" / f"{clang_prefix}{platform}-clang"
        # cc crate: CC_<triple> / CC_<triple-with-underscores> (lowercase, as the
        # triple is); cargo: CARGO_TARGET_<TRIPLE>_LINKER (uppercase).
        for var, value in (
            ("CC_" + rust.replace("-", "_"), str(clang)),
            ("CXX_" + rust.replace("-", "_"), str(clang) + "++"),
            ("AR_" + rust.replace("-", "_"), str(toolchain / "bin" / "llvm-ar")),
            ("CARGO_TARGET_" + rust.upper().replace("-", "_") + "_LINKER", str(clang)),
        ):
            old = env.get(var)
            if old and old != value:
                notes.append(f"{var}={old} -> {value}")
            env[var] = value

    # kcp-sys's build script passes the bare Rust triple to bindgen's clang
    # (--target=aarch64-linux-android), which the NDK's sysroot refuses since r26
    # (sys/cdefs.h: "Unversioned target triples are not supported!"). bindgen
    # extends the build script's clang_args with the environment's
    # BINDGEN_EXTRA_CLANG_ARGS[_<target>], and clang's last --target wins, so the
    # versioned triple here fixes the sysroot's headers. cargo-ndk sets none of
    # this, which is why plain cargo with these variables is used instead.
    generic_set = False
    for rust, clang_prefix, include in specs:
        args = shlex.join((
            f"--sysroot={sysroot.as_posix()}",
            f"--target={clang_prefix}{platform}",
            f"-I{(sysroot / 'usr' / 'include').as_posix()}",
            f"-I{(sysroot / 'usr' / 'include' / include).as_posix()}",
        ))
        var = "BINDGEN_EXTRA_CLANG_ARGS_" + rust.replace("-", "_")
        old = env.get(var)
        if old and old != args:
            notes.append(f"{var}={old} -> {args}")
        env[var] = args
        if not generic_set:  # the generic variable is the fallback: set it once
            old = env.get("BINDGEN_EXTRA_CLANG_ARGS")
            if old and old != args:
                notes.append(f"BINDGEN_EXTRA_CLANG_ARGS={old} -> {args}")
            env["BINDGEN_EXTRA_CLANG_ARGS"] = args
            generic_set = True
    env["ANDROID_NDK_HOME"] = str(ndk)
    env["ANDROID_NDK_ROOT"] = str(ndk)
    return env, notes


def ensure_rust_targets(targets: list[str]) -> bool:
    rustup = shutil.which("rustup")
    if not rustup:
        return False
    installed = subprocess.run([rustup, "target", "list", "--installed"],
                               capture_output=True, text=True, check=False)
    missing = [t for t in targets if t not in (installed.stdout or "").split()]
    if missing:
        run([rustup, "target", "add", *missing])
    return True


def copy_artifact(artifact: Path, dest: Path, label: str) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(artifact, dest)
    print(f"copied {artifact} -> {dest}  ({label})")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    root = Path(__file__).resolve().parent.parent
    parser.add_argument("--source", default=str(root / "build" / "easytier-src"),
                        help="where to clone EasyTier (default: build/easytier-src)")
    parser.add_argument("--output", default="",
                        help="where to copy the cdylib (default: build/easytier, or "
                             "build/easytier-android with --android, one <abi>/ folder each)")
    parser.add_argument("--bin-dir", default="",
                        help="also copy it next to the game: the executable's folder on a PC, "
                             "or the folder with libss-delta.so on Android (the APK's jniLibs source)")
    parser.add_argument("--jni-libs", default="",
                        help="Android: also copy it to <dir>/<abi>/libeasytier_ffi.so, the layout "
                             "the Gradle project takes as its jniLibs folder")
    parser.add_argument("--tag", default=PINNED_COMMIT,
                        help=f"EasyTier commit or tag (default: {PINNED_COMMIT})")
    parser.add_argument("--jobs", default="", help="cargo --jobs")
    parser.add_argument("--no-fetch", action="store_true",
                        help="do not clone or fetch; use the existing --source checkout")
    parser.add_argument("--android", action="store_true",
                        help="cross-compile for Android with the NDK instead of for this machine")
    parser.add_argument("--abi", default="arm64-v8a",
                        help="Android: comma-separated ABIs (default: arm64-v8a, the ss-delta APK's)")
    parser.add_argument("--ndk", default="",
                        help="Android: the NDK's folder (default: ANDROID_NDK_HOME, ANDROID_NDK_ROOT, "
                             "NDK_HOME, or the newest inside ANDROID_HOME/ANDROID_SDK_ROOT)")
    parser.add_argument("--platform", type=int, default=28,
                        help="Android: minimum API level for the clang wrappers (default: 28, "
                             "ss-delta's minSdk)")
    parser.add_argument("--no-page-align", action="store_true",
                        help="Android: skip the 16 KiB page alignment of the library")
    args = parser.parse_args()

    source = Path(args.source).resolve()
    output = Path(args.output).resolve() if args.output else root / "build" / (
        "easytier-android" if args.android else "easytier")
    bin_dir = Path(args.bin_dir).resolve() if args.bin_dir else None
    jni_libs = Path(args.jni_libs).resolve() if args.jni_libs else None

    if not shutil.which("cargo"):
        print("error: cargo not found. Install Rust from https://rustup.rs and retry.", file=sys.stderr)
        return 1
    if not check_protoc():
        return 1

    # ---- Android: check what can fail before the (large) clone ----
    abis: list[str] = []
    specs: list[tuple[str, str, str]] = []
    ndk: Path | None = None
    tag: str | None = None
    if args.android:
        try:
            abis = [a.strip() for a in args.abi.split(",") if a.strip()]
            specs = [ANDROID_ABIS[a] for a in abis]
        except KeyError as bad:
            print(f"error: unknown ABI {bad.args[0]!r}; choose from {', '.join(ANDROID_ABIS)}",
                  file=sys.stderr)
            return 1

        ndk = find_ndk(args.ndk)
        if not ndk:
            print("error: Android NDK not found. Install it with Android Studio's SDK Manager, then\n"
                  "       set ANDROID_NDK_HOME, or pass --ndk <folder>.", file=sys.stderr)
            return 1
        tag = ndk_host_tag(ndk)
        if not tag:
            print(f"error: {ndk} has no toolchains/llvm/prebuilt/<host>/sysroot: not an NDK folder",
                  file=sys.stderr)
            return 1
        print(f"NDK: {ndk} (r{ndk_major(ndk) or '?'}, {tag})")
        major = ndk_major(ndk)
        if major and major < 27:
            print("note: the NDK is r%d; the FFI builds with it, but the game's C++ needs r27 or\n"
                  "      newer (std::ranges::to; see docs/EASYTIER.md) — build the APK with a\n"
                  "      newer NDK." % major, file=sys.stderr)
        if not libclang_available():
            print("note: no libclang found: kcp-sys's build script runs bindgen, which loads it.\n"
                  "      If cargo later fails to generate bindings, install it\n"
                  "      (Debian/Ubuntu: sudo apt install libclang-dev) or set LIBCLANG_PATH.",
                  file=sys.stderr)
        toolchain = ndk / "toolchains" / "llvm" / "prebuilt" / tag
        for spec in specs:
            wrapper = toolchain / "bin" / f"{spec[1]}{args.platform}-clang"
            if not wrapper.is_file():
                print(f"error: {wrapper} does not exist: the NDK has no {spec[1]}{args.platform}\n"
                      "       wrapper (API levels above the NDK's maximum), pass a lower --platform.",
                      file=sys.stderr)
                return 1

        if not ensure_rust_targets([spec[0] for spec in specs]):
            print(f"error: rustup not found; install these targets yourself: "
                  f"{' '.join(spec[0] for spec in specs)}", file=sys.stderr)
            return 1

    if not args.no_fetch:
        if not (source / ".git").exists():
            source.parent.mkdir(parents=True, exist_ok=True)
            run(["git", "clone", REPO, str(source)])
        run(["git", "-C", str(source), "fetch", "--depth", "1", "origin", args.tag])
        run(["git", "-C", str(source), "checkout", "--force", args.tag])

    cargo_args = ["build", "-p", "easytier-ffi", "--release", "--features", "c-abi,ffi-dataplane"]
    if args.jobs:
        cargo_args += ["--jobs", args.jobs]

    if not args.android:
        run(["cargo", *cargo_args], cwd=source)
        target = source / "target" / "release"
        artifact = find_artifact(target)
        if not artifact:
            print(f"error: no easytier-ffi artifact in {target}", file=sys.stderr)
            return 1
        copy_artifact(artifact, output / artifact.name, "desktop")
        if bin_dir:
            copy_artifact(artifact, bin_dir / artifact.name, "next to the game")
        print("\nNext:")
        print("  * Put the library next to ss-delta.exe (or pass EASYTIER_FFI_DIR to CMake).")
        print("  * In the multiplayer section: network = online, room_code = <a code the host shares>.")
        print("  * Start the game and open Librom > Network > Ad Hoc Play.")
        return 0

    # ---- Android: build ----
    env, notes = android_build_env(ndk, tag, args.platform, specs)
    for note in notes:
        print(f"note: the environment had {note}", file=sys.stderr)
    if not args.no_page_align:
        flags = env.get("RUSTFLAGS", "").strip()
        env["RUSTFLAGS"] = f"{flags} {PAGE_ALIGN_FLAG}".strip()

    for abi, (rust, clang_prefix, _include) in zip(abis, specs):
        run(["cargo", *cargo_args, "--target", rust], cwd=source, env=env)
        artifact = source / "target" / rust / "release" / "libeasytier_ffi.so"
        if not artifact.is_file():
            print(f"error: no libeasytier_ffi.so for {abi} in {artifact.parent}", file=sys.stderr)
            return 1
        copy_artifact(artifact, output / abi / "libeasytier_ffi.so", f"Android {abi}")
        if jni_libs:
            copy_artifact(artifact, jni_libs / abi / "libeasytier_ffi.so", f"jniLibs {abi}")
        if bin_dir:
            if len(abis) > 1:
                print("note: --bin-dir takes one library, so only the first ABI is copied there")
            copy_artifact(artifact, bin_dir / "libeasytier_ffi.so", f"Android {abi}")

    print("\nNext (Android):")
    print(f"  * Pass -DEASYTIER_FFI_DIR={output} to the game's CMake: the library is copied into")
    print("    bin/ beside libss-delta.so, which the APK's Gradle project packs (docs/EASYTIER.md).")
    print("  * Or drop <abi>/libeasytier_ffi.so into the folder Gradle takes as its jniLibs.")
    print("  * On the device: settings > multiplayer > network = online, room_code = the host's code.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
