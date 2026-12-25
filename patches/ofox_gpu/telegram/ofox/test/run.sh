#!/usr/bin/env bash
# PC tests: screens against the fake backend, and apply.py. Needs g++ and FreeType.
set -euo pipefail
cd "$(dirname "$0")/.."
font="${1:-$(fc-match -f '%{file}' Roboto)}"
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
mkdir -p "$work/out" "$work/test/sdcard/Logs"
echo log > "$work/test/sdcard/Logs/recovery.log"
cp ../recovery-telegram-kit/source/protocol.hpp src/gui/telegram/protocol.hpp
${CXX:-g++} -std=c++17 -Itest/shim $(pkg-config --cflags freetype2) test/test.cpp test/shim.cpp \
  src/gui/telegram/app.cpp src/gui/telegram/host.cpp $(pkg-config --libs freetype2) -o "$work/test/run"
${CXX:-g++} -std=c++17 ../recovery-telegram-kit/fake/fake_worker.cpp -o "$work/fake_worker"
(cd "$work" && ./test/run "$work/fake_worker" "$font")
${CXX:-g++} -std=c++17 test/storage.cpp -o "$work/storage"
"$work/storage" "$work"
mkdir "$work/cache-test"
${CXX:-g++} -std=c++17 test/cache.cpp -o "$work/cache"
"$work/cache" "$work/cache-test"
python3 test/apply_test.py
rm src/gui/telegram/protocol.hpp
