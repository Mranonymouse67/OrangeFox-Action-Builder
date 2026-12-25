# Build

## 1. Fake backend (no account needed)
    cd fake && make test        # prints chats=200 messages=102
`fake_worker` speaks the same protocol as the real backend: one 2080-byte
`Message` per `SOCK_SEQPACKET` packet on fd 4 (`source/protocol.hpp`).
Start it as `fake_worker --isolated-ipc-v1`; `fake/client.cpp` shows how.
For the phone, cross-build with a static ARM64 compiler (for example `CXX="... -static"`).

Text fields are newline separated:

| Packet | value / primary / secondary | text |
|---|---|---|
| kChat | unread / chat id / 0 | title, preview, avatar path |
| kMessage | flags / chat id / message id | sender, avatar path, body |
| kAttachment | file id / chat id / message id | name, size, photo or file, preview path |

Flags: bit 0 outgoing, bits 1-2 status (1 sent, 2 read), bit 3 text, bit 4 photo.

## 2. Real runtime (do this last)
Use this folder as a private repository root, add the secrets `TG_API_ID` and
`TG_API_HASH`, and run the **Telegram runtime** workflow. Output: `out/runtime.xz`
and its hashes. The API hash is inside the payload, so do not share it.
The workflow has not been run yet.

## 3. UI reference
Open `design/chats.html` and `design/chat.html` in a browser (390x844).
They are pictures of the target, not the UI code.
