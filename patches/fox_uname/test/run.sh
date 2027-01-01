#!/bin/sh
# Host test (root, gcc, zlib, lz4, python3): sh patches/fox_uname/test/run.sh
set -e
cd "$(dirname "$0")/.."
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
gcc -Wall -Wextra -Werror -Wno-unused-parameter -fsanitize=address,undefined fox_uname.c -lz -o "$t/asan"
gcc -Wall fox_uname.c -lz -o "$t/u"
python3 - "$t" <<'P'
import gzip, os, random, struct, subprocess, sys
t = sys.argv[1]; random.seed(1)
line = b"Linux version 6.6.166-android15-8-gabc (kleaf@host) (clang) #1 SMP PREEMPT Thu Jan 1 2026\n\0"
def body(at, size=20 << 20):
    b = bytearray(random.randbytes(1 << 16) * (size >> 16))
    b[at - 200:at - 180] = b"Linux version %s (%s"   # the format string must not count
    b[at:at + len(line)] = line
    return bytes(b)
def boot(k, v, page):
    h = bytearray(page); h[:8] = b"ANDROID!"; struct.pack_into("<I", h, 8, len(k)); struct.pack_into("<I", h, 36, page if v < 3 else 0)
    struct.pack_into("<I", h, 40, v); return bytes(h) + k + bytes(8192)
def lz4(k):
    open(t + "/k", "wb").write(k); subprocess.run(["lz4", "-lqf", t + "/k", t + "/k.lz4"], check=True); return open(t + "/k.lz4", "rb").read()
for i, at in enumerate((4096, (8 << 20) - 20, (20 << 20) - len(line), 65536 * 3 - 7)):   # over block borders, and at the very end
    k = body(at)
    for name, z in (("raw", k), ("gz", gzip.compress(k, 1)), ("lz4", lz4(k))):
        for v, page in ((4, 4096), (2, 2048)):
            open(f"{t}/{name}-{i}-v{v}.img", "wb").write(boot(z, v, page))
good = open(t + "/lz4-0-v4.img", "rb").read(); gz = open(t + "/gz-0-v4.img", "rb").read()
open(t + "/bad-none.img", "wb").write(boot(bytes(1 << 20), 4, 4096))
open(t + "/bad-cut.img", "wb").write(good[:5000]); open(t + "/bad-magic.img", "wb").write(b"x" * 9000)
for i in range(30):                                                          # damaged: no crash, whatever the answer
    b = bytearray(random.choice((good, gz))[: 4 << 20]); struct.pack_into("<I", b, 8, len(b) - 4096)
    for _ in range(40): b[random.randrange(4100, len(b))] = random.randrange(256)
    open(f"{t}/fuzz-{i}.img", "wb").write(b)
P
for f in "$t"/raw-* "$t"/gz-* "$t"/lz4-*; do
    [ "$(FOX_BOOT_IMAGE=$f "$t/asan" --boot-kernel)" = 6.6.166-android15-8-gabc ] || { echo "FAIL $f"; exit 1; }
done
for f in "$t"/bad-*; do ! FOX_BOOT_IMAGE=$f "$t/asan" --boot-kernel || { echo "FAIL $f"; exit 1; }; done
for f in "$t"/fuzz-*; do FOX_BOOT_IMAGE=$f "$t/asan" --boot-kernel >/dev/null 2>"$t/err" || [ ! -s "$t/err" ] || { cat "$t/err"; exit 1; }; done
echo "versions: ok"
# an installer like AnyKernel3 and the KernelSU ones: uname in a shell and its children, and /proc/version
real=$(cat /proc/version)
cat > "$t/inst" <<'I'
#!/bin/sh
uname -r; (sh -c 'uname -r' | cat); cat /proc/version | awk -F- '{print $1}' | awk '{print $3}'; i=0
while [ $i -lt 100 ]; do [ "$(uname -r)" = 6.6.166-android15-8-gabc ] || echo bad; i=$((i+1)); done
exit 7
I
chmod +x "$t/inst"; rc=0
out=$(FOX_BOOT_IMAGE=$t/lz4-0-v4.img "$t/u" "$t/inst" 2>/dev/null) || rc=$?
[ "$rc" = 7 ] && [ "$(echo $out)" = "6.6.166-android15-8-gabc 6.6.166-android15-8-gabc 6.6.166" ] || { echo "FAIL installer: $rc $out"; exit 1; }
sleep 0.3; [ "$(cat /proc/version)" = "$real" ] || { echo "FAIL: /proc/version stays changed"; exit 1; }
[ "$(FOX_BOOT_IMAGE=$t/bad-none.img "$t/u" /bin/uname -r)" = "$(uname -r)" ] || { echo "FAIL: unknown kernel must change nothing"; exit 1; }
echo "installer: ok"
# the busybox an installer brings along (static, so nothing can be preloaded), also a 32-bit program
want=6.6.166-android15-8-gabc
if command -v busybox >/dev/null; then
    mkdir -p "$t/b"; cp "$(command -v busybox)" "$t/b/busybox"
    printf '#!%s ash\n%s uname -r\nexport PATH=%s/ap:$PATH\n%s mkdir -p %s/ap; %s --install -s %s/ap\nuname -r\n' "$t/b/busybox" "$t/b/busybox" "$t" "$t/b/busybox" "$t" "$t/b/busybox" "$t" > "$t/ak"
    chmod +x "$t/ak"
    [ "$(FOX_BOOT_IMAGE=$t/gz-0-v4.img "$t/u" "$t/ak" 2>/dev/null | tr '\n' ' ')" = "$want $want " ] || { echo "FAIL busybox"; exit 1; }
    echo "busybox ($(file -bL "$t/b/busybox" | cut -d, -f1,2,4)): ok"
fi
printf '#include <stdio.h>\n#include <sys/utsname.h>\nint main(){struct utsname u;uname(&u);puts(u.release);}\n' > "$t/n.c"
if gcc -m32 -static "$t/n.c" -o "$t/n32" 2>/dev/null; then
    [ "$(FOX_BOOT_IMAGE=$t/gz-0-v4.img "$t/u" "$t/n32" 2>/dev/null)" = "$want" ] || { echo "FAIL 32-bit"; exit 1; }
    echo "32-bit program: ok"
fi
