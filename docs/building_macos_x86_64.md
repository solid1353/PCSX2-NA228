# Build for Intel Macs

The macOS build is x86_64, which Apple Silicon Macs run through Rosetta.
PCSX2's arm64 build runs the EE, IOP and VUs on interpreters, which held the
fork to about 40% of full speed on an Apple Silicon Mac. Build it on any Mac,
from a clone of `extended-functionality` in a path without spaces or
parentheses: the dependency script uses unquoted build paths.

## One-time setup

Install full Xcode and complete its first-launch setup. Select that Xcode
with `xcode-select`. If `xcrun metal -v` fails, install its Metal toolchain
with `xcodebuild -downloadComponent MetalToolchain`.

Install CMake, NASM, and pkg-config. With Homebrew, run
`brew install cmake nasm pkgconf`.

The dependency script builds universal binaries, which hold x86_64. On
Xcode 27.2 and macOS 26 it needs these changes to a copy of
`.github/workflows/scripts/macos/build-dependencies-universal.sh`:

- `MACOSX_DEPLOYMENT_TARGET=12.0`, and MoltenVK's Xcode projects set to
  12.0 too before its `./fetchDependencies --macos`.
- In qtbase, `#include <arm_acle.h>` under `__aarch64__` in
  `src/corelib/thread/qyieldcpu.h`, and `-DFEATURE_dup3=OFF` on its
  `cmake` line.
- `"$CMAKE_ARCH_UNIVERSAL"` on RapidYAML's `cmake` line, which otherwise
  builds it for the host alone.

From the root of the clone, build the pinned dependencies into
`deps-x86_64` with that copy once. Repeat this step when the dependency
recipe changes.

```sh
bash <copy of build-dependencies-universal.sh> "$PWD/deps-x86_64"
```

## Build

From the root of the clone, run:

```sh
cmake -P tools/build-macos-x86_64.cmake
```

If Metal's compiler stops on a bus error, run it again with fewer jobs,
`cmake -Djobs=4 -P tools/build-macos-x86_64.cmake`.

This builds and packages `bin/PCSX2.app` with the executable at
`bin/PCSX2.app/Contents/MacOS/PCSX2`, and signs it ad hoc, without which
macOS won't start it. Run `ws pcsx2 deploy` to copy the app from
`@pcsx2_fork/bin/PCSX2.app` to `@pcsx2_dev/PCSX2.app`. Workshop writes
`portable.txt` alongside the deployed app so PCSX2 uses that directory
for its data.

Use the [fork's launch options](launch_options.md) with the bundled executable.
