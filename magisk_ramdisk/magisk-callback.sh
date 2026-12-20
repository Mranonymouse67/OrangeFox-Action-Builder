#!/bin/bash
# FOX_LOCAL_CALLBACK_SCRIPT: keep exactly ONE Magisk.zip, inside the recovery ramdisk.
#   --first-call : $1 = recovery ramdisk   -> make sure FFiles/OF_Magisk/Magisk.zip is there
#   --last-call  : $1 = OrangeFox zip temp -> remove any Magisk.zip so it is not stored twice
# uninstall.zip is a symlink to Magisk.zip (same apk works as the uninstaller)
# Path matches data.cpp: fox_magisk_path = FFiles_dir + "/OF_Magisk" (FFiles_dir = /FFiles)
set -u
DIR="$1"; MODE="${2:-}"
SRC="${FOX_USE_SPECIFIC_MAGISK_ZIP:-}"

case "$MODE" in
  --first-call)
    DEST="$DIR/FFiles/OF_Magisk"
    mkdir -p "$DEST"
    # drop every other Magisk.zip in the ramdisk (no duplicates)
    find "$DIR" -type f -name Magisk.zip ! -path "$DEST/Magisk.zip" -print -delete
    if [ -f "$SRC" ]; then
      cp -f "$SRC" "$DEST/Magisk.zip"
      chmod 0644 "$DEST/Magisk.zip"
      echo "magisk-callback: Magisk.zip -> $DEST ($(du -h "$DEST/Magisk.zip" | cut -f1))"
    elif [ -f "$DEST/Magisk.zip" ]; then
      echo "magisk-callback: using the Magisk.zip already in the ramdisk"
    else
      echo "magisk-callback: ERROR no valid Magisk zip (FOX_USE_SPECIFIC_MAGISK_ZIP=$SRC)"; exit 1
    fi
    # uninstall.zip = the same file: drop the old one, relative symlink to Magisk.zip
    find "$DIR" -name uninstall.zip \( -type f -o -type l \) -print -delete
    ( cd "$DEST" && ln -s Magisk.zip uninstall.zip )
    echo "magisk-callback: $(ls -l "$DEST/uninstall.zip")"
    echo "magisk-callback: ramdisk is now $(du -sh "$DIR" | cut -f1) - check it fits your recovery partition"
    ;;
  --last-call)
    find "$DIR" \( -type f -o -type l \) \( -name Magisk.zip -o -name uninstall.zip \) -print -delete
    ;;
esac
exit 0
