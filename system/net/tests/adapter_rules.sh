#!/usr/bin/bash
# The rules sw0 will need (docs/network.md "sw0", not built yet), tried in throwaway network namespaces: Stillwater's own
# namespace gets out as us, the machine becomes nobody's router, and libvirt, a firewall that drops and an exit node are lived with.
# No root, nothing of this machine's touched.      system/net/tests/adapter_rules.sh      (podman, for its user namespace)
if [[ ${1:-} != inside ]]; then
    out=$(timeout 55 podman unshare unshare -n -m -p -f --mount-proc "$(readlink -f "$0")" inside 2>&1 | grep -v Killed); echo "$out"
    grep -q "nothing left" <<<"$out" && ! grep -qE "^FAIL|rror" <<<"$out"; exit
fi
# H = the machine (this netns), W = the internet + LAN router, N = a LAN neighbour,
# V = what is behind another link of H's (a VPN / a libvirt bridge), S = Stillwater's namespace.
export PATH=/usr/sbin:/usr/bin
mount -t tmpfs t /run; mkdir -p /run/netns; mount -t sysfs s /sys 2>/dev/null
ok(){ if [[ "$2" == "$3" ]]; then echo "ok    $1"; else echo "FAIL  $1: $2 (want $3)"; fi; }
ip link set lo up
for n in W N V S; do ip netns add $n; ip -n $n link set lo up; done
ip -n W link add br0 type bridge; ip -n W link set br0 up; ip -n W addr add 192.168.50.1/24 dev br0; ip -n W addr add 203.0.113.1/32 dev lo
ip link add up0 type veth peer name wh netns W; ip -n W link set wh master br0 up; ip addr add 192.168.50.2/24 dev up0; ip link set up0 up; ip route add default via 192.168.50.1
ip -n N link add e0 type veth peer name wn netns W; ip -n W link set wn master br0 up; ip -n N addr add 192.168.50.9/24 dev e0; ip -n N link set e0 up
ip link add vm0 type veth peer name e0 netns V; ip addr add 10.77.0.1/24 dev vm0; ip link set vm0 up; ip -n V addr add 10.77.0.2/24 dev e0; ip -n V link set e0 up; ip -n V route add default via 10.77.0.1
ip -n N route add 10.77.0.0/24 via 192.168.50.2; ip -n N route add 198.19.83.0/30 via 192.168.50.2; ip -n W route add 10.77.0.0/24 via 192.168.50.2
# what the server sees
cat >/run/s.py <<'P'
import socket,threading,sys
def serve(a):
    s=socket.socket(); s.setsockopt(1,2,1); s.bind((a,80)); s.listen()
    while True: c,p=s.accept(); c.sendall(p[0].encode()); c.close()
serve(sys.argv[1])
P
ip netns exec W python3 /run/s.py 203.0.113.1 & ip netns exec V python3 /run/s.py 10.77.0.2 & ip netns exec S python3 /run/s.py 0.0.0.0 &
python3 /run/s.py 10.77.0.1 &
sleep .7
get(){ local p=(); [[ $1 != H ]] && p=(ip netns exec $1); "${p[@]}" python3 -c "
import socket,sys
s=socket.socket(); s.settimeout(1.2)
try: s.connect(('$2',80)); print(s.recv(99).decode())
except Exception as e: print('no')"; }
ok "before: the neighbour can't go through us" "$(get N 10.77.0.2)" no
# --- the adapter
ip link add sw0 type veth peer name net0 netns S; ip addr add 198.19.83.1/30 dev sw0; ip link set sw0 up
ip -n S addr add 198.19.83.2/30 dev net0; ip -n S link set net0 up; ip -n S route add default via 198.19.83.1
sysctl -qw net.ipv4.conf.sw0.forwarding=1
ok "only sw0 forwarding: no answer comes back" "$(get S 203.0.113.1)" no
nft -f - <<'R'
table inet stillwater {
  chain sw_guard { iifname != "sw0" drop comment "not a router"
 }
  chain sw_forward { type filter hook forward priority -10; policy accept;
    oifname "sw0" ct state established,related accept
    oifname "sw0" drop
    iifname "sw0" ct state new,established,related accept
    jump sw_guard
 }
  chain sw_nat { type nat hook postrouting priority srcnat; ip saddr 198.19.83.0/30 oifname != "sw0" masquerade
 }
  chain sw_input { type filter hook input priority -10; policy accept; iifname "sw0" ct state established,related accept; iifname "sw0" drop
 }
}
R
sysctl -qw net.ipv4.conf.up0.forwarding=1
ok "sw0 and the uplink: out, as us" "$(get S 203.0.113.1)" 192.168.50.2
ok "over the other link too, once it forwards" "$(sysctl -qw net.ipv4.conf.vm0.forwarding=1; get S 10.77.0.2)" 10.77.0.1
ok "the neighbour still can't go through us" "$(get N 10.77.0.2)" no
ok "nor into the namespace" "$(get N 198.19.83.2)" no
ok "the namespace can't reach services of this machine" "$(get S 10.77.0.1)" no
ok "ip_forward itself is still off" "$(cat /proc/sys/net/ipv4/ip_forward)" 0
# --- libvirt/Docker comes later and wants forwarding
ip monitor netconf >/run/mon 2>&1 & sleep .3; : >/run/mon
sysctl -qw net.ipv4.ip_forward=1; sleep .3
ok "somebody turns forwarding on: we're told" "$(grep -c 'inet all forwarding on\|ipv4 all forwarding on\|all forwarding on' /run/mon)" 1
ok "(their machine is stopped by our guard until it goes)" "$(get V 203.0.113.1)" no
nft flush chain inet stillwater sw_guard
ok "guard gone: theirs works" "$(get V 203.0.113.1)" 10.77.0.2
ok "ours too" "$(get S 203.0.113.1)" 192.168.50.2
ok "still nobody into the namespace" "$(get N 198.19.83.2)" no
# --- Docker/ufw/firewalld: a later chain that drops what it doesn't know
nft 'add table ip other; add chain ip other FORWARD { type filter hook forward priority 0; policy drop; }'
ok "another firewall's FORWARD drop: ours is stopped" "$(get S 203.0.113.1)" no
nft 'insert rule ip other FORWARD iifname "sw0" accept'; nft 'insert rule ip other FORWARD oifname "sw0" ct state established,related accept'
ok "with a rule of ours in it: works" "$(get S 203.0.113.1)" 192.168.50.2
# --- Tailscale's exit node: another table by rule
ip route add default via 10.77.0.2 dev vm0 table 52; ip rule add pref 5270 lookup 52; ip -n V addr add 203.0.113.1/32 dev lo; ip netns exec V python3 /run/s.py 203.0.113.1 & sleep .4
nft 'insert rule ip other FORWARD ip saddr 100.64.0.0/10 oifname "vm0" drop'
ok "an exit node, without a rule for the way back" "$(get S 203.0.113.1)" no
ip rule add pref 5200 to 198.19.83.0/30 lookup main
ok "an exit node is followed, answers come back" "$(get S 203.0.113.1)" 10.77.0.1
nft delete table inet stillwater; ip link del sw0; ok "taken away: nothing left" "$(ip -br link | grep -c sw0)$(nft list tables | grep -c stillwater)" 00
kill $(jobs -p) 2>/dev/null
