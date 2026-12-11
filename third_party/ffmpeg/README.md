# FFmpeg prebuilt package

This directory is a prebuilt FFmpeg package, not an FFmpeg source checkout.

Layout:

```text
android/<abi>/include   FFmpeg public headers for that ABI
android/<abi>/libffmpeg.so
windows/<arch>/include  FFmpeg public headers
windows/<arch>/         import libraries, DLLs and the MinGW runtime DLLs
linux/<arch>/include    FFmpeg public headers
linux/<arch>/           shared FFmpeg libraries
apple/<arch>/include    FFmpeg public headers
apple/<arch>/           @rpath dylibs (linked with a static libdav1d for AV1)
cmake/FFmpegConfig.cmake imported FFmpeg::ffmpeg target
BUILD_INFO.txt          version and build settings
```

`CoralMedia/modules/ffcodec` includes `cmake/FFmpegConfig.cmake` and links `FFmpeg::ffmpeg`
when `CORAL_SUPPORTS_FFMPEG` is enabled.

The Android package keeps the headers and the library of each ABI together. The Windows package
is checked in. The Linux x86_64 package is also checked in under `linux/x86_64`; FfmpegBuilder's
`scripts/build-linux.sh` produces the same layout (and the CI publishes it as an artifact), so the
tree can be rebuilt or replaced without changing the framework.

## Linux symlinks

The Linux package stores its linker names (`libavcodec.so`, `libavcodec.so.63`, ...) as git symlinks.
A Windows checkout with `core.symlinks=false` turns them into small text files, and a Linux build then
fails with "is not an ELF library" (or the dynamic loader cannot map FFmpeg). Restore them with:

```bash
git config core.symlinks true
git checkout -- frameworks/CoralMedia/third_party/ffmpeg
```

or rebuild the package with FfmpegBuilder's `scripts/build-linux.sh`.

The shared libraries are replaceable: keeping the same FFmpeg major version is enough to swap
`libffmpeg.so`, the DLLs or the Linux `libav*.so` files without rebuilding the framework.
