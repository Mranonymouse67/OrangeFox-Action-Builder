Aera fast flash -> OrangeFox 12.1

  unzip aera_fastflash_ofox12.zip
  cd aera_fastflash_ofox12
  ./apply_aera_fastflash.sh --check  /path/to/bootable/recovery
  ./apply_aera_fastflash.sh          /path/to/bootable/recovery
  ./apply_aera_fastflash.sh --revert /path/to/bootable/recovery

Before building:
  - system/core needs "liblp: Add GrowBlockDevicesToLiveSize" (Khargosh's Super patch calls it).
  - libxz and libbz must be available as recovery static libs (Aera payload decoders).
  - aera-otaripper is an arm64 binary. With High-speed flash switched on, a recovery without it stops with an error (no silent fallback); switch the option off to use the normal installer.

Sources:
  Aera      tools/aera-otaripper (unchanged), twrpinstall/aerafast/aeraui (unchanged, except ARB code removed)
  Khargosh  Super rebuild (Grow size + reclaim booted slot), Install/Advanced options
  Glue      twrpinstall/fastflash.cpp, hook in TWinstall_zip, build files, strings
Stand-ins (not Aera code): twrpinstall/aerafast/include, aera_image_flash_geometry.hpp, image_zip.hpp
(the real ones are in AERA-Recovery/android_bootable_recovery; the snapshot helpers below are no longer stand-ins)

Differences from the 17 tree: no "Extra Verify" option (Aera always reads back every image);
No anti-rollback (ARB) code at all: payload_arb.cpp/.hpp are removed, payload_inspector no longer reads ARB,
and there is no "HSF: allow ARB upgrade" option. If "HSF: don't flash firmware" is unchecked, nothing checks the
firmware's ARB level. (The prebuilt aera-otaripper binary is unchanged and still contains its own arbscan subcommand; nothing calls it.)

Snapshot handling (changed from the first drop):
  /metadata/ota is no longer deleted. High-speed flash now uses AERA's gate: it stops before
  writing anything if OTA snapshot state is active or unreadable. Only when the state is clean are
  leftover snapshot COW partitions removed from Super (so the rebuild has room).
  Get_Snapshot_Cow_Partitions / Remove_Snapshot_Cow_Partitions and the idle check AeraSnapshotStateIdle are
  AERA's own code, copied from its partitionmanager.cpp (partitionmanager_hsf.inc). Two guards: IsCancelUpdateSafe()
  is used only if libsnapshot has it, and the boot-control merge-status check only if the tree has BootControlClient.h.
  Like AERA, they read the metadata of the ACTIVE slot.
  Not compiled against a real OrangeFox tree, only syntax-checked: build it before trusting it.

Firmware: "HSF: don't flash firmware" (tw_high_speed_skip_firmware) is checked by default, so xbl, abl, modem and
the other non-boot-chain physical partitions in the payload are skipped. Uncheck it to flash them too.

Failure behaviour: every failing step prints an error on screen. If the new ROM does not fit beside the booted slot in Super
(normal on Virtual A/B), the booted slot's Super partitions are released and overwritten; this is announced before it happens.
The booted slot's mounted partitions are unmounted first; if one can't be released the flash stops before Super metadata is changed.

Build fix: payload_inspector.cpp vs the Android 12.1 update_metadata.proto (2026-12-20):
  The 12.1 tree keeps its own older system/update_engine (the workflow's add_repo skips it
  when "present"), whose update_metadata.proto lacks InstallOperation::ZUCCHINI,
  LZ4DIFF_BSDIFF, LZ4DIFF_PUFFDIFF and DeltaArchiveManifest::security_patch_level.
  payload_inspector.cpp now names those three operation types by number (11/12/13) and no
  longer falls back to manifest.security_patch_level() (the date still comes from the OTA
  metadata). Display-only; nothing compared it.

Build fix: first CI run (2026-12-20), partitions.hpp:
  AeraSnapshotCowPartition was inserted with str.replace("class TWPartitionManager", ...), which hit the
  first match in the file, "friend class TWPartitionManager;" inside TWPartition, so the struct landed in a
  friend declaration ("cannot define a type in a friend declaration"). It is now a nested type of
  TWPartitionManager, added next to the other new declarations (anchored on Prepare_All_Super_Volumes), and
  fastflash.cpp names it TWPartitionManager::AeraSnapshotCowPartition.

Fix: "'vendor_b' is still in use and can't be released" (2026-12-21, from device logs):
  The Super rebuild released every target-slot partition with DestroyLogicalPartition() and aborted if it
  returned false. Recovery boots from the other slot, so '<name>_b' is normally not mapped at all; the call
  then fails with ENXIO ("DM_DEV_REMOVE failed for [vendor_b]: No such device or address" in logcat) and
  every flash stopped at the first partition. Khargosh's original ignores that result. Now HsReleaseLogical()
  (partitionmanager_hsf.inc) treats a partition with no /dev/block/mapper node as already released (the
  same test AERA's COW cleanup uses) and only fails for one that really is mapped and can't be removed.
  Used by both release loops (target slot, and the booted slot reclaimed when space is short).
  Not compiled against a real tree; build it before trusting it.

Fix: slot switch is now checked (2026-12-21):
  After the images are written and verified the bootloader's active slot is switched. This used
  Set_Active_Slot() + a check of Get_Active_Slot_Display(), which could never fail: Set_Active_Slot updates
  the display even when setActiveBootSlot fails or the boot HAL is missing, and it returns early without
  calling the HAL when the display already shows that slot. A refused switch therefore still printed
  "Active slot is now B" and a reboot started the old slot. New TWPartitionManager::Set_Active_Slot_Checked()
  (partitionmanager_hsf.inc, declared by apply_aera_fastflash.sh) calls IBootControl::setActiveBootSlot
  itself and returns the real result; fastflash.cpp stops with a clear message when it is false (the
  images stay written and verified, only the slot did not switch). Khargosh's original has the same gap.

Device check (fastflash.cpp):
  Before anything is written, the package's "pre-device" (META-INF/com/android/metadata, may be a
  comma separated list) must contain this recovery's ro.product.device (e.g. "sky"). A package
  for another device (e.g. pipa) stops with "package not supported: it is for 'pipa', this device
  is 'sky'. No images written." A package with no pre-device entry is also refused. The check only
  runs when high-speed flash is ticked and the zip is an A/B payload zip; other zips (Magisk etc.)
  use the normal installer as before. There is no fallback to the normal installer on a mismatch.
  Not compiled against a real tree; rebuild to confirm.

ADB sideload (UNTESTED, to be verified on a device):
  What is wired: the HSF checkboxes are on the ADB Sideload page (advanced.xml) as well as on Install.
  Sideload reaches the same hook as Install: adb_install.cpp calls TWinstall_zip("/sideload/package.zip"),
  so with "High-speed flash" ticked, a sideloaded full A/B OTA goes through TryHighSpeedAbInstall().
  There is no sideload-specific code in fastflash.cpp.

  How sideload works: nothing is copied to the phone. /sideload/package.zip is a FUSE file; each read
  asks the PC for the block containing that offset (small RAM cache only). Sequential reads are fast,
  random or parallel reads cost one USB round trip per missed block. The FUSE layer also fails a read
  (EINVAL) if the host returns different bytes for a position it already served.

  Why it may not work well: HSF opens the package path several times (InspectZip, ReadDynamicLayout,
  WithValidatedPayload) and aera-otaripper decodes partitions in parallel from different offsets of it.
  That is the worst case for FUSE: it may be very slow, thrash the cache, or fail partway. Once the Super
  rebuild has started there is no fallback to the normal installer, so a failure or a dropped USB
  connection mid-flash leaves the target slot incomplete (the booted slot is never written).

  Things to check when testing:
    1. Does a sideloaded full OTA finish with HSF on? Note the time against the same zip flashed from Install.
    2. Does any step fail with a read error, EINVAL, or stall? Check /tmp/recovery.log for "high-speed:" lines.
    3. Unplug/cancel test: does the failure leave the booted slot untouched and the device bootable?
    4. If it is slow or unreliable, the planned fix is to copy /sideload/package.zip to /data (needs free
       space equal to the zip, a sequential read FUSE handles well) and run HSF on the local copy, or to
       refuse HSF when the path starts with "/sideload" and use the normal installer.

Compared with the other fork (khargosxh18/android_bootable_recovery_fox, fox-17 tree):
  - He has the same HSF checkboxes on the sideload page (commit 08b78f9, "wire HSF boxes to sideload too").
    His commit changes advanced.xml only, with no sideload-specific C++ either.
  - His HSF uses a different extractor (/system/bin/otaripper --direct-fd/--readback), not aera-otaripper
    (--aera --aera-block-fd --aera-manifest). The two are not interchangeable.
  - He removes /metadata/ota unconditionally; this patch keeps AERA's snapshot-state gate instead.
