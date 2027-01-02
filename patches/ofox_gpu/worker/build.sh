#!/bin/sh
# Inside Alpine 3.22 ARM64. Builds the worker and Turnip (Adreno 613) into /w/out.
# Mesa version and patches follow Browser.yml from OrangeFox-fixed-v9.
set -eu
apk add --no-cache bash curl xz build-base linux-headers meson samurai pkgconf \
  python3 py3-mako py3-yaml py3-packaging py3-setuptools flex bison glslang \
  vulkan-headers zlib-dev zstd-dev expat-dev libdrm-dev libxml2-dev
cd /tmp
curl -fsSL --retry 3 https://archive.mesa3d.org/mesa-26.2.2.tar.xz | tar -xJ
mv mesa-26.2.2 mesa
python3 - <<'PY'
import re, sys
p = "/tmp/mesa/src/freedreno/common/freedreno_devices.py"
s = open(p).read()
if "Adreno (TM) 613" not in s:
    m = re.search(r'^([ \t]*)GPUId\(612\),\n', s, re.M) or sys.exit("GPUId(612) anchor not found")
    name = '"Adreno (TM) 613"'
    ids = [f'GPUId(613, name={name})', f'GPUId(chip_id=0x06010300, name={name})',
           f'GPUId(chip_id=0xffff06010300, name={name})']
    s = s[:m.end()] + "".join(f"{m.group(1)}{i},\n" for i in ids) + s[m.end():]
    open(p, "w").write(s)
p = "/tmp/mesa/src/freedreno/vulkan/tu_device.cc"
s, n = re.subn(r'return\s+device->info->props\.has_hw_multiview\s*\|\|\s*TU_DEBUG\(NOCONFORM\);',
               "return true;", open(p).read())
n == 1 or sys.exit("multiview anchor not found")
open(p, "w").write(s)
PY
export NINJA=samu
meson setup mb mesa -Dbuildtype=release -Db_ndebug=true -Dvulkan-drivers=freedreno \
  -Dfreedreno-kmds=msm,kgsl -Dgallium-drivers= -Dplatforms= -Dglx=disabled -Degl=disabled \
  -Dgbm=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false -Dllvm=disabled \
  -Dvideo-codecs= -Dbuild-tests=false
so=src/freedreno/vulkan/libvulkan_freedreno.so
samu -C mb $so
mkdir -p gen /w/out/lib
g++ -std=c++17 -Wall -I/w/worker -I/w/src/minuitwrp/gpu /w/test/cull_test.cpp -o gen/cull_test && gen/cull_test
glslangValidator -V --vn quad_vert /w/worker/quad.vert -o gen/quad_vert.h
glslangValidator -V --vn quad_frag /w/worker/quad.frag -o gen/quad_frag.h
g++ -std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -Igen \
  -I/w/src/minuitwrp/gpu /w/worker/worker.cpp -o /w/out/ofox-gpu-worker -ldl
cp mb/$so /w/out/lib/
cp -L /lib/ld-musl-aarch64.so.1 /w/out/lib/
for f in $( (ldd mb/$so; ldd /w/out/ofox-gpu-worker) | awk '$3 ~ /^\// {print $3}' | sort -u); do
  cp -L "$f" /w/out/lib/
done
strip --strip-unneeded /w/out/ofox-gpu-worker /w/out/lib/libvulkan_freedreno.so
chmod 755 /w/out/ofox-gpu-worker /w/out/lib/*
du -sh /w/out
