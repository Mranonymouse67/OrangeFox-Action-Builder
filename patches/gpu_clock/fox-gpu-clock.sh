#!/system/bin/sh
# Keep the GPU at full speed while it draws. Frames here are too short for the
# msm-adreno-tz governor, which leaves it at the lowest clock. An idle GPU still
# powers down. Undo until reboot: echo 5 > /sys/class/kgsl/kgsl-3d0/min_pwrlevel
f=/sys/class/kgsl/kgsl-3d0/min_pwrlevel
i=0
while [ ! -e "$f" ] && [ "$i" -lt 60 ]; do
  sleep 1
  i=$((i + 1))
done
old=$(cat "$f")
echo 0 > "$f"     # 0 is the fastest level
echo "fox-gpu-clock: min_pwrlevel $old -> $(cat "$f")"
