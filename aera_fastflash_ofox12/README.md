# High-speed flash for OrangeFox 12.1

Flashes full A/B ROM packages by writing images in parallel, then verifying each one from storage.

> **Status:** not yet compiled against a full OrangeFox tree or tested on a device. Keep backups, a known-good ROM and fastboot access.

## Install

With GitHub Actions, run the build workflow with **`aera_fastflash`** enabled.

For a local tree:

```sh
./apply_aera_fastflash.sh --check  /path/to/bootable/recovery   # dry run
./apply_aera_fastflash.sh          /path/to/bootable/recovery   # apply
./apply_aera_fastflash.sh --revert /path/to/bootable/recovery   # undo
```

Requirements: static `libxz`, `libbz` and `libzstd`; `aera-otaripper` (arm64). The liblp `GrowBlockDevicesToLiveSize` patch is optional.

## Use

Tick **High-speed flash** on the Install or ADB Sideload page, then flash the ZIP.

**HSF: don't flash firmware** is ticked by default. Leave it ticked: there is no anti-rollback (ARB) check, and older firmware can hard-brick some devices.

## What happens

1. The package is checked: device codename, full OTA, payload manifest and targets.
2. A pending snapshot update is cancelled, with a warning. Leftover COW partitions are removed.
3. The pre-ROM-flash script runs.
4. The target slot's Super layout is rebuilt from the booted slot's metadata.
5. Images are written, with a SHA-256 check on every chunk, then read back and verified.
6. ROM postinstall runs. A failed required step stops here.
7. The active slot is switched and the boot HAL's result is checked.
8. The usual OrangeFox post-ROM script runs.

## Read before flashing

| Topic | What to know |
|---|---|
| Not enough room | The booted slot's Super partitions are overwritten. There is **no way back** to the old ROM. |
| Corrupt payload | `FILE_HASH` is not checked up front. Compare the ZIP's SHA-256 with the publisher's. |
| Failure mid-flash | **Do not reboot.** Flash a known-good ROM from the running recovery. |
| Active slot | If recovery booted from the non-active slot, a failed flash can leave the incomplete slot active. |
| Factory reset | `POWERWASH` is ignored. Use Format Data yourself if a ROM needs it. |
| Signatures, downgrades | Not checked. Flash only packages you trust. |
| Not supported | Incremental OTAs, more than one dynamic group, new snapshots, resume. |
| ADB sideload | Untested and may be slow. |
| Read-only partitions | Rebuilt partitions are read-only, as after a stock OTA. Check any RW tool. |

## Logs

```sh
cp /tmp/recovery.log /sdcard/hsf.log
```

Save it before rebooting.

## Credits

- **AERA Recovery:** payload pipeline, `aera-otaripper`, snapshot and COW helpers.
- **Khargosh:** Super rebuild and High-speed flash options.
- **AOSP `update_engine`:** reference behaviour.

Third-party code keeps its own licence; see `files/tools/aera-otaripper/source/LICENSE`.
