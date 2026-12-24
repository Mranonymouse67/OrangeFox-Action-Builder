# foxkdc

A small KDE Connect (protocol 8) service for OrangeFox. File transfer only.

    foxkdc [--state DIR] [--downloads DIR] [--name NAME] [--broadcast ADDR]

Defaults: /sdcard/Fox/kdeconnect, /sdcard/Download0, OrangeFox, 255.255.255.255

stdin:  pair | accept | reject | unpair | send <path> | quit   (it exits when stdin closes)
stdout: tab-separated events: ready, device, pair-request <id> <code> <name>, paired,
        unpaired, pairing <id> <code> <name>, log <text>, receiving <name> <%>, received <path>, sending, sent, gone, error

Pairing can be started from either side. Android.bp has not been built in an Android tree yet.

Test on Linux (needs Python `cryptography`):

    g++ -std=c++17 foxkdc.cpp -o foxkdc -lssl -lcrypto -pthread
    python3 test_peer.py ./foxkdc

In OrangeFox it is started by gui/foxnet.cpp (patches/browser) through kde_spawn.hpp:
uid 2950, only the inet group, no capabilities, --sandbox (seccomp) and --iface wlan0.
It reaches its two folders through descriptors 3 and 4; files to send arrive as
descriptors on the command socket ("sendfd <name>").
