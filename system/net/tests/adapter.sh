#!/usr/bin/bash
# sw0 (system/net/adapter.sh, docs/network.md "sw0") with the broker and both dialers, in throwaway network namespaces: what goes out by it and
# what doesn't, that this computer becomes nobody's router, another firewall, forwarding turned on by others, an exit node, a new
# network, a reload that takes its rules away, and everything as it was afterwards. No root, nothing of this machine's touched.
#   system/net/tests/adapter.sh [BUILD_DIR]      (podman, for its user namespace; build/system)
here=$(dirname "$(readlink -f "$0")")
NET_BUILD=$(readlink -f "${1:-$here/../../../build/system}")
if [[ ${1:-} != inside ]]; then
    log=$(mktemp); trap 'rm -f "$log"' EXIT  # (a file: what is left running would hold a pipe open)
    timeout -k 2 58 podman unshare unshare -n -m -p -f --kill-child --mount-proc "$(readlink -f "$0")" inside "$NET_BUILD" >"$log" 2>&1
    grep -v Killed "$log"; grep -q "^finished" "$log" && ! grep -q "^FAIL" "$log"; exit
fi
# W: the internet and the LAN's router; N: a neighbour in the LAN; V: behind another interface (a VPN, a libvirt bridge).
export PATH=/usr/sbin:/usr/bin LC_ALL=C
B=$2
mount -t tmpfs t /run; mkdir -p /run/netns; mount -t sysfs s /sys 2>/dev/null
ok() { if [[ "$2" == "$3" ]]; then echo "ok    $1"; else echo "FAIL  $1: $2 (want $3)"; fi; }
until_is() { local i; for ((i = 0; i < 50; i++)); do [[ $(eval "$1") == "$2" ]] && return; sleep .1; done; }
ip link set lo up
for n in W N V; do ip netns add $n; ip -n $n link set lo up; done
ip -n W link add br0 type bridge; ip -n W link set br0 up; ip -n W addr add 192.168.50.1/24 dev br0; ip -n W addr add 203.0.113.1/32 dev lo; ip -n W addr add 203.0.113.2/32 dev lo; ip -n W -6 addr add 2001:db8::1/128 dev lo
ip link add up0 type veth peer name wh netns W; ip -n W link set wh master br0 up; ip addr add 192.168.50.2/24 dev up0; ip link set up0 up; ip route add default via 192.168.50.1
ip -6 addr add 2001:db8:1::2/64 dev up0 nodad; ip -n W -6 addr add 2001:db8:1::1/64 dev br0 nodad; ip -6 route add default via 2001:db8:1::1
ip -n N link add e0 type veth peer name wn netns W; ip -n W link set wn master br0 up; ip -n N addr add 192.168.50.9/24 dev e0; ip -n N link set e0 up
ip link add vm0 type veth peer name e0 netns V; ip addr add 10.77.0.1/24 dev vm0; ip link set vm0 up; ip -n V addr add 10.77.0.2/24 dev e0; ip -n V link set e0 up; ip -n V route add default via 10.77.0.1
ip -n N route add 10.77.0.0/24 via 192.168.50.2; ip -n N route add 198.19.83.0/30 via 192.168.50.2; ip -n W route add 10.77.0.0/24 via 192.168.50.2
cat >/run/s.py <<'P'
import socket,sys
s=socket.socket(socket.AF_INET6 if ":" in sys.argv[1] else socket.AF_INET); s.setsockopt(1,2,1); s.bind((sys.argv[1],80)); s.listen()
while True: c,p=s.accept(); c.sendall(p[0].encode()); c.close()
P
for a in 203.0.113.1 203.0.113.2 2001:db8::1; do ip netns exec W python3 /run/s.py $a & done
ip netns exec V python3 /run/s.py 10.77.0.2 & python3 /run/s.py 192.168.50.2 & python3 /run/s.py 10.77.0.1 &
export STILLWATER_NET_RUN=/run/sn; mkdir -p /run/sn /run/state
pins=(--pin out.test=203.0.113.1 --pin six.test=2001:db8::1 --pin own.lan=192.168.50.2 --pin vm.lan=10.77.0.2)
"$B/stillwater-net-dialer" --socket /run/sn/dialer.sock "${pins[@]}" &
"$B/stillwater-netd" --socket /run/net.sock --dialer /run/sn/dialer.sock --adapter /run/sn/sw0.sock --state /run/state --managed /run/none --metered /run/none 2>/run/netd.log &
ln -s sw0.state /run/sn/sw0.sock.state
# through the broker: "who the server saw, which way"
cat >/run/c.py <<'P'
import socket,json,sys
def raw(q):
    s=socket.socket(socket.AF_UNIX); s.settimeout(12); s.connect("/run/net.sock"); s.sendall(q); return s
def all(s):
    b=b""
    while x:=s.recv(9999): b+=x
    return b
if sys.argv[1]=="ask": print(all(raw((" ".join(sys.argv[2:])+"\n").encode())).decode().strip()); sys.exit()
h=sys.argv[1]; rule=("lan:" if h.endswith(".lan") else "")+"tcp://"+h+":80"
b=all(raw(f"CONNECT {h}:80 HTTP/1.1\r\nX-Stillwater-App: dev.example.a\r\nX-Stillwater-Rule: {rule}\r\n\r\n".encode()))
row=json.loads(all(raw(b"RECENT 1\n")))[0]
print(b.split(b"\r\n\r\n",1)[-1].decode() or "no", row["via"] or "-")
P
via() { python3 /run/c.py "$@"; }
get() { local p=(); [[ $1 != H ]] && p=(ip netns exec "$1"); "${p[@]}" python3 -c "
import socket
s=socket.socket(); s.settimeout(1.2)
try: s.connect(('$2',80)); print(s.recv(99).decode())
except Exception: print('no')"; }
fw() { cat /proc/sys/net/ipv4/conf/{all,up0,vm0}/forwarding | tr -d '\n'; }
sleep .7
ok "before it: without" "$(via out.test)" "192.168.50.2 -"
before="$(fw) $(ip rule | wc -l) $(nft list ruleset | wc -l)"
start() { bash "$here/../adapter.sh" run 2>/run/adapter.log & A=$!; until_is 'head -1 /run/sn/sw0.state 2>/dev/null' up
    ip netns exec stillwater "$B/stillwater-net-dialer" --socket /run/sn/sw0.sock & D=$!; until_is 'test -S /run/sn/sw0.sock && echo y' y; }
start
ok "by sw0, as this computer" "$(via out.test)" "192.168.50.2 sw0"
ok "IPv6: without it" "$(via six.test)" "2001:db8:1::2 -"
ok "a server on this computer, by its address in the network: without it" "$(via own.lan)" "192.168.50.2 -"
ok "behind the other interface" "$(via vm.lan)" "10.77.0.1 sw0"
via ask ROUTE app:dev.example.a if:up0 >/dev/null; ok "one interface asked for: that one" "$(via out.test)" "192.168.50.2 up0"; via ask ROUTE app:dev.example.a - >/dev/null
ok "the neighbour can't go through this computer" "$(get N 10.77.0.2)" no
ok "nor into its namespace" "$(get N 198.19.83.2)" no
ok "nor can what is behind the other interface get out" "$(get V 203.0.113.1)" no
ok "the namespace reaches nothing of this computer" "$(ip netns exec stillwater python3 -c "
import socket
for a in ('10.77.0.1','192.168.50.2','198.19.83.1'):
    s=socket.socket(); s.settimeout(1)
    try: s.connect((a,80)); print('in')
    except OSError as e: print(e.errno,end=' ')")" "113 113 113 "
# another firewall comes, and drops what it doesn't know
iptables -P FORWARD DROP; ip link set vm0 mtu 1400; until_is 'iptables -S FORWARD | grep -c stillwater' 2
ok "a firewall that drops: let through by it" "$(via out.test)" "192.168.50.2 sw0"
iptables -F FORWARD; ip link set vm0 mtu 1450; until_is 'iptables -S FORWARD | grep -c stillwater' 2
ok "loaded again without us: there again" "$(via out.test) $(iptables -S FORWARD | grep -c stillwater)" "192.168.50.2 sw0 2"
iptables -P FORWARD ACCEPT
# our own table taken away (nft flush ruleset)
nft delete table inet stillwater; kill $D; ip link set vm0 mtu 1460; until_is 'nft list table inet stillwater 2>/dev/null | grep -c masquerade' 1; until_is 'head -1 /run/sn/sw0.state 2>/dev/null' up
ip netns exec stillwater "$B/stillwater-net-dialer" --socket /run/sn/sw0.sock & D=$!; sleep .4
ok "our rules taken away: made again" "$(via out.test)" "192.168.50.2 sw0"
# somebody wants this computer to pass packets on
sysctl -qw net.ipv4.ip_forward=1; until_is 'nft list set inet stillwater ours | grep -c elements' 0
ok "forwarding turned on by others: theirs works, and ours" "$(get V 203.0.113.1) $(via out.test)" "10.77.0.2 192.168.50.2 sw0"
ok "still nobody into the namespace" "$(get N 198.19.83.2)" no
sysctl -qw net.ipv4.ip_forward=0; until_is 'nft list set inet stillwater ours | grep -c elements' 1
ok "turned off again: nobody's router again" "$(get N 10.77.0.2) $(via out.test)" "no 192.168.50.2 sw0"
# an exit node: another table by a rule
ip route add default via 10.77.0.2 dev vm0 table 52; ip rule add pref 5270 lookup 52; ip -n V addr add 203.0.113.1/32 dev lo; ip netns exec V python3 /run/s.py 203.0.113.1 & sleep .8
ok "an exit node is followed" "$(via out.test)" "10.77.0.1 sw0"
ip rule del pref 5270; ip route flush table 52
# a firewall it can't know: nothing comes through
nft 'add table ip other; add chain ip other F { type filter hook forward priority 5; policy drop; }'
via out.test >/run/r1 & p1=$!; via out.test >/run/r2 & p2=$!; wait $p1 $p2; r=$(cat /run/r1 /run/r2)
ok "nothing comes through it: without, and then not tried again" "$(sort -u <<<"$r") | $(t=$SECONDS; via out.test; ((SECONDS - t < 2)) && echo soon) | $(via ask STATUS | grep -c '"adapter":{"state":"down"')" "192.168.50.2 - | 192.168.50.2 -
soon | 1"
nft delete table ip other
kill $D; kill -TERM $A; wait $A 2>/dev/null
ok "ended: as before it" "$(fw) $(ip rule | wc -l) $(nft list ruleset | grep -v 'table ip filter' | grep -c sw0)$(ip -br link | grep -c sw0)$(ip netns | grep -c stillwater)$(ls /run/sn | grep -c 'state\|kept' | tr -d '\n')" "${before% *} 0001"
ok "and without it" "$(via out.test)" "192.168.50.2 -"
bash "$here/../adapter.sh" run 2>/dev/null & A=$!; until_is 'head -1 /run/sn/sw0.state 2>/dev/null' up; kill -KILL $A; bash "$here/../adapter.sh" clean
ok "killed: what it left is taken away" "$(fw)$(ip -br link | grep -c sw0)$(nft list tables | grep -c stillwater)" "00000"
left=
for ms in 05 12 20 30 45 60 80; do  # told to end at any moment, a change of the network just before
    bash "$here/../adapter.sh" run 2>>/run/adapter.log & A=$!; until_is 'head -1 /run/sn/sw0.state 2>/dev/null' up; sleep .4
    ip link set vm0 mtu $((1300 + 10#$ms)); sleep .3; sleep .$ms; kill -TERM $A; t=$SECONDS; wait $A; left+="$?$(ip -br link | grep -c sw0)$(nft list tables | grep -c stillwater)$(ls /run/sn | grep -c 'sw0.state$\|kept')$((SECONDS - t > 3)) "
done
ok "ended at any moment: all gone, and soon" "$left" "00000 00000 00000 00000 00000 00000 00000 "
echo finished
kill $(jobs -p) 2>/dev/null
