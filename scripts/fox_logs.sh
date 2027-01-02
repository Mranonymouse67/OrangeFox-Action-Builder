#!/usr/bin/env bash
# Collect OrangeFox rendering logs. Run on the PC with the phone booted into recovery.
export MSYS_NO_PATHCONV=1   # stops Git Bash on Windows rewriting /tmp paths
G=/sys/class/kgsl/kgsl-3d0
OUT="foxlogs-$(date +%Y%m%d-%H%M%S)"

sh_() { adb shell "$1" </dev/null 2>&1 | tr -d '\r'; }

command -v adb >/dev/null || { echo "adb not found"; exit 1; }
[ "$(adb get-state 2>/dev/null | tr -d '\r')" = "recovery" ] || { echo "Boot the phone into OrangeFox and connect exactly one device."; exit 1; }
mkdir -p "$OUT" || exit 1

OLD=$(sh_ "cat $G/min_pwrlevel")   # lowest allowed speed, 0 = fastest
restore() {
  case "$OLD" in
    *[!0-9]*|"") ;;
    *) sh_ "echo $OLD > $G/min_pwrlevel" >/dev/null ;;
  esac
}
trap restore EXIT
trap 'exit 130' INT TERM

info() {
  for f in gpu_model gpuclk devfreq/governor devfreq/available_governors devfreq/cur_freq \
           devfreq/min_freq devfreq/max_freq devfreq/available_frequencies \
           max_pwrlevel min_pwrlevel throttling; do
    echo "$f: $(sh_ "cat $G/$f")"
  done
  echo "--- display"
  sh_ 'for f in /sys/class/drm/*/modes; do echo "$f"; cat "$f"; done'
  echo "--- props"
  sh_ 'getprop | grep -E "ofox|orangefox|ro.product.device|ro.build.date"'
  echo "--- processes"
  sh_ 'ps -A | grep -E "ofox|recovery"'
  echo "--- gpu files"
  sh_ 'ls -l /dev/kgsl-3d0 /system/ofox-gpu /dev/dri'
}

run() {  # <name> <what to do>
  echo
  echo ">>> $2"
  read -r -p "Get the phone ready, press Enter, then keep scrolling for 15 seconds... " _
  start=$(sh_ 'wc -l < /tmp/recovery.log' | tr -dc '0-9')
  : > "$OUT/$1-clock.txt"
  for i in $(seq 15); do
    sh_ "cat $G/gpuclk" >> "$OUT/$1-clock.txt"
    sleep 1
  done
  adb pull /tmp/recovery.log "$OUT/.full.log" >/dev/null || { echo "pull failed"; exit 1; }
  tail -n +"$((${start:-0} + 1))" "$OUT/.full.log" > "$OUT/$1.log"
  echo "Saved $(wc -l < "$OUT/$1.log" | tr -d ' ') log lines"
}

pass() {  # <label>
  run "$1-advanced" "Open Advanced and scroll up and down"
  run "$1-console"  "Open Terminal, run: dmesg   then scroll the output"
  run "$1-browser"  "Open the browser on a long page and scroll (just press Enter if not installed)"
}

info > "$OUT/info.txt"

echo "Pass 1 of 2: the governor picks the GPU speed"
sh_ "echo 99 > $G/min_pwrlevel"   # clamped to the slowest level
pass normal

echo
echo "Pass 2 of 2: full GPU speed (the setting is restored when the script ends)"
sh_ "echo 0 > $G/min_pwrlevel"
echo "min_pwrlevel now: $(sh_ "cat $G/min_pwrlevel")" | tee "$OUT/pass2.txt"
pass perf
restore

adb pull /tmp/recovery.log "$OUT/recovery.log" >/dev/null
sh_ dmesg > "$OUT/dmesg.txt"
rm -f "$OUT/.full.log"

for f in "$OUT"/*-*.log; do
  echo "== $(basename "$f")"
  echo "GPU batches logged: $(grep -c 'ofgpu-stats:' "$f")"
  grep -E 'ofgpu|ofox-gpu|foxflip|Render\(\)' "$f" | tail -n 20
done > "$OUT/summary.txt"

if command -v zip >/dev/null; then
  zip -qr "$OUT.zip" "$OUT" && echo "Done. Send $OUT.zip"
else
  tar -czf "$OUT.tar.gz" "$OUT" && echo "Done. Send $OUT.tar.gz"
fi
