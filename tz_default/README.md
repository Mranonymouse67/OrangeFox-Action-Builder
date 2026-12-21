# Default time zone from the source

`patch_tz_default.py <bootable/recovery> [--default "IST-5:30;IST"]` (idempotent, fails loudly if upstream changed).

- First boot: stock only applied the time zone after a settings file was loaded. `LoadPersistValues()` returns early when
  `/persist/.foxs` is missing, and `ReadSettingsFile()` runs after storage is mounted. So until something saved `.foxs`
  (for example picking a theme) the clock stayed UTC. The default is now applied at the end of `SetDefaultValues()`.
- The default is defined in the source (`orangefox.mk` fallback, or `--default`) and turned into a valid TZ string
  and DST flag (`fox_tz.hpp`). Stock used the GUI list string as the TZ and a DST flag of 1.
- `fox_time_zone_user_set` is written as 1 only by the time zone page (`setguitimezone`).
- After the settings are loaded (/persist/.foxs and /sdcard/Fox/.foxs), a saved time zone is ignored unless that flag is 1,
  so a default frozen into the file at boot by an older build no longer sticks.

Existing installs: a time zone saved by an older build has no flag, so the default applies until it is chosen once more.

Host test: `g++ -std=c++17 -I<recovery> test_fox_tz.cpp -o t && ./t`

Workflow: copy `tz_default/` to the repo root and use the supplied `Build.yml` (the old data.cpp regex step is replaced).
Not compiled into a full recovery build and not run on a device.
