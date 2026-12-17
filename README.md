# CoralMedia

The media framework of the Coral player: container parsing, byte sources, codec interfaces, muxing and
the FFmpeg-backed implementations behind them.

Everything is one library, `coral-media` (`libcoral-media.a` / `libcoral-media.so`, `coral-media.lib`
/ `coral-media.dll`), built from the modules as object libraries, and one public include root:

```cpp
#include <coral/media/MediaFormat.h>
#include <coral/extractor/MediaExtractor.h>
#include <coral/codec/VideoDecoder.h>
#include <coral/muxer/MediaMuxer.h>
```

## Layout

```text
include/coral/media/         value types, buffers and utilities shared by every module
include/coral/executor/      asynchronous media task framework (lanes, quotas, child processes)
include/coral/datasource/    byte sources (file, HTTP, custom)
include/coral/extractor/     container demuxers
include/coral/codec/         decoder and encoder interfaces
include/coral/muxer/         container muxers
include/coral/ffcodec/       FFmpeg-backed implementations (optional module)
src/<module>/                sources, private headers and the module's build file
src/media-registry/          factories that pick an implementation at run time
examples/                    small programs over the public API
tests/<module>/              test suites, registered with CTest
third_party/                 libz, libyuv, libgtest and the prebuilt FFmpeg package
external/                    CoralCore, the foundation framework
scripts/                     dependency bootstrap and FFmpeg package fetch
```

## Async media executor

The `executor` module is the asynchronous task framework for media work that does not fit a plain
thread pool: transcodes that run for minutes, uploads that block on a socket, hardware encoders that
need a GPU, and child processes such as ffmpeg. It provides four execution lanes (`compute`, `io`,
`gpu`, `process`) with bounded prioritised queues and per-tenant fairness, an atomic resource quota
for GPU units, process slots, memory and temp disk, cooperative cancellation, queue/execution/total
timeouts, retries with backoff, a dead letter queue, a per-dependency circuit breaker, task-scoped
temporary workspaces, an ffmpeg child-process wrapper, metrics/observers, and a runtime-configurable
policy with an audit trail and rollback.

```cpp
#include <coral/executor/MediaExecutor.h>

coral::MediaThreadPoolExecutor executor(coral::MediaExecutorConfig::defaults());

auto spec = coral::MediaTaskSpec::create(coral::MediaTaskType::kTranscode)
    .withTenant("acme")
    .withPriority(coral::MediaTaskPriority::kHigh)
    .withIdempotencyKey("asset-42/720p")
    .withExecutionTimeout(std::chrono::minutes(10))
    .withResources({.memoryBytes = 512ull << 20, .tempDiskBytes = 2ull << 30});

auto handle = executor.submit(spec, [](coral::MediaTaskContext& context) {
  auto& workspace = context.workspace();
  // stream, decode, encode, spawn ffmpeg...
  context.reportProgress(0.5, "transcoding");
  return coral::MediaTaskResult::success();
});
handle.wait();
```

The module README, [src/executor/README.md](src/executor/README.md), documents the task model, the
scheduling and rejection policies, the resource quota, the subprocess and workspace guarantees, the
observability contract, the configuration rules, the shutdown modes and the testing strategy.

## Dependencies

`coral-media` links `coral-core` (the foundation framework: logging, tasks, utilities) and the static
`libz` and `libyuv`. The executor module uses CoralCore's `coral/core/task/` primitives directly and
links `minilog` for its structured log lines. The FFmpeg module, when enabled, is built against the
prebuilt FFmpeg package.

Every repository under `third_party/` and `external/` is a submodule declared `update = none`: in the
application tree the parent project already provides them, so a recursive update must not download
duplicates. A standalone checkout fetches them with the bootstrap tool:

```sh
./scripts/bootstrap.sh          # Linux, macOS, Git Bash
.\scripts\bootstrap.ps1         # Windows PowerShell
```

It checks out the pinned commit of each submodule (recursively: libz brings zlib, CoralCore brings
Minilog) and is safe to rerun. A directory that came from copying files rather than cloning stops the
tool; `--force` (`-Force`) replaces it and repairs a checkout whose index disagrees with its tree.

## Building

```sh
./scripts/bootstrap.sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

When a public or private header changes on a localized MSVC toolchain, rebuild cleanly:
`cmake --build build --clean-first`, or delete the build directory. The compiler translates its
include-tracking line to the system language, so Ninja can miss the header dependency and mix object
files compiled against different revisions, which surfaces as a crash at run time rather than a
compile error.

| Option | Default | Meaning |
| --- | --- | --- |
| `CORAL_BUILD_TESTS` | `ON` standalone / `OFF` as a subproject | Build the test suites |
| `CORAL_SUPPORTS_FFMPEG` | `OFF` (Linux: `ON`) | Build the `ffcodec` module against the FFmpeg package; on Linux it is the platform codec backend |
| `CORAL_FFMPEG_DIR` | auto | Directory that holds the FFmpeg package's `cmake/FFmpegConfig.cmake` |
| `CORAL_BUILD_LIBRARY_SHARED` | `OFF` | Build one shared object instead of the static archive |
| `CORAL_CORE_DIR` | `external/CoralCore` | Where the CoralCore checkout lives |
| `CORAL_SHARED_THIRD_PARTY_DIR` | `<repo>/../../third_party` | Where libz, libyuv and libgtest live |
| `CORAL_GTEST_DIR` | auto | Use a specific GoogleTest checkout |

As a subproject, add the directory and link the target; the parent supplies CoralCore, libz, libyuv
and GoogleTest, and the module never registers tests or examples of its own (the examples only build
in a standalone configure):

```cmake
add_subdirectory(CoralMedia)
target_link_libraries(my_player PRIVATE coral-media)
```

`CORAL_BUILD_LIBRARY_SHARED=ON` makes the framework a shared object for the whole tree; it forces the
dynamic CRT on Windows (one heap) and position-independent code, and the Windows DLL is installed next
to the program rather than into `lib`.

## FFmpeg

The `ffcodec` module needs the prebuilt FFmpeg package produced by
[CoralFrameworks/FfmpegBuilder](https://github.com/CoralFrameworks/FfmpegBuilder). Its layout is a
drop-in directory, one subdirectory per platform and architecture:

```text
third_party/ffmpeg/
  windows/x64/     include/, DLLs and import libraries
  linux/x86_64/    include/, libav*.so* and libsw*.so*
  android/<abi>/   include/, libffmpeg.so
  apple/<arch>/    include/, libav*.dylib
  cmake/FFmpegConfig.cmake    the FFmpeg::ffmpeg imported target
```

The Windows, Android and Apple package trees in this repository are the assets of the `v9.1`
release, byte for byte, so a standalone build links the same binaries that CI validates and a user
downloads. The checked-in Linux tree was rebuilt from the same FFmpeg 9.1 source with FfmpegBuilder's
Linux script to include `prores_ks` and the OpenH264/Kvazaar software encoders;
`third_party/ffmpeg/BUILD_INFO.txt` records the package and checksum.
`scripts/fetch-ffmpeg-linux.sh` downloads the
package from the FfmpegBuilder release (or accepts `CORAL_FFMPEG_DIR` / `FFMPEG_PACKAGE_URL`), verifies
its checksum and prints the directory to pass as `CORAL_FFMPEG_DIR`; it is what CI uses, so a broken
release asset fails here first:

```sh
CORAL_FFMPEG_DIR="$(./scripts/fetch-ffmpeg-linux.sh)" \
  cmake -S . -B build -DCORAL_SUPPORTS_FFMPEG=ON
```

The Linux shared libraries are LGPL-2.1-or-later and link `libdav1d.so.7` (the AV1 decoder). A program
that ships them must put the package directory on `LD_LIBRARY_PATH` or install the libraries
system-wide, and either depend on the distribution's `libdav1d7` or ship that library too. The
checked-in Linux package also carries the BSD-licensed OpenH264 and Kvazaar runtime libraries (plus
Crypto++ when Kvazaar links it) with their license texts; the FFmpeg libraries use a relative
`$ORIGIN` RUNPATH so those files resolve next to them.

Linux has no operating-system codec API comparable to Media Foundation or VideoToolbox, so FFmpeg
is the platform backend there and `CORAL_SUPPORTS_FFMPEG` defaults on. `src/codec/linux` is the
Linux platform layer: it keeps the built-in codec/extractor/muxer/audio-file factory contract and
delegates to the FFmpeg factories (with VAAPI, QSV and NVENC for hardware codecs). A build that
explicitly sets `CORAL_SUPPORTS_FFMPEG=OFF` on Linux keeps the portable container/codec code and has
no platform video/audio codec backend. The checked-in Linux package contains both `prores` and
`prores_ks` encoders and the BSD-licensed OpenH264 (`libopenh264`, H.264) and Kvazaar (`libkvazaar`,
HEVC) software encoders, so H.264/HEVC export works without a GPU. x264/x265 are GPL and remain out
of the LGPL package; the capability probe reports whichever software or hardware encoder the linked
FFmpeg actually contains.

## Installing

```sh
cmake --install build --prefix /opt/coral
```

```text
bin/coral-media.dll (Windows)   lib/libcoral-media.so (Linux/macOS)   lib/coral-media.lib
include/coral/{media,datasource,extractor,codec,muxer,ffcodec}
```

Private headers stay out of the install tree. The CMake package (`find_package(CoralMedia)`) is only
generated with `CORAL_INSTALL_CMAKE_PACKAGE=ON`.

## License

Apache License 2.0. The FFmpeg package that the `ffcodec` module links is LGPL-2.1-or-later; its
licenses are shipped with the vendored package in `third_party/ffmpeg/LICENSES`.
