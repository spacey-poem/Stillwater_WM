"""A stand-in for devices that announce themselves (mDNS), on the loopback interface only: for daemon.py and scripts/probe/plugin_sockets.sh."""
import socket, struct, threading

GROUP, PORT, LO = "224.0.0.251", 5353, "127.0.0.1"
PTR, SRV, A = 12, 33, 1

def name(*labels): return b"".join(bytes([len(l)]) + l for l in ((x.encode() if isinstance(x, str) else x) for x in labels)) + b"\0"
def dotted(s): return name(*s.split("."))
def record(n, kind, data, ttl=120): return n + struct.pack("!HHIH", kind, 1, ttl, len(data)) + data
def answer(*records): return struct.pack("!6H", 0, 0x8400, 0, len(records), 0, 0) + b"".join(records)

class Devices:
    """`services`: (type, name, host, port, address). `whole`: everything in one answer; else each thing as it is asked for."""
    def __init__(self, services, whole=True, extra=()):
        self.services, self.whole, self.extra, self.asked = services, whole, list(extra), []
        s = self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.setsockopt(socket.IPPROTO_IP, 49, 0)  # IP_MULTICAST_ALL: only what comes in here
        s.bind((GROUP, PORT))
        s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, socket.inet_aton(GROUP) + socket.inet_aton(LO))
        s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(LO))
        # Answers come from port 5353 of an address: a socket on the group's can't be told apart otherwise.
        threading.Thread(target=self.run, daemon=True).start()
    def close(self): self.s.close()
    def run(self):
        while True:
            try: q, who = self.s.recvfrom(9000)
            except OSError: return
            if len(q) < 12 or q[2] & 0x80: continue
            for packet in self.extra + [answer(*r) for r in self.answers(q)]:
                try: self.s.sendto(packet, (GROUP, PORT) if who[1] == PORT else who)
                except OSError: pass
    def answers(self, q):
        out, low = [], q.lower()
        for kind, title, host, port, address in self.services:
            t, h = dotted(kind + ".local"), dotted(host)
            inst = name(title) [:-1] + t
            ptr, srv, a = record(t, PTR, inst), record(inst, SRV, struct.pack("!3H", 0, 0, port) + h), record(h, A, socket.inet_aton(address))
            want = {PTR: t.lower() + b"\0\x0c" in low, SRV: inst.lower() + b"\0\x21" in low, A: h.lower() + b"\0\x01" in low}
            self.asked += [k for k in want if want[k]]
            if want[PTR]: out.append([a, srv, ptr] if self.whole else [ptr])
            if want[SRV]: out.append([srv])
            if want[A]: out.append([a])
        return out
