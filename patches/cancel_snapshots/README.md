# Cancel Snapshots (experimental)

Menu > Partitions, below **Merge Snapshots**. Only on Virtual A/B phones. Not run on a phone yet.

For a phone that is stuck on a snapshot update, also when merging stopped halfway or /data is unusable.
It clears the update in any state. **The installed ROM may not start afterwards**: reboot to recovery and flash a full ROM zip.
If the phone still works, use Merge Snapshots instead.

- Deleted: the update's records in `/metadata/ota` and `/metadata/gsi/ota`. Nothing else in `/metadata`, and nothing in `/data`.
  Space the update took in `/data` is only freed by Format Data.
- Then libsnapshot's own `CancelUpdate()` runs. It also resets the merge status the bootloader sees.
- Without a pending update it does nothing.

Log lines start with `cancel snapshots:`. Test: `sh patches/cancel_snapshots/test/run.sh` (both build workflows run it).
