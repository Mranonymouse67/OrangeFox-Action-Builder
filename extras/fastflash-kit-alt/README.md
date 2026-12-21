# AERA high-speed flash for Fox (patch kit, no fork)

Base: khargosh's Fox tree (`android_bootable_recovery_fox`, the one with
`Rebuild_Logical_Group_For_High_Speed_Flash` and `tw_high_speed_flash`).

Design: khargosh's Fox-native integration and UI + AERA's hardened otaripper and safety rules.

## Apply
    FOX_DIR=/path/to/bootable/recovery ./apply.sh
    # or take otaripper from your AERA clone:
    AERA_DIR=~/aera FOX_DIR=... ./apply.sh

## What changes
1. `twrpinstall/hs_aera_engine.hpp` new: progress parser, worker budget, parallel runner.
2. `twinstall.cpp`:
   - runs `/system/bin/aera-otaripper --aera ... --aera-block-fd N` (package passed as an open fd,
     manifest SHA-256 re-checked by the extractor, so a swapped zip is rejected before any write)
   - strict `AERA_PARTITION` progress; unknown name or size mismatch aborts before the slot switch
   - every image is re-read from storage and SHA-256 checked before the slot switch (was firmware only)
   - stops if OTA snapshots exist instead of deleting them (checkbox "HSF: Clear leftover OTA snapshots" opts in)
   - no anti-rollback guard: with the firmware option on, firmware (xbl_config included) is flashed as selected; every image is still read back and checked
3. Build/GUI: `aera-otaripper` added to required modules; the old "Extra Verify" checkbox became the snapshot opt-in.

## Status
- `tests/test_hs_engine.cpp` (host, g++ -std=c++17 -I<fox> -pthread) passes.
- NOT compiled as part of an Android build and NOT run on a device. Expect to fix compile nits in twinstall.cpp.
- The snapshot check looks at `/metadata/ota/snapshots`; confirm that path on your device.
- Not ported: AERA's ARB comparison (not needed on this device) and recovery/abl/splash preservation.
