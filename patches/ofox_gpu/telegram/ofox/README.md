# Telegram in OrangeFox

Advanced > Telegram. Screens are drawn natively by the recovery (so they also go
through the GPU renderer if that is installed). TDLib runs as `aera-telegram` in
a sandbox and talks to the screens over your kit's protocol.

Screens: vault, login (phone, code, two-step, email, registration), chat list,
conversation (send, reply, edit, delete, save files), photo viewer, file picker,
vault password change, clear message cache.

## Set up
1. In a **private** repo with this layout, add the secrets `TG_API_ID` and
   `TG_API_HASH`, and run **Telegram runtime**. The API hash is inside
   `runtime.xz`, which is why the repo must be private.
2. Commit the artifact's `metadata.json` to `patches/ofox_gpu/telegram/runtime/`.
3. In your Build workflow, after the browser patch:

        - name: Patch - Telegram
          run: |
            bash "$GITHUB_WORKSPACE/patches/ofox_gpu/telegram/ofox/install.sh" \
              "$GITHUB_WORKSPACE/OrangeFox/fox_${{ env.MANIFEST_BRANCH }}" \
              "$GITHUB_WORKSPACE/patches/ofox_gpu/telegram/runtime" "${{ env.DEVICE_PATH }}"

4. Copy the same run's `runtime.xz` to `/virtual_sd/Fox/telegram/` on the phone
   (or `/sdcard/Fox/telegram/`).

The recovery only unpacks the runtime.xz that matches its built-in metadata.json.
After rebuilding the runtime, commit the new metadata.json and rebuild recovery.

## Needs
- Data decrypted and mounted, for `/sdcard` (see Storage)
- A network connection in recovery (your Wi-Fi or mobile data patches)
- `libminijail` and `libcap` as static recovery libraries, and `libxz`
- `TW_INCLUDE_JPEG` for avatars and photos; without it you see initials

## Storage
| What | Where |
|---|---|
| login, message database, avatars, photo previews | `/virtual_sd/fox-telegram`, else `/data/fox-telegram` |
| saved files | `/sdcard/AERA/Telegram` |
| TDLib's file cache (large) | `/sdcard/AERA/Telegram/.cache` |
| files you can send | `/sdcard` |

`/virtual_sd` is used when it is writable ext4 or f2fs. Data must be mounted
either way, for `/sdcard`. Each place has its own login, so if `/virtual_sd` is
missing on one boot you are asked to log in again. The message database and
previews grow with use.

`/virtual_sd` is normally not encrypted. The vault password protects TDLib's
database there, but **not photo previews or avatars**.

## Clear message cache
The three-dot menu on the chat list. It removes the message database, avatars,
photo previews and `.cache`, and keeps the login (`td.binlog`) and saved files.
Telegram restarts and asks for the vault password. Messages load again from
Telegram; secret chat history cannot. It needs no runtime rebuild.

## Changes to your kit
- `telegram_worker.cpp`: edit, delete and reply now work on messages sent in this
  session (they used the temporary id); cache eviction no longer removes messages
- `pack.py`: dropped the `--arm64` XZ filter, which recovery's libxz may not decode

## Tested
On a PC (`test/run.sh`): the screen code against `fake_worker` and a scripted
login, and apply.py with and without the browser and GPU patches. The payload
packer and unpacker round trip was checked once, with liblzma standing in for libxz.
The GUI glue, photo decoder and launcher were only syntax-checked against stand-in
headers. apply.py's gui files were rebuilt from the browser patch's context lines.

**Not tested:** the Android build, the runtime workflow, TDLib, the sandbox, a
real login, anything on a phone. The backend changes have not been compiled.

## First boot
Errors are in `/tmp/recovery.log`. If Telegram stops right after unpacking,
suspect the sandbox: a mount that failed or a system call the filter refuses.

## Not included
Timestamps, online status, chat folders, search, marking chats as read, log out,
video and audio playback (files can be saved), emoji the font lacks, translations.
The chat list holds up to 50 chats and a conversation up to about 200 messages.
