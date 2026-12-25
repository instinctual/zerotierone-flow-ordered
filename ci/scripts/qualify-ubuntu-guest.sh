#!/bin/bash
# Destructive guest-only lifecycle test. Boot a throwaway machine with only lo.
# Boot with four vCPUs and zt7-disposable. Preload sysctl.d with RX/TX maxima
# 212992/262144 and defaults 180224/184320; install iproute2, strace and kmod.
# /test holds both DEBs, the matching TAP test, single.conf, multicore.conf
# and readonly.conf (ProtectKernelTunables=yes). Both configs use 127.0.0.1
# and ::1 with secondaryPort 19993 and port mapping off. +7 uses 2 workers.
set -Eeuo pipefail
grep -Eq '(^|[[:space:]])zt7-disposable([[:space:]]|$)' /proc/cmdline
test "$(systemd-detect-virt --vm)" = kvm || test "$(systemd-detect-virt --vm)" = qemu
test "$(ls /sys/class/net)" = lo
test "$(nproc)" -eq 4
trap 'echo "ZT QUALIFICATION FAILED at $LINENO: $BASH_COMMAND"; journalctl -b -u zerotier-one -n 25 --no-pager; ss -uanmp; systemctl --no-block poweroff' ERR
cd /test
baseline=(./zerotier-one_1.16.2+instinctual6+ubuntu*_amd64.deb)
test "${#baseline[@]}" -eq 1
test -f "${baseline[0]}"
candidate=${baseline[0]/instinctual6/instinctual7}
test -f "$candidate"
version=$(dpkg-deb -f "$candidate" Version)
test "$candidate" = "./zerotier-one_${version}_amd64.deb"
test "$(dpkg-deb -f "${baseline[0]}" Version)" = "${version/instinctual7/instinctual6}"
source /etc/os-release
[[ "$ID" == ubuntu && "$version" =~ ^1\.16\.2\+instinctual7\+ubuntu([0-9]+\.[0-9]+(\.[0-9]+)?)$ ]]
release=${BASH_REMATCH[1]}
[[ "$release" == "$VERSION_ID" || "$release" == "$VERSION_ID".* ]]
test "$(dpkg --print-architecture)" = amd64
for deb in "${baseline[0]}" "$candidate"; do
    test "$(dpkg-deb -f "$deb" Package)" = zerotier-one
    test "$(dpkg-deb -f "$deb" Architecture)" = amd64
done
uname -r
cat /proc/sys/kernel/random/boot_id
sha256sum ./*.deb
service=zerotier-one.service
mainpid() { systemctl show -p MainPID --value "$service"; }
verify() {
    local type=$1 rmax=$2 wmax=$3 rcv=$4 snd=$5 pid journal grants sockets
    echo "Checking $type"
    for _ in {1..150}; do
        pid=$(mainpid)
        if test "$(ss -HuanmpO '( sport = :9993 or sport = :19993 )' | grep -c "pid=$pid,")" = 4; then break; fi
        sleep 0.2
    done
    sleep 0.5
    systemctl is-active "$service"
    pid=$(mainpid)
    test "$pid" -gt 1
    test "$(systemctl show -p NRestarts --value "$service")" -eq 0
    sysctl net.core.rmem_max net.core.wmem_max net.core.rmem_default net.core.wmem_default
    test "$(sysctl -n net.core.rmem_max)" = "$rmax"
    test "$(sysctl -n net.core.wmem_max)" = "$wmax"
    test "$(sysctl -n net.core.rmem_default)" = 180224
    test "$(sysctl -n net.core.wmem_default)" = 184320
    sockets=$(ss -HuanmpO '( sport = :9993 or sport = :19993 )')
    echo "$sockets"
    test "$(grep -c "pid=$pid," <<<"$sockets")" = 4
    test "$(grep -c "rb$rcv,t[0-9]*,tb$snd," <<<"$sockets")" = 4
    journal=$(journalctl --no-pager -b -o cat "_PID=$pid")
    echo "$journal"
    if [ "$type" != baseline ]; then
        grants=$(grep 'physical UDP buffers' <<<"$journal")
        test "$(wc -l <<<"$grants")" -eq 1
        grep -q "SO_RCVBUF requested=4194304 actual=$rcv;" <<<"$grants" || grep -q "SO_RCVBUF requested=4194304 actual=$rcv (WARNING: capped" <<<"$grants"
        grep -q 'sockets=4, minimum bytes' <<<"$grants"
        test "$(grep -c 'Created post-decode packet ingestion thread' <<<"$journal")" -eq 2
        grep -q "SO_SNDBUF requested=2097152 actual=$snd" <<<"$grants"
        if [[ "$type" == readonly-low* ]]; then
            test "$(grep -o 'WARNING: capped' <<<"$grants" | wc -l)" = 2
            test "$(grep -c 'WARNING: cannot raise' <<<"$journal")" = 2
        elif grep -Eq 'WARNING: (capped|cannot raise|getsockopt failed|cannot read /proc/sys/net/core)' <<<"$journal"; then
            return 1
        fi
    fi
    echo "ZT PASS $type pid=$pid"
}

if test -e /test/first-boot; then
    test "$(cat /test/first-boot)" != "$(cat /proc/sys/kernel/random/boot_id)"
    verify reboot 4194304 2097152 8388608 4194304
    cmp /var/lib/zerotier-one/identity.public /test/old.public
    echo "ZT QUALIFICATION PASSED"
    systemctl --no-block poweroff
    exit 0
fi

test ! -e /var/lib/zerotier-one/identity.secret
/test/zerotier-tap-test
install -Dm644 /test/single.conf /var/lib/zerotier-one/local.conf
dpkg -i "${baseline[0]}"
verify baseline 4194304 2097152 8388608 4194304
# Leave the baseline's unmodified single-core path before enabling the new workers.
install -m 0644 /test/multicore.conf /var/lib/zerotier-one/local.conf
sysctl -w net.core.rmem_max=212992 net.core.wmem_max=262144
old=$(mainpid)
cp /var/lib/zerotier-one/identity.public /test/old.public
dpkg -i "$candidate"
test "$(mainpid)" != "$old"
test "$(dpkg-query -W -f='${Version}' zerotier-one)" = "$version"
systemctl is-enabled "$service"
verify upgrade 4194304 2097152 8388608 4194304
cmp /var/lib/zerotier-one/identity.public /test/old.public

# Exercise failure with another port already present. This VM has no adapter
# other than loopback; these synthetic networks never reach a controller.
first=1122334455667788
second=1122334455667789
pid=$(mainpid)
zerotier-cli join "$first"
mount --bind /dev/null /dev/net/tun
if zerotier-cli join "$second"; then
    echo "expected a TAP creation error"
    false
fi
umount /dev/net/tun
test "$(mainpid)" = "$pid"
test ! -e "/var/lib/zerotier-one/networks.d/$second.conf"
zerotier-cli listnetworks | grep "$first"
zerotier-cli join "$second"
zerotier-cli listnetworks | grep "$second"
zerotier-cli leave "$second"
test ! -e "/var/lib/zerotier-one/networks.d/$second.conf"
test "$(mainpid)" = "$pid"
echo "ZT PASS failed second TAP, retained first, retry and leave"

restart() {
    local old
    old=$(mainpid)
    # Keep the stock unit's 5-starts-per-10-seconds limit enabled.
    sleep 2
    sysctl -w "net.core.rmem_max=$2" "net.core.wmem_max=$3"
    systemctl restart "$service"
    test "$(mainpid)" != "$old"
    verify "$1" "$4" "$5" "$6" "$7"
}
restart low 212992 262144 4194304 2097152 8388608 4194304
zerotier-cli listnetworks | grep "$first"
mount --bind /dev/null /dev/net/tun
restart blocked-restore 4194304 2097152 4194304 2097152 8388608 4194304
test -e "/var/lib/zerotier-one/networks.d/$first.conf"
test -e "/var/lib/zerotier-one/networks.d/$first.local.conf"
if zerotier-cli listnetworks | grep "$first"; then false; fi
zerotier-cli leave "$first"
test ! -e "/var/lib/zerotier-one/networks.d/$first.conf"
test ! -e "/var/lib/zerotier-one/networks.d/$first.local.conf"
umount /dev/net/tun
echo 'ZT PASS leave after failed startup restore'
restart high 16777216 8388608 16777216 8388608 8388608 4194304
restart high-rx 16777216 262144 16777216 2097152 8388608 4194304
restart high-tx 212992 8388608 4194304 8388608 8388608 4194304
install -Dm644 /test/readonly.conf /run/systemd/system/zerotier-one.service.d/readonly.conf
systemctl daemon-reload
restart readonly-equal 4194304 2097152 4194304 2097152 8388608 4194304
restart readonly-high 16777216 8388608 16777216 8388608 8388608 4194304
restart readonly-low-half 2097152 1048576 2097152 1048576 4194304 2097152
restart readonly-low 212992 262144 212992 262144 425984 524288
test -e /var/lib/zerotier-one/zerotier-one.pid
exec 9<>/dev/tcp/127.0.0.1/9993
sleep 0.2
systemctl stop "$service"
exec 9>&-
test ! -e /var/lib/zerotier-one/zerotier-one.pid
test "$(systemctl show -p Result --value "$service")" = success
if journalctl -b -u "$service" -o cat | grep -Ei 'terminate called|core.dump|ABRT|status=6/|status=11/|timed out'; then false; fi
echo "ZT PASS clean multicore stops"
test "$(zerotier-one -v)" = 1.16.2
test "$(sysctl -n net.core.rmem_max)" = 212992
test "$(sysctl -n net.core.wmem_max)" = 262144
timeout -k 10 3 strace -y -s 8 -e trace=openat,write,setuid,socket -o /run/zt.trace /usr/sbin/zerotier-one || test "$?" = 124
grep -E '/proc/sys/net/core/|setuid|socket\(AF_INET6?, SOCK_DGRAM' /run/zt.trace
awk '
    /^write.*rmem_max.*4194304.*= 8$/ { r=NR }
    /^write.*wmem_max.*2097152.*= 8$/ { w=NR }
    /setuid\(/ && !uid { uid=NR }
    /socket\(AF_INET6?, SOCK_DGRAM/ && !udp { udp=NR }
    END { exit !(r && w && uid > r && uid > w && udp > uid) }
' /run/zt.trace
echo 'ZT PASS CLI did not change ceilings; daemon wrote both before setuid and first UDP socket'
cp /proc/sys/kernel/random/boot_id /test/first-boot
systemctl --no-block reboot
