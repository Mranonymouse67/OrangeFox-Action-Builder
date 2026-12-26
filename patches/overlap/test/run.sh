#!/bin/sh
# Host test: patched recorder + the repo's recorder test + a slow fake worker.
set -e
here=$(cd "$(dirname "$0")" && pwd); gpu="$here/../../ofox_gpu"; t=$(mktemp -d)
mkdir -p "$t/rec/minuitwrp" "$t/w"
cp -r "$gpu/src/minuitwrp/gpu" "$t/rec/minuitwrp/"
python3 -I "$here/graphics_stub.py" "$gpu/apply.py" "$t/rec/minuitwrp/graphics.cpp"
python3 -I "$here/../apply.py" "$t/rec"
src="$t/rec/minuitwrp/gpu"; inc="-I$src -I$gpu/reference/ofox/libpixelflinger/include"
F="-std=c++17 -g -pthread ${SAN:-}"
g++ $F $inc "$gpu/test/fake_worker.cpp" -o "$t/w/ofox-gpu-worker"
g++ $F $inc "$gpu/test/test.cpp" "$src/recorder.cpp" -o "$t/test"
"$t/test" "$t/w" | tail -1
g++ $F $inc "$here/slow_worker.cpp" -o "$t/w/ofox-gpu-worker"
g++ $F $inc "$here/overlap_test.cpp" "$src/recorder.cpp" -o "$t/overlap"
"$t/overlap" "$t/w"
rm -rf "$t"
