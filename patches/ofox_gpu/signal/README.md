# Signal linked device (work in progress)

`worker/` speaks `protocol.hpp` over fd 4, using presage. AGPL-3.0-only.

## Build (PC)
Needs Rust 1.93.1+, protoc, a C/C++ compiler, cmake and clang.

    cd worker && cargo build --release

## Works (compiled; no real account tested)
Vault password, QR link URL (kState, kConfirmElsewhere, text = URL), chat list,
history (last 100), send text, live incoming text, contacts and groups.

## Not done
- QR drawing and any Signal screen in recovery
- Packaging, release, sandbox, adding the worker to the recovery
- The `signal` switch in Build.yml builds an ARM64 static worker; this job has not been run
- Attachments, replies, edits, deletes, avatars, unread counts
- Vault password change

## Notes
- State is in $SIGNAL_STATE (default /state). Never run two copies of one database.
- Link on a PC, scan with the phone, then move signal.db to the phone.
