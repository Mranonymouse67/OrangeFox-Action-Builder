#!/bin/sh
# In Alpine 3.22 arm64, /work = repo's build folder. Builds WPE WebKit into /work/webkit-root.
# Exits 75 when the time runs out; run again with the same ccache to continue.
set -eu
V=2.52.6
SHA=b2bafef2751625b7fdf530f230ff0f542ff0eeba3590c3a989d931b2a55c858e
sh /engine/deps.sh
apk add --no-cache ccache cmake samurai clang20 lld20 llvm20 perl ruby ruby-getoptlong python3 gperf unifdef \
  bison flex curl xz tar patch linux-headers coreutils gettext-dev
cd /work
[ -f wpe.tar.xz ] || curl -fsSL --retry 5 -o wpe.tar.xz "https://wpewebkit.org/releases/wpewebkit-$V.tar.xz"
echo "$SHA  wpe.tar.xz" | sha256sum -c -
mkdir -p /src && tar xJf wpe.tar.xz -C /src
cd /src/wpewebkit-$V
python3 /engine/patch_webkit.py .
export CC=clang-20 CXX=clang++-20 CCACHE_DIR=/work/ccache CCACHE_MAXSIZE=3G CCACHE_COMPILERCHECK=content \
  CCACHE_SLOPPINESS=time_macros,include_file_mtime,include_file_ctime
# The bubblewrap sandbox is off because the recovery's jail already confines every browser process
# (own user, no capabilities, private root, seccomp). WebKit cannot nest another one inside it.
cmake -S . -B /build -G Ninja -DPORT=WPE -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_LIBEXECDIR=libexec \
  -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
  -DCMAKE_C_FLAGS="-mcpu=cortex-a55+crypto -mtune=cortex-a78 -g0" \
  -DCMAKE_CXX_FLAGS="-mcpu=cortex-a55+crypto -mtune=cortex-a78 -g0" \
  -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld -DCMAKE_MODULE_LINKER_FLAGS=-fuse-ld=lld \
  -DCMAKE_EXE_LINKER_FLAGS="-fuse-ld=lld -Wl,-z,stack-size=2097152" \
  -DENABLE_BUBBLEWRAP_SANDBOX=OFF \
  -DENABLE_WPE_PLATFORM=ON -DENABLE_WPE_PLATFORM_HEADLESS=ON \
  -DENABLE_WPE_PLATFORM_DRM=OFF -DENABLE_WPE_PLATFORM_WAYLAND=OFF -DENABLE_WPE_LEGACY_API=OFF \
  -DUSE_GBM=OFF -DUSE_LIBDRM=ON -DUSE_SKIA=ON -DUSE_WOFF2=ON -DUSE_LCMS=ON \
  -DUSE_AVIF=OFF -DUSE_JPEGXL=OFF -DUSE_ATK=OFF -DUSE_FLITE=OFF -DUSE_LIBHYPHEN=OFF \
  -DUSE_LIBBACKTRACE=OFF -DUSE_SYSPROF_CAPTURE=OFF -DUSE_SYSTEM_SYSPROF_CAPTURE=OFF \
  -DENABLE_DOCUMENTATION=OFF -DENABLE_INTROSPECTION=OFF -DENABLE_JOURNALD_LOG=OFF \
  -DENABLE_MINIBROWSER=OFF -DENABLE_WEBDRIVER=OFF -DENABLE_PDFJS=OFF -DENABLE_WEBGL=OFF \
  -DENABLE_SPEECH_SYNTHESIS=OFF -DENABLE_GAMEPAD=OFF \
  -DENABLE_MEDIA_STREAM=OFF -DENABLE_MEDIA_RECORDER=OFF
# 16 GB for 4 jobs is enough for the unified sources
# -k 0: go on after an error, so that one run shows all of them and fills the compiler cache
code=0
timeout "${BUILD_SECONDS:-18000}" cmake --build /build -- -k 0 -j"$(nproc)" || code=$?
ccache -s
[ "$code" != 124 ] && [ "$code" != 143 ] || { echo "out of time, the next job continues"; exit 75; }
[ "$code" = 0 ] || exit "$code"
DESTDIR=/work/webkit-root cmake --install /build
llvm20-strip --strip-unneeded /work/webkit-root/usr/lib/libWPEWebKit-2.0.so.1 /work/webkit-root/usr/lib/libWPEPlatform*.so.* \
  /work/webkit-root/usr/libexec/wpe-webkit-2.0/* 2>/dev/null || true
ls -l /work/webkit-root/usr/lib
