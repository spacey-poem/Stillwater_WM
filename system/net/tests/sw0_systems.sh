#!/usr/bin/bash
# sw0 as it is installed, on whole systems: systemd's units, `stillwater-system-setup sw0 on|off|status`, beside ufw and Docker
# (Debian) and firewalld (Fedora), a dialer that dies, an update, a restart of the computer, and off again. In two containers side
# by side, with no network but one of their own. No root, nothing of this machine's touched. adapter.sh has the finer points.
#   system/net/tests/sw0_systems.sh [debian|fedora]      (podman; the first run fetches its two images' packages)
set -uo pipefail
here=$(dirname "$(readlink -f "$0")")
if [[ ${1:-} != inside ]]; then
    w=$(mktemp -d); names=()
    trap 'for n in "${names[@]}"; do podman rm -f -t 0 "$n" >/dev/null 2>&1; done; rm -rf "$w"' EXIT
    image() {  # NAME, the Containerfile on stdin
        podman image exists "localhost/stillwater-sw0-$1" || { mkdir -p "$w/$1"; cat >"$w/$1/Containerfile"; podman build -q -t "localhost/stillwater-sw0-$1" "$w/$1" >/dev/null; }
    }
    [[ ${1:-debian} != debian ]] || image debian <<'I' || exit 1
FROM docker.io/library/debian:13
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends systemd systemd-sysv dbus ufw docker.io nftables iptables iproute2 python3 procps libsystemd0 libstdc++6 >/dev/null && systemctl disable docker.service docker.socket ufw nftables; systemctl mask systemd-networkd systemd-logind getty.target; true
CMD ["/sbin/init"]
I
    [[ ${1:-fedora} != fedora ]] || image fedora <<'I' || exit 1
FROM registry.fedoraproject.org/fedora:45
RUN dnf install -y -q --setopt=install_weak_deps=False systemd dbus-broker firewalld nftables iproute python3 procps-ng systemd-libs libstdc++ >/dev/null && systemctl disable firewalld; systemctl mask systemd-networkd systemd-logind systemd-resolved getty.target; true
CMD ["/sbin/init"]
I
    DESTDIR=$w/stage PREFIX=/usr/local "$here/../install.sh" >/dev/null || exit 1
    one() {
        local n=$1 c=$2 i part
        podman run -d --name "$c" --privileged --systemd=always --network=none -v "$w/stage/usr/local:/stage:ro" -v "$here:/t:ro" "localhost/stillwater-sw0-$n" >/dev/null || return 1
        for part in first again; do
            for ((i = 0; i < 100; i++)); do [[ $(podman exec "$c" systemctl is-system-running 2>/dev/null) =~ running|degraded ]] && break; sleep .1; done
            timeout 100 podman exec "$c" bash /t/sw0_systems.sh inside "$n" $part 2>&1
            [[ $part == first ]] && podman restart -t 5 "$c" >/dev/null
        done
    }
    for n in ${1:-debian fedora}; do c=stillwater-sw0-$n-$$; names+=("$c"); one "$n" "$c" >"$w/$n.log" & done
    wait
    bad=0
    for n in ${1:-debian fedora}; do sed "s/^/$n: /" "$w/$n.log"; grep -q "^finished" "$w/$n.log" && ! grep -q "^FAIL" "$w/$n.log" || bad=1; done
    exit $bad
fi
system=$2 part=$3 setup=/usr/local/libexec/stillwater/stillwater-system-setup
export LC_ALL=C
ok() { if [[ "$2" == "$3" ]]; then echo "ok    $1"; else echo "FAIL  $1: $2 (want $3)"; fi; }
until_is() { local i; for ((i = 0; i < 60; i++)); do [[ $(eval "$1") == "$2" ]] && return; sleep .1; done; }
in_() { nsenter --net=/run/netns/$1 "${@:2}"; }
# W: the internet (nsenter: `ip -n` mounts a /sys, which a container may not), one server in it that says whom it sees
ip netns add W; ip link add up0 type veth peer name e0 netns W; ip addr add 192.168.50.2/24 dev up0; ip link set up0 up; ip route add default via 192.168.50.1
in_ W ip addr add 192.168.50.1/24 dev e0; in_ W ip link set e0 up; in_ W ip link set lo up; in_ W ip addr add 203.0.113.1/32 dev lo
serve='import socket
s=socket.socket(); s.setsockopt(1,2,1); s.bind(("203.0.113.1",80)); s.listen()
while True: c,p=s.accept(); c.sendall(p[0].encode()); c.close()'
systemd-run -q --unit "w$RANDOM" nsenter --net=/run/netns/W python3 -c "$serve"
grep -q out.test /etc/hosts || echo "203.0.113.1 out.test" >>/etc/hosts
via() { python3 - <<'P'
import socket,json
def ask(q):
    s=socket.socket(socket.AF_UNIX); s.settimeout(20); s.connect("/run/stillwater-net.sock"); s.sendall(q); b=b""
    while x:=s.recv(9999): b+=x
    return b
b=ask(b"CONNECT out.test:80 HTTP/1.1\r\nX-Stillwater-App: dev.example.a\r\nX-Stillwater-Rule: tcp://out.test:80\r\n\r\n")
row=json.loads(ask(b"RECENT 1\n"))[0]
print(b.split(b"\r\n\r\n",1)[-1].decode() or "no", row["via"] or "-")
P
}
nudge() { ip link set up0 mtu $((1400 + RANDOM % 90)); sleep 1.2; }  # (else it looks every half a minute)
by_sw0="192.168.50.2 sw0"
if [[ $part == again ]]; then  # the computer was restarted
    until_is "$setup sw0 status" on
    ok "restarted: on by itself" "$($setup sw0 status) $(via)" "on $by_sw0"
    systemctl stop ufw docker docker.socket firewalld 2>/dev/null; nudge
    ok "off" "$($setup sw0 off) $(via)" "off 192.168.50.2 -"
    ok "nothing of it left" "$(ip link | grep -c sw0) $(ip netns | grep -c stillwater) $(nft list ruleset | grep -c 'sw0\|inet stillwater') $(ip rule | grep -c 5200) $(ls /run/stillwater-net | grep -c 'state\|kept') $(systemctl is-active stillwater-net-adapter stillwater-net-sw0-dialer.socket | tr '\n' ' ')" "0 0 0 0 0 inactive inactive "
    echo finished; exit
fi
cp -r /stage/. /usr/local/; $setup activate net >/dev/null
ok "as shipped: off" "$($setup sw0 status) $(via)" "off 192.168.50.2 -"
ok "on" "$($setup sw0 on) $(via)" "on $by_sw0"
kill -KILL "$(systemctl show -P MainPID stillwater-net-sw0-dialer)"; sleep .3
ok "its dialer killed: there again" "$(via)" "$by_sw0"
if [[ $system == debian ]]; then
    ufw --force enable >/dev/null
    ok "ufw turned on: nothing is lost" "$(via | cut -d' ' -f1)" 192.168.50.2
    nudge; ok "... and by sw0 still" "$(via)" "$by_sw0"
    ufw reload >/dev/null; nudge; ok "ufw loaded again" "$(via)" "$by_sw0"
    systemctl start docker; until_is 'docker info >/dev/null 2>&1 && echo y' y; nudge
    ok "beside Docker" "$(via) $(cat /proc/sys/net/ipv4/ip_forward)" "$by_sw0 1"
    # what a container of Docker's would have: an address on docker0
    ip netns add C; ip link add c0 type veth peer name e0 netns C; ip link set c0 master docker0 up; in_ C ip addr add 172.17.0.9/16 dev e0; in_ C ip link set e0 up; in_ C ip route add default via 172.17.0.1; sleep 1
    ok "Docker's own containers get out as before" "$(in_ C timeout 3 python3 -c 'import socket; print(socket.create_connection(("203.0.113.1",80)).recv(99).decode())' 2>/dev/null)" 192.168.50.2
    systemctl enable -q ufw docker
else
    systemctl start firewalld; nudge
    ok "beside firewalld" "$(via) $(firewall-cmd --get-zone-of-interface=sw0)" "$by_sw0 trusted"
    firewall-cmd -q --reload; nudge; ok "firewalld loaded again" "$(via)" "$by_sw0"
    systemctl restart firewalld; nudge; ok "firewalld started again" "$(via)" "$by_sw0"
    systemctl enable -q firewalld
fi
$setup activate net >/dev/null; until_is "$setup sw0 status" on
ok "installed again: still on" "$($setup sw0 status) $(via)" "on $by_sw0"
