#!/usr/bin/env bash
# Build aera-otaripper from source (Rust + NDK)
set -euo pipefail
TOOL="${GITHUB_WORKSPACE}/patches/aera_fastflash_ofox12/files/tools/aera-otaripper"
BIN="$TOOL/prebuilt/arm64/aera-otaripper"

# Rust toolchain (stable) with the Android arm64 target
if ! command -v rustup >/dev/null 2>&1; then
  curl -fsSL https://sh.rustup.rs | sh -s -- -y --profile minimal --default-toolchain none
fi
export PATH="$HOME/.cargo/bin:$PATH"
rustup toolchain install stable --profile minimal --target aarch64-linux-android
rustup default stable
rustc --version

# Android NDK r26d (the clean-up step removed the runner's own NDK)
curl -fsSL -o "${RUNNER_TEMP}/ndk.zip" https://dl.google.com/android/repository/android-ndk-r26d-linux.zip
unzip -q "${RUNNER_TEMP}/ndk.zip" -d "${RUNNER_TEMP}"
rm -f "${RUNNER_TEMP}/ndk.zip"
export ANDROID_NDK_ROOT="${RUNNER_TEMP}/android-ndk-r26d"
[ -d "$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin" ] \
  || { echo "::error::NDK r26d did not unpack as expected"; exit 1; }

# build from the source in the kit (dependencies pinned in Cargo.lock)
( cd "$TOOL/source" && cargo fetch --locked )
# Keep Rust build output in the compiler cache folder (ccache itself cannot
# cache rustc), so a source change only recompiles what changed.
if [ -n "${CCACHE_DIR:-}" ]; then
  mkdir -p "$CCACHE_DIR/otaripper-target"
  rm -rf "$TOOL/source/target"
  ln -s "$CCACHE_DIR/otaripper-target" "$TOOL/source/target"
  export CARGO_INCREMENTAL=0
fi
bash "$TOOL/build.sh"
file "$BIN"
file "$BIN" | grep -q "ARM aarch64" || { echo "::error::aera-otaripper is not an arm64 binary"; exit 1; }

# the build output must not be copied into bootable/recovery
rm -rf "$TOOL/source/target"
