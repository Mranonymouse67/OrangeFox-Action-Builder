#!/usr/bin/env bash
# Building OrangeFox
cd ${GITHUB_WORKSPACE}/OrangeFox/fox_${MANIFEST_BRANCH}
set +e
source build/envsetup.sh
export ALLOW_MISSING_DEPENDENCIES=true

# Enable ccache if available.
# Android 12.1 compiles inside a sandbox where only out/ is writable,
# so the cache lives in out/.ccache during the build and is moved
# back to the workspace afterwards (for actions/cache).
if command -v ccache >/dev/null 2>&1; then
  export USE_CCACHE=1
  export CCACHE_EXEC="$(command -v ccache)"
  mkdir -p out
  rm -rf out/.ccache
  if [ -d "$CCACHE_DIR" ]; then mv "$CCACHE_DIR" out/.ccache; else mkdir -p out/.ccache; fi
  WORKSPACE_CCACHE="$CCACHE_DIR"
  export CCACHE_DIR="$PWD/out/.ccache"
  trap 'rm -rf "$WORKSPACE_CCACHE"; mv "$CCACHE_DIR" "$WORKSPACE_CCACHE" 2>/dev/null || true' EXIT
  if ccache -M "$CCACHE_MAXSIZE" && ccache -z; then
    echo "Compiler cache enabled: $CCACHE_EXEC ($CCACHE_DIR)"
  else
    echo "::warning::ccache initialization failed; continuing without cache."
    unset USE_CCACHE CCACHE_EXEC
  fi
else
  echo "::warning::ccache unavailable; continuing without cache."
  unset USE_CCACHE CCACHE_EXEC
fi
set -e

lunch twrp_${DEVICE_NAME}-eng && export FOX_BUILD_TYPE=Community && mka adbd ${BUILD_TARGET}image
