#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>
#include <bpf/bpf_endian.h>

char LICENSE[] SEC("license") = "Dual BSD/GPL";

#define MSG_PEEK 2

// Bytes per process (TGID), TCP and UDP alike, so QUIC/HTTP-3 counts too.
// Loopback traffic is skipped: it isn't data use, and both ends would count
// it. comm is the process name at its first packet, for naming processes
// that exit before the session resolves their pid.
struct net_stat {
    __u64 rx_bytes;
    __u64 tx_bytes;
    char comm[16];
};

// LRU, so a map the daemon hasn't swept (no client connected) evicts the
// longest-quiet pids instead of refusing new ones once full.
struct {
    __uint(type, BPF_MAP_TYPE_LRU_HASH);
    __uint(max_entries, 16384);
    __type(key, __u32);
    __type(value, struct net_stat);
} app_stats SEC(".maps");

static __always_inline bool is_loopback(struct sock *sk)
{
    __u16 family = BPF_CORE_READ(sk, __sk_common.skc_family);
    if (family == 2 /* AF_INET */) {
        __u32 daddr = BPF_CORE_READ(sk, __sk_common.skc_daddr);
        __u32 saddr = BPF_CORE_READ(sk, __sk_common.skc_rcv_saddr);
        // Network byte order: the first octet is the low byte.
        return (daddr & 0xff) == 127 || (saddr & 0xff) == 127;
    }
    if (family == 10 /* AF_INET6 */) {
        struct in6_addr d = BPF_CORE_READ(sk, __sk_common.skc_v6_daddr);
        // ::1, or ::ffff:127.x.y.z (an IPv4 peer on a dual-stack socket).
        if (d.in6_u.u6_addr32[0] == 0 && d.in6_u.u6_addr32[1] == 0) {
            if (d.in6_u.u6_addr32[2] == 0 && d.in6_u.u6_addr32[3] == bpf_htonl(1)) return true;
            if (d.in6_u.u6_addr32[2] == bpf_htonl(0xffff) && (d.in6_u.u6_addr32[3] & 0xff) == 127) return true;
        }
    }
    return false;
}

static __always_inline void account(struct sock *sk, long bytes, bool rx)
{
    if (bytes <= 0 || is_loopback(sk))
        return;

    __u32 pid = bpf_get_current_pid_tgid() >> 32;
    if (pid == 0)
        return;  // softirq / kernel thread: no process to charge

    struct net_stat *stat = bpf_map_lookup_elem(&app_stats, &pid);
    if (!stat) {
        struct net_stat zero = {};
        bpf_get_current_comm(zero.comm, sizeof(zero.comm));
        bpf_map_update_elem(&app_stats, &pid, &zero, BPF_NOEXIST);
        stat = bpf_map_lookup_elem(&app_stats, &pid);
        if (!stat)
            return;
    }
    if (rx)
        __sync_fetch_and_add(&stat->rx_bytes, bytes);
    else
        __sync_fetch_and_add(&stat->tx_bytes, bytes);
}

// fentry/fexit (BPF trampolines) rather than kprobes: a QUIC download is
// thousands of recvmsg calls a second, and these cost a fraction as much.
// The send side is counted on return, so only bytes actually queued count.

SEC("fexit/tcp_sendmsg")
int BPF_PROG(tcp_sendmsg_exit, struct sock *sk, struct msghdr *msg, size_t size, int ret)
{
    account(sk, ret, false);
    return 0;
}

// What the reader actually consumed (tcp_recvmsg's peeks don't get here).
SEC("fentry/tcp_cleanup_rbuf")
int BPF_PROG(tcp_cleanup_rbuf_entry, struct sock *sk, int copied)
{
    account(sk, copied, true);
    return 0;
}

SEC("fexit/udp_sendmsg")
int BPF_PROG(udp_sendmsg_exit, struct sock *sk, struct msghdr *msg, size_t len, int ret)
{
    account(sk, ret, false);
    return 0;
}

SEC("fexit/udpv6_sendmsg")
int BPF_PROG(udpv6_sendmsg_exit, struct sock *sk, struct msghdr *msg, size_t len, int ret)
{
    account(sk, ret, false);
    return 0;
}

SEC("fexit/udp_recvmsg")
int BPF_PROG(udp_recvmsg_exit, struct sock *sk, struct msghdr *msg, size_t len, int flags, int ret)
{
    if (!(flags & MSG_PEEK))
        account(sk, ret, true);
    return 0;
}

SEC("fexit/udpv6_recvmsg")
int BPF_PROG(udpv6_recvmsg_exit, struct sock *sk, struct msghdr *msg, size_t len, int flags, int ret)
{
    if (!(flags & MSG_PEEK))
        account(sk, ret, true);
    return 0;
}
