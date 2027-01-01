# Fixes

Applied last, by both build workflows. Nothing here has run on a phone yet.

| Problem | Cause | Fix |
|---|---|---|
| Wipe or Format data fails, works after a reboot | The folder size scan that runs after decryption, a terminal or Telegram/Signal still used /data. Format also refused whenever a system partition was busy, even with no update pending | The scan is stopped, those programs are ended, mounts inside /data are undone, and the device is given time to be released. Partitions are only unmapped if an update is pending |
| No OrangeFox reflash after a sideload | It was only done if the other slot's recovery changed during that install, and a failure was not shown | The two recoveries are compared, copied if they differ, and checked. The result is on the screen |
| Lock screen needs several swipes | The swipe had to start in the lowest 48 pixels and be seen in a narrow band; the pull-down panel took the same pixels | Swipe up from anywhere in the lower half, at any speed. The panel leaves the lock screen alone |
| SD card looks empty until some later reboot | The file manager opened the folder without mounting the card | Internal storage, MicroSD, USB and VirtualSD are mounted when they are opened |
| 6.6 kernel zips: "unsupported" | The zip asks for the running kernel, which is the recovery's 5.10 | `patches/fox_uname`, see below |

## Kernel version (`patches/fox_uname`)
Zip installers run under `fox-uname`. It changes the answer of the `uname` system call, so it also works for the busybox
inside a zip, and `/proc/version`. The version comes from the boot partition of the current slot when the zip is flashed;
the kernel may be raw, gzip or LZ4. The screen shows "Installed kernel: ...". Test: `sudo sh patches/fox_uname/test/run.sh`

It reports the kernel that is installed. A zip for 6.6 is still refused if the phone has a 5.10 kernel installed.

## If it still fails
Send `/tmp/recovery.log`. Lines from here start with `fixes:` or `fox-uname:`; for a busy /data they name the program.
