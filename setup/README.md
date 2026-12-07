# setup/ — building the FFI library / 构建 FFI 库

`build-easytier-ffi.py` builds EasyTier's `easytier-ffi` cdylib from the commit
the integration was written against
(`dbd665d247bfdb50a5a31e9897c72dc0a3e44154`) and copies it next to your game.
It is the script from the ss-delta tree, unchanged.

## Desktop

```sh
python setup/build-easytier-ffi.py --bin-dir <folder with your executable>
```

Outputs:

| Platform | File |
| --- | --- |
| Windows | `easytier_ffi.dll` |
| Linux | `libeasytier_ffi.so` |
| macOS | `libeasytier_ffi.dylib` |

Requirements: Rust (`cargo`), a C/C++ toolchain, CMake, `protoc`. On Windows,
the MSVC build tools. The first build downloads and compiles EasyTier's
dependency tree (10–25 minutes); `--no-fetch` reuses the checkout under
`build/easytier-src`.

## Android

```sh
python setup/build-easytier-ffi.py --android --bin-dir build/android/bin
# or straight into a jniLibs folder:
python setup/build-easytier-ffi.py --android --jni-libs build/jniLibs
```

Outputs `build/easytier/<abi>/libeasytier_ffi.so` (default ABI `arm64-v8a`;
`--abi arm64-v8a,x86_64` adds the emulator's). Requirements: an NDK
(`ANDROID_NDK_HOME`, `ANDROID_NDK_ROOT`, `NDK_HOME`, an NDK inside
`ANDROID_HOME`, or `--ndk`), the Rust Android targets (the script runs
`rustup target add`), and `libclang` for `kcp-sys`'s bindgen.

Two details the script handles and a hand-rolled build must keep:

* it derives the NDK's clang wrappers for API 28 and sets
  `BINDGEN_EXTRA_CLANG_ARGS` with a versioned triple
  (`aarch64-linux-android28`), because the NDK's sysroot rejects the bare
  `aarch64-linux-android` since r26;
* it links with `-Wl,-z,max-page-size=16384`, the alignment Android 15's 16 KiB
  pages require.

## 中文

`build-easytier-ffi.py` 从集成时所用的 EasyTier 提交
（`dbd665d247bfdb50a5a31e9897c72dc0a3e44154`）构建 `easytier-ffi` cdylib，并把它拷到
游戏旁边。脚本原样取自 ss-delta 源码树。

桌面：

```sh
python setup/build-easytier-ffi.py --bin-dir <你的可执行文件所在目录>
```

输出：Windows `easytier_ffi.dll`、Linux `libeasytier_ffi.so`、macOS
`libeasytier_ffi.dylib`。需要 Rust（`cargo`）、C/C++ 工具链、CMake、`protoc`；Windows
上还需要 MSVC 构建工具。首次构建会下载并编译 EasyTier 的依赖树（10–25 分钟）；
`--no-fetch` 复用 `build/easytier-src` 下的检出。

Android：

```sh
python setup/build-easytier-ffi.py --android --bin-dir build/android/bin
# 或直接输出到 jniLibs 目录：
python setup/build-easytier-ffi.py --android --jni-libs build/jniLibs
```

输出 `build/easytier/<abi>/libeasytier_ffi.so`（默认 ABI `arm64-v8a`；
`--abi arm64-v8a,x86_64` 会加上模拟器的架构）。需要 NDK（`ANDROID_NDK_HOME`、
`ANDROID_NDK_ROOT`、`NDK_HOME`、`ANDROID_HOME` 下的 NDK，或 `--ndk`）、Rust 的
Android target（脚本会执行 `rustup target add`），以及给 `kcp-sys` 的 bindgen 用的
`libclang`。

脚本处理了两件手工构建时必须保留的事：

* 它为 API 28 派生 NDK 的 clang 包装器，并用带版本的三元组
  （`aarch64-linux-android28`）设置 `BINDGEN_EXTRA_CLANG_ARGS`，因为 r26 起 NDK 的
  sysroot 不接受裸的 `aarch64-linux-android`；
* 它以 `-Wl,-z,max-page-size=16384` 链接，这是 Android 15 的 16 KiB 页所要求的对齐。
