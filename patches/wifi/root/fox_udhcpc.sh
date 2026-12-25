#!/system/bin/sh
# udhcpc hook: address, default route and DNS (the browser reads net.dns*).
BB=/system/bin/busybox_fox
DIR=/tmp/fox_wifi
case "$1" in
    deconfig)
        $BB ip addr flush dev $interface
        $BB ip link set $interface up
        rm -f $DIR/ip ;;
    bound|renew)
        $BB ip addr flush dev $interface
        $BB ip addr add $ip/${mask:-24} dev $interface
        for gw in $router; do
            $BB ip route replace default via $gw dev $interface metric 10
            echo $gw > $DIR/gw
            break
        done
        set -- $dns
        setprop net.dns1 "${1:-1.1.1.1}"
        setprop net.dns2 "${2:-8.8.8.8}"
        printf 'nameserver %s\nnameserver %s\n' "${1:-1.1.1.1}" "${2:-8.8.8.8}" > /etc/resolv.conf
        # rename, so the recovery never reads a half-written (empty) file
        echo $ip > $DIR/ip.new
        $BB mv $DIR/ip.new $DIR/ip ;;
esac
exit 0
