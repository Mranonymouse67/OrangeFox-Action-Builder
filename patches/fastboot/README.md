# fastboot

`fastboot` for the recovery, to flash another phone over OTG. Installed as `/system/bin/fastboot`.

Static arm64 build from [adb-ndk](https://github.com/Magisk-Modules-Repo/adb-ndk) by osm0sis, commit
`94afd1329f02bacb625262696786c5262efd8801`, file `bin/fastboot.bin-arm64`. Only this file is used: its
wrapper script just checks for root, and the recovery shell is always root.

`install.sh` checks the SHA-256 before copying. To update, replace the file and the hash.
