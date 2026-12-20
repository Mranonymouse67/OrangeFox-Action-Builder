Aera fast flash -> OrangeFox 12.1

  unzip aera_fastflash_ofox12.zip
  cd aera_fastflash_ofox12
  ./apply_aera_fastflash.sh --check  /path/to/bootable/recovery
  ./apply_aera_fastflash.sh          /path/to/bootable/recovery
  ./apply_aera_fastflash.sh --revert /path/to/bootable/recovery

Before building:
  - system/core needs "liblp: Add GrowBlockDevicesToLiveSize" (Khargosh's Super patch calls it).
  - libxz and libbz must be available as recovery static libs (Aera payload decoders).
  - aera-otaripper is a prebuilt arm64 binary; on other arches the zip is installed the normal way.

Sources:
  Aera      tools/aera-otaripper (unchanged), twrpinstall/aerafast/aeraui (unchanged, except ARB code removed)
  Khargosh  Super rebuild (Grow size + reclaim booted slot), Install/Advanced options
  Glue      twrpinstall/fastflash.cpp, hook in TWinstall_zip, build files, strings
Stand-ins (not Aera code): twrpinstall/aerafast/include, aera_image_flash_geometry.hpp, image_zip.hpp

Differences from the 17 tree: no "Extra Verify" option (Aera always reads back every image);
No anti-rollback (ARB) code at all: payload_arb.cpp/.hpp are removed, payload_inspector no longer reads ARB,
and there is no "HSF: allow ARB upgrade" option. If "HSF: don't flash firmware" is unchecked, nothing checks the
firmware's ARB level. (The prebuilt aera-otaripper binary is unchanged and still contains its own arbscan subcommand; nothing calls it.)

Snapshot handling (changed from the first drop):
  /metadata/ota is no longer deleted. High-speed flash now uses AERA's gate: it stops before
  writing anything if OTA snapshot state is active or unreadable. Only when the state is clean are
  leftover snapshot COW partitions removed from Super (so the rebuild has room).
  Get_Snapshot_Cow_Partitions / Remove_Snapshot_Cow_Partitions are stand-ins for AERA's versions
  (partitionmanager_hsf.inc); they use plain std::pair lists instead of AERA's struct.
  Not compiled against a real OrangeFox tree, only syntax-checked: build it before trusting it.

Firmware: "HSF: don't flash firmware" (tw_high_speed_skip_firmware) is checked by default, so xbl, abl, modem and
the other non-boot-chain physical partitions in the payload are skipped. Uncheck it to flash them too.

Build fix: payload_inspector.cpp vs the Android 12.1 update_metadata.proto (2026-12-20):
  The 12.1 tree keeps its own older system/update_engine (the workflow's add_repo skips it
  when "present"), whose update_metadata.proto lacks InstallOperation::ZUCCHINI,
  LZ4DIFF_BSDIFF, LZ4DIFF_PUFFDIFF and DeltaArchiveManifest::security_patch_level.
  That made payload_inspector.o fail (4 errors, ninja stopped at ~82%).
  payload_inspector.cpp now:
    - names those three operation types by number (11 zucchini, 12 lz4 bsdiff, 13 lz4 puffdiff),
      so it compiles against both old and new protos;
    - no longer falls back to manifest.security_patch_level(); the patch level comes from the
      OTA metadata (post-security-patch-level / postcondition) only.
  Not compiled against a real tree; rebuild to confirm.
