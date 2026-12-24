#!/system/bin/sh
# Wi-Fi for the browser section. Nothing here runs at boot.
# Usage: fox_wifi.sh on|off|scan|connect|disconnect|forget
# connect and forget read /tmp/fox_wifi/request:
#   line 1 = SSID in hex, line 2 = password (empty: use the saved one),
#   line 3 = MAC address mode: random (kept per network), new (every time), device
PATH=/system/bin:/sbin:/vendor/bin; export PATH
DIR=/tmp/fox_wifi
BB=/system/bin/fox-busybox
WPA=/system/bin/fox-wpa_supplicant
CLI="/system/bin/fox-wpa_cli -p $DIR/ctrl -i wlan0"
mkdir -p $DIR && chmod 700 $DIR

say() { echo "$*" > $DIR/status; echo "[fox-wifi] $*" >> /tmp/recovery.log; }
fail() { say "Error: $*"; exit 1; }
loaded() { $BB grep -q "^$(echo "$1" | $BB tr - _) " /proc/modules; }

load_modules() {
    slot=$(getprop ro.boot.slot_suffix)
    mounted=""
    if [ ! -d /vendor_dlkm/lib/modules ]; then
        for dev in /dev/block/mapper/vendor_dlkm$slot /dev/block/mapper/vendor_dlkm; do
            [ -b $dev ] || continue
            mkdir -p $DIR/dlkm && $BB mount -o ro $dev $DIR/dlkm && mounted=1
            break
        done
    fi
    # three passes settle the dependency order
    for pass in 1 2 3; do
        for mod in rfkill cnss_prealloc cnss_utils cnss_nl cnss_plat_ipc_qmi_svc msm_memshare \
                   qmi_helpers qrtr qrtr-smd wlan_firmware_service icnss2 cnss2 \
                   cfg80211 gsim ipam qca_cld3_adrastea; do
            loaded $mod && continue
            for p in /vendor/lib/modules /lib/modules $DIR/dlkm/lib/modules /vendor_dlkm/lib/modules; do
                [ -f $p/$mod.ko ] || continue
                $BB insmod $p/$mod.ko 2>/dev/null
                break
            done
        done
    done
    [ -n "$mounted" ] && $BB umount $DIR/dlkm
}

TAB=$($BB printf '\t')

# Saved networks and the MAC salt live on /data (root only) when it is mounted,
# otherwise in RAM. One line per network: hex, password, MAC mode.
store() {
    base=$DIR
    if [ -d /data/recovery ] || mkdir /data/recovery 2>/dev/null; then
        if [ "$($BB stat -c %d /data)" != "$($BB stat -c %d /)" ] &&
           mkdir -p /data/recovery/fox_wifi 2>/dev/null; then
            base=/data/recovery/fox_wifi
            chmod 700 $base
        fi
    fi
    SAVED=$base/saved
    SALT=$base/salt
    echo $SAVED > $DIR/store
    [ -s $SALT ] || $BB head -c 32 /dev/urandom | $BB sha256sum > $SALT
    [ -f $SAVED ] || : > $SAVED
    chmod 600 $SAVED $SALT
}

saved_field() { $BB awk -F "$TAB" -v s="$1" -v n="$2" '$1 == s { print $n; exit }' $SAVED; }

drop_saved() {
    $BB awk -F "$TAB" -v s="$1" '$1 != s' $SAVED > $SAVED.new
    chmod 600 $SAVED.new
    mv $SAVED.new $SAVED
}

# Locally administered unicast address from 10 hex digits.
as_mac() { echo "$1" | $BB sed 's/^\(..\)\(..\)\(..\)\(..\)\(..\).*/02:\1:\2:\3:\4:\5/'; }

# $1 = SSID in hex, $2 = mode. The supplicant is restarted around the change.
set_mac() {
    case "$2" in
        device) want=$($BB cat $DIR/mac_device) ;;
        new)    want=$(as_mac "$($BB head -c 16 /dev/urandom | $BB sha256sum)") ;;
        *)      want=$(as_mac "$(echo "$($BB cat $SALT)$1" | $BB sha256sum)") ;;
    esac
    now=$($BB cat /sys/class/net/wlan0/address)
    [ "$want" = "$now" ] && return 0
    say "Setting MAC address"
    $CLI terminate >/dev/null 2>&1
    sleep 1
    $BB ip link set wlan0 down
    $BB ip link set wlan0 address "$want" 2>/dev/null ||
        echo "[fox-wifi] driver refused MAC $want" >> /tmp/recovery.log
    supplicant
}

bring_up() {
    [ -e /sys/class/net/wlan0 ] && return 0
    say "Loading Wi-Fi driver"
    # let ueventd serve firmware from /firmware/image
    echo 1 > /proc/sys/kernel/firmware_config/force_sysfs_fallback
    load_modules
    if [ ! -d /firmware/image ]; then
        mkdir -p /firmware
        $BB mount -t vfat -o ro,shortname=lower \
            /dev/block/bootdevice/by-name/modem$(getprop ro.boot.slot_suffix) /firmware
    fi
    [ -d /firmware/image ] || fail "Wi-Fi firmware partition not mounted"
    $BB pidof qrtr-ns >/dev/null || { /vendor/bin/qrtr-ns -f 1 >/dev/null 2>&1 & }
    $BB pidof pd-mapper >/dev/null || { /vendor/bin/pd-mapper >/dev/null 2>&1 & }
    [ -w /sys/kernel/icnss/wpss_boot ] || fail "Wi-Fi driver did not load"
    # boot WPSS once per recovery session
    if [ ! -e $DIR/wpss ]; then
        say "Starting Wi-Fi firmware"
        # the driver reads wlan_mac.bin as WPSS boots: stable per-device MAC
        serial=$(getprop ro.serialno)
        [ -n "$serial" ] || serial=$(getprop ro.boot.serialno)
        /system/bin/fox-wlan_mac "$serial" >> /tmp/recovery.log 2>&1 ||
            echo "[fox-wifi] no stable MAC; driver uses its fallback" >> /tmp/recovery.log
        echo 1000 > /sys/kernel/icnss/wlan_en_delay
        echo 1 > /sys/kernel/icnss/wpss_boot || fail "Cannot start Wi-Fi firmware"
        : > $DIR/wpss
    fi
    n=0
    while [ ! -e /sys/class/net/wlan0 ] && [ $n -lt 45 ]; do sleep 1; n=$((n+1)); done
    [ -e /sys/class/net/wlan0 ] || fail "wlan0 did not appear"
    # the address before any randomising
    $BB cat /sys/class/net/wlan0/address > $DIR/mac_device
}

supplicant() {
    $CLI ping 2>/dev/null | $BB grep -q PONG && return 0
    $BB ip link set wlan0 up
    printf 'ctrl_interface=%s/ctrl\npmf=1\nsae_pwe=2\n' $DIR > $DIR/wpa.conf
    $WPA -B -Dnl80211 -iwlan0 -c $DIR/wpa.conf -f $DIR/wpa.log || fail "wpa_supplicant did not start"
    n=0
    until $CLI ping 2>/dev/null | $BB grep -q PONG; do
        sleep 1; n=$((n+1)); [ $n -lt 8 ] || fail "wpa_supplicant is not answering"
    done
}

drop_ip() {
    [ -f $DIR/udhcpc.pid ] && kill "$($BB cat $DIR/udhcpc.pid)" 2>/dev/null
    rm -f $DIR/udhcpc.pid $DIR/ip $DIR/ssid $DIR/hex
    $BB ip addr flush dev wlan0 2>/dev/null
}

scan() {
    $CLI scan >/dev/null
    sleep 4
    $CLI scan_results > $DIR/scan
}

connect() {
    hex=$($BB sed -n 1p $DIR/request)
    pass=$($BB sed -n 2p $DIR/request)
    mode=$($BB sed -n 3p $DIR/request)
    rm -f $DIR/request
    [ -n "$hex" ] || fail "No network selected"
    [ -n "$pass" ] || pass=$(saved_field "$hex" 2)
    [ -n "$mode" ] || mode=$(saved_field "$hex" 3)
    [ -n "$mode" ] || mode=random
    drop_ip
    [ -s $DIR/mac_device ] || $BB cat /sys/class/net/wlan0/address > $DIR/mac_device
    set_mac "$hex" "$mode"
    $CLI remove_network all >/dev/null
    id=$($CLI add_network)
    set_net() { $CLI set_network $id "$@" | $BB grep -q OK || fail "Rejected setting: $1"; }
    set_net ssid "$hex"
    set_net scan_ssid 1
    if [ -z "$pass" ]; then
        set_net key_mgmt NONE
    else
        [ ${#pass} -ge 8 ] || fail "Password needs at least 8 characters"
        set_net psk "\"$pass\""
        set_net key_mgmt WPA-PSK SAE
        set_net ieee80211w 1
    fi
    $CLI select_network $id >/dev/null
    say "Connecting"
    n=0
    until $CLI status | $BB grep -q '^wpa_state=COMPLETED'; do
        sleep 1; n=$((n+1)); [ $n -lt 25 ] || fail "Could not connect (wrong password?)"
    done
    say "Getting IP address"
    chmod 755 /system/bin/fox_udhcpc.sh 2>/dev/null
    $BB udhcpc -i wlan0 -s /system/bin/fox_udhcpc.sh -p $DIR/udhcpc.pid -t 10 -b >> $DIR/udhcpc.log 2>&1
    n=0
    while [ ! -s $DIR/ip ]; do
        sleep 1; n=$((n+1)); [ $n -lt 15 ] || fail "No IP address from the router"
    done
    $CLI status | $BB sed -n 's/^ssid=//p' > $DIR/ssid
    echo "$hex" > $DIR/hex
    drop_saved "$hex"
    printf '%s\t%s\t%s\n' "$hex" "$pass" "$mode" >> $SAVED
    say "Connected"
}

disconnect() {
    drop_ip
    $CLI disconnect >/dev/null 2>&1
    $CLI remove_network all >/dev/null 2>&1
    say "On"
}

forget() {
    hex=$($BB sed -n 1p $DIR/request)
    rm -f $DIR/request
    [ -n "$hex" ] || fail "No network selected"
    drop_saved "$hex"
    [ "$($BB cat $DIR/hex 2>/dev/null)" = "$hex" ] && disconnect
}

store
case "$1" in
    on)      bring_up; supplicant; say "Scanning"; scan; say "On" ;;
    scan)    bring_up; supplicant; say "Scanning"; scan
             [ -s $DIR/ip ] && say "Connected" || say "On" ;;
    connect) bring_up; supplicant; connect ;;
    disconnect) disconnect ;;
    forget)  forget ;;
    off)     drop_ip; $CLI terminate >/dev/null 2>&1
             $BB ip link set wlan0 down 2>/dev/null; rm -f $DIR/scan; say "Off" ;;
    *)       exit 2 ;;
esac
