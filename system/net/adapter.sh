#!/usr/bin/env bash
# stillwater-net-adapter: sw0, Stillwater's own network interface (docs/network.md "sw0"). Root's; run by its unit.
#   run     makes it, keeps it right while the network changes, takes it all away again when it ends
#   clean   takes away what a killed one left
#
# sw0 is one end of a cable; the other is in a network namespace of its own, "stillwater", where only the second dialer
# lives. What it sends comes out here, goes on as this computer's (NAT) and never the other way round: nobody gets in, and this
# computer becomes nobody's router. Whether it works is in $STATE for the broker: "up", or "down" and why.
#
# The rules were tried first in system/net/tests/adapter_rules.sh; this script is in tests/adapter.sh.
set -u
export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C
RUN=${STILLWATER_NET_RUN:-/run/stillwater-net}
STATE=$RUN/sw0.state KEPT=$RUN/sw0.kept NM_CONF=/run/NetworkManager/conf.d/90-stillwater-sw0.conf
NS=stillwater PREF=5200
NETS=(198.19.83 198.19.183 198.18.83 198.18.183)   # x.y.z.0/30, of the block kept for tests of networks: on nobody's network

say() { echo "$*" >&2; }
state() { printf '%s\n' "$@" >"$STATE.new" && chmod 644 "$STATE.new" && mv -f "$STATE.new" "$STATE"; }
have() { command -v "$1" >/dev/null 2>&1; }
inside() { nsenter --net="/run/netns/$NS" ip "$@"; }  # (`ip -n` mounts a /sys as well, which not every container allows)
forwarding() { cat "/proc/sys/net/ipv4/conf/$1/forwarding" 2>/dev/null; }

clean() {
    local dev n
    nft delete table inet stillwater 2>/dev/null
    ip link del sw0 2>/dev/null
    ip netns del "$NS" 2>/dev/null
    while ip rule del pref $PREF 2>/dev/null; do :; done
    if have iptables; then
        for n in "-i sw0" "-o sw0 -m conntrack --ctstate ESTABLISHED,RELATED"; do
            # shellcheck disable=SC2086
            while iptables -w -D FORWARD $n -m comment --comment stillwater -j ACCEPT 2>/dev/null; do :; done
        done
    fi
    if have firewall-cmd; then firewall-cmd --quiet --zone=trusted --remove-interface=sw0 2>/dev/null; fi
    # Forwarding as it was, unless somebody has turned it on for all since.
    if [[ -f $KEPT && $(cat /proc/sys/net/ipv4/ip_forward) == 0 ]]; then
        while read -r dev; do [[ -e /proc/sys/net/ipv4/conf/$dev/forwarding ]] && echo 0 >"/proc/sys/net/ipv4/conf/$dev/forwarding"; done <"$KEPT"
    fi
    rm -f "$KEPT" "$STATE"
    if [[ -f $NM_CONF ]]; then rm -f "$NM_CONF"; have nmcli && nmcli -w 5 general reload conf >/dev/null 2>&1; fi
}

make() {
    local n net=
    for n in "${NETS[@]}"; do
        ip -4 -o addr show | grep -qF " $n." || ip -4 route show table all | grep -qF "$n." || { net=$n; break; }
    done
    [[ $net ]] || { why="every address it could have is taken"; return 1; }
    NET=$net.0/30 HERE=$net.1 THERE=$net.2
    if [[ -d /run/NetworkManager ]]; then
        mkdir -p "$(dirname "$NM_CONF")"
        printf '[keyfile]\nunmanaged-devices+=interface-name:sw0\n' >"$NM_CONF"
        have nmcli && nmcli -w 5 general reload conf >/dev/null 2>&1
    fi
    : >"$KEPT"
    { ip netns add "$NS" && ip link add sw0 type veth peer name net0 netns "$NS" && ip addr add "$HERE/30" dev sw0 && ip link set sw0 up &&
        inside link set lo up && inside addr add "$THERE/30" dev net0 && inside link set net0 up && inside route add default via "$HERE" &&
        echo 1 >/proc/sys/net/ipv4/conf/sw0/forwarding && ip rule add pref $PREF to "$NET" lookup main; } 2>"$RUN/sw0.err" || { why="it couldn't be made: $(head -1 "$RUN/sw0.err")"; return 1; }
    # "ours": the interfaces that take in packets for others only because of us. They pass on nothing but answers to sw0.
    # What asks for this computer itself is told that there is no way: the broker then goes there without sw0.
    nft -f - 2>"$RUN/sw0.err" <<R || { why="its firewall rules weren't taken: $(head -1 "$RUN/sw0.err")"; return 1; }
table inet stillwater {
    set ours { type ifname; }
    chain forward {
        type filter hook forward priority -10; policy accept;
        oifname "sw0" ct state established,related accept
        oifname "sw0" drop
        iifname "sw0" meta l4proto != tcp drop
        iifname "sw0" tcp flags syn / syn,rst tcp option maxseg size set rt mtu
        iifname "sw0" accept
        iifname @ours drop
    }
    chain out {
        type nat hook postrouting priority srcnat; policy accept;
        ip saddr $NET oifname != "sw0" masquerade
    }
    chain in {
        type filter hook input priority -10; policy accept;
        iifname "sw0" ct state established,related accept
        iifname "sw0" reject with icmpx host-unreachable
    }
}
R
}

# The interfaces that lead anywhere: answers come in by them, and have to be passed on to sw0.
ways_out() { ip -4 -o route show table all type unicast 2>/dev/null | grep -oE ' dev [^ ]+' | cut -c6- | sort -u | grep -vxE 'sw0|lo'; }

# Another firewall that stops what it doesn't know, wherever it is.
other_firewall() {
    if have firewall-cmd && [[ $(firewall-cmd --state 2>/dev/null) == running ]]; then
        [[ $(firewall-cmd --get-zone-of-interface=sw0 2>/dev/null) == trusted ]] || firewall-cmd --quiet --zone=trusted --change-interface=sw0
        return
    fi
    have iptables || return 0
    # (Asked only where there is such a chain already: iptables would make its tables just by being asked.)
    nft list chain ip filter FORWARD 2>/dev/null | grep -qiE 'policy drop|drop|reject' || grep -qx filter /proc/net/ip_tables_names 2>/dev/null || return 0
    iptables -w -C FORWARD -i sw0 -m comment --comment stillwater -j ACCEPT 2>/dev/null || iptables -w -I FORWARD -i sw0 -m comment --comment stillwater -j ACCEPT
    iptables -w -C FORWARD -o sw0 -m conntrack --ctstate ESTABLISHED,RELATED -m comment --comment stillwater -j ACCEPT 2>/dev/null ||
        iptables -w -I FORWARD -o sw0 -m conntrack --ctstate ESTABLISHED,RELATED -m comment --comment stillwater -j ACCEPT
}

keep_right() {
    local dev any=
    if ! ip link show sw0 >/dev/null 2>&1 || ! nft list table inet stillwater >/dev/null 2>&1 || ! ip rule show pref $PREF | grep -q .; then
        say "something of it was taken away: making it again"
        clean
        make || { state down "$why"; say "$why"; return 1; }
        # The dialer is in the namespace that was: a new one for the new.
        [[ ${INVOCATION_ID:-} ]] && systemctl --no-block try-restart stillwater-net-sw0-dialer.service
    fi
    if [[ $(cat /proc/sys/net/ipv4/ip_forward) == 1 ]]; then
        # Docker, libvirt or the person want this computer to pass packets on: then that is theirs to rule.
        nft flush set inet stillwater ours
        : >"$KEPT"
    else
        for dev in $(ways_out); do
            [[ $(forwarding "$dev") == 0 ]] || continue
            nft add element inet stillwater ours "{ \"$dev\" }" && echo "$dev" >>"$KEPT" && echo 1 >"/proc/sys/net/ipv4/conf/$dev/forwarding"
        done
    fi
    [[ $(forwarding sw0) == 1 ]] || echo 1 >/proc/sys/net/ipv4/conf/sw0/forwarding
    other_firewall
    # (No way out at all isn't its fault: without sw0 there would be none either.)
    state up
}

case ${1:-} in
    clean) clean ;;
    run)
        mkdir -p "$RUN"
        for need in ip nft nsenter; do have $need || { state down "$need isn't installed"; say "$need isn't installed"; exit 1; }; done
        clean
        # Told to end, it finishes what it is doing and then takes all of it away: a trap that did would do so in the middle of a check,
        # which would find it gone and make it again.
        ending= monitor=
        trap 'ending=1; [[ $monitor ]] && kill "$monitor" 2>/dev/null' INT TERM
        watch() { exec 3< <(exec ip monitor link address route rule netconf 2>/dev/null); monitor=$!; }
        make || { say "$why"; w=$why; clean; state down "$w"; exit 1; }
        keep_right
        [[ ${NOTIFY_SOCKET:-} ]] && systemd-notify --ready
        watch
        while [[ ! $ending ]]; do
            # A change, or half a minute (a firewall that was loaded again tells nobody). A burst of them is one.
            read -r -t 30 -u 3 _; rc=$?
            [[ $ending ]] && break
            if ((rc != 0 && rc < 128)); then sleep 2; watch; fi
            while [[ ! $ending ]] && read -r -t 0.3 -u 3 _; do :; done
            [[ $ending ]] || keep_right
        done
        clean
        kill "$monitor" 2>/dev/null
        exit 0 ;;
    *) echo "stillwater-net-adapter run|clean" >&2; exit 2 ;;
esac
