#!/bin/sh
# In Alpine 3.22 arm64. Input: /work/webkit-root, /work/plugin (AERA sources), /work/stage (their
# runtime, for fonts, ICU data and certificates). Output: /work/stage with our engine, and
# /work/test/worker for test_frames.py.
set -eu
sh /engine/deps.sh
apk add --no-cache python3 binutils libvpx opus openh264 fdk-aac orc
cp -a /work/webkit-root/. /
S=/work/plugin/source
python3 /engine/patch_worker.py $S/protocol.hpp $S/worker.cpp
F="$(pkg-config --cflags --libs wpe-webkit-2.0 wpe-platform-2.0 wpe-platform-headless-2.0 gio-unix-2.0 libsoup-3.0 epoxy)"
mkdir -p /work/test
g++ -std=c++17 -O2 -Wall -Wextra $S/worker.cpp -o /work/worker $F -Wl,-z,relro,-z,now,-z,stack-size=2097152
g++ -std=c++17 -O2 -DFOX_BROWSER_TEST $S/worker.cpp -o /work/test/worker $F
strip /work/worker
gcc -std=c11 -Os -fPIC -shared -fvisibility=hidden $S/gst_aera_audio_sink.c -o /work/libgstaeraaudio.so \
  $(pkg-config --cflags --libs gstreamer-base-1.0)
strip --strip-unneeded /work/libgstaeraaudio.so
python3 /engine/stage.py /work/stage
# every program must load with nothing but the files in the runtime
for f in /work/stage/usr/bin/aera-browser-worker /work/stage/usr/libexec/wpe-webkit-2.0/* \
         /work/stage/usr/libexec/gstreamer-1.0/*; do
  chroot /work/stage /lib/ld-musl-aarch64.so.1 --list "${f#/work/stage}" > /tmp/l 2>&1 || { cat /tmp/l; echo "::error::$f does not load"; exit 1; }
  ! grep -iE 'not found|Error' /tmp/l
done
du -sh /work/stage
