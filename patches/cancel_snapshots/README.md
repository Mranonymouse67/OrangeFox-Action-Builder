# Cancel Snapshots

Menu > Partitions, below **Merge Snapshots**. Only on Virtual A/B phones. For a ROM that is stuck on a snapshot update.
Not run on a phone yet. Until merging starts, the ROM from before the update is complete in the other slot.

| State of the update | What happens |
|---|---|
| None | Nothing |
| Flashing stopped halfway | The update is dropped |
| Flashed, recovery still runs from the old slot | The old slot is made active, the update is dropped |
| The new ROM does not start, recovery runs from its slot | The old slot is made active. Reboot starts the old ROM. To delete the update's files too: reboot to recovery, cancel again |
| Merging has started, or failed | Refused, nothing is changed: the old ROM is partly overwritten. Use Merge Snapshots |

Data is not touched. If the new ROM already changed it (a newer Android version), the old ROM may not accept it.

Uses libsnapshot's `CancelUpdate()`. Log lines start with `cancel snapshots:`. Test: `sh patches/cancel_snapshots/test/run.sh`
