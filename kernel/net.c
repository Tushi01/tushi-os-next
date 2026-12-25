/* M9 IPv4 stack. See net.h for the model and limits.
 *
 * Internal invariants worth knowing before touching this file:
 *  - process_frame() never waits: replies it sends (ARP, ICMP echo,
 *    TCP ACK/RST) go straight to the sender's MAC via
 *    send_ipv4_mac()/send_eth(), so the RX buffer being processed
 *    can never be overwritten by a nested receive.
 *  - Only operation context (net_dhcp/ping/dns/udp/tcp) may block in
 *    wait_event(), and only one operation runs at a time (g_busy).
 *  - A waiting operation registers a wait_ctx; process_frame()
 *    delivers matching packets into it and services everything else
 *    in the background. The active TCP connection is tracked
 *    separately (g_tcp) so its segments are delivered even while an
 *    ARP resolution is the current waiter.
 *  - Buffers are static (single-threaded): g_rx frame being
 *    processed, g_tx frame being sent, g_ip IP packet, g_l4 L4
 *    segment built by operations, g_reply_l4 segment built by
 *    process_frame() replies. No two roles share a buffer. */
#include "net.h"
#include "net_proto.h"
#include "virtio_net.h"
#include "pci.h"
#include "kernel.h"
#include "log.h"
#include "pit.h"
#include "hal.h"

#define ARP_CACHE_SIZE 8
#define ARP_CACHE_TTL_MS 120000u
#define TCP_MSS 1460u
#define TCP_IDLE_MS 2000u
#define TCP_OVERALL_MS 30000u

static virtio_net_t g_dev;
static net_info_t g_info;
static int g_present;
static int g_busy;
static uint16_t g_ip_id = 1;
static uint16_t g_icmp_seq;
static uint16_t g_eph_port;

static uint8_t g_rx[NETP_MAX_FRAME];
static uint8_t g_tx[NETP_MAX_FRAME];
static uint8_t g_ip[NETP_MTU];
static uint8_t g_l4[NETP_MTU - NETP_IPV4_HDR_LEN];
static uint8_t g_reply_l4[NETP_MTU - NETP_IPV4_HDR_LEN];
static uint8_t g_dhcp_buf[1024];
static uint8_t g_dns_buf[1024];

typedef struct {
    uint32_t ip;
    uint8_t mac[6];
    uint64_t tick;
    int valid;
} arp_entry_t;
static arp_entry_t g_arp[ARP_CACHE_SIZE];

/* ---- waiting-operation delivery ---- */
enum wait_kind { W_NONE, W_ARP, W_ICMP, W_UDP, W_TCP };
struct tcp_conn;
typedef struct {
    int kind;
    uint32_t ip;        /* expected peer; 0 = any (UDP/DHCP) */
    uint16_t port;      /* expected peer port; 0 = any */
    uint16_t local_port;
    uint16_t id, seq;   /* ICMP echo match */
    uint8_t *buf;       /* UDP payload destination */
    uint32_t cap, len;
    uint32_t src_ip;    /* filled on UDP delivery */
    uint16_t src_port;
    uint8_t mac[6];     /* filled on ARP delivery */
    struct tcp_conn *tcp;
    int done;           /* delivery/event flag, cleared by waiter */
    int error;          /* NET_ERR_* on delivery, 0 = fine */
} wait_ctx_t;
static wait_ctx_t *g_wait;

typedef struct tcp_conn {
    uint32_t peer_ip;
    uint16_t peer_port, local_port;
    uint8_t next_hop_mac[6];
    uint32_t snd_una, snd_nxt, rcv_nxt;
    uint16_t peer_window;
    uint16_t peer_mss;
    int state; /* 0 SYN_SENT, 1 ESTABLISHED, 2 CLOSE_WAIT, 3 CLOSED */
    int peer_fin;
    int reset;
    uint8_t *recv;
    uint32_t recv_cap, recv_len;
} tcp_conn_t;
static tcp_conn_t *g_tcp;

/* ---- time ---- */
static uint32_t ticks_per_sec(void)
{
    uint32_t hz = pit_hz();
    return hz ? hz : 100u;
}
static uint64_t deadline_in_ms(uint32_t ms)
{
    return pit_ticks() + ((uint64_t)ms * ticks_per_sec()) / 1000u;
}
static int past(uint64_t deadline)
{
    return (int64_t)(pit_ticks() - deadline) >= 0;
}
static uint64_t earlier(uint64_t a, uint64_t b)
{
    return (int64_t)(a - b) < 0 ? a : b;
}

static void sync_info(void)
{
    if (!g_present)
        return;
    g_info.link_up = virtio_net_link_up(&g_dev);
    g_info.rx_packets = g_dev.rx_packets;
    g_info.tx_packets = g_dev.tx_packets;
}

static int check_ready(int need_addr)
{
    if (!g_present || !virtio_net_present(&g_dev))
        return NET_ERR_NODEV;
    sync_info();
    if (need_addr && g_info.ip == 0)
        return NET_ERR_NOADDR;
    return NET_OK;
}

static uint16_t ephemeral_port(void)
{
    if (g_eph_port == 0)
        g_eph_port = (uint16_t)(49152u + (pit_ticks() & 0x3FFu));
    uint16_t p = g_eph_port;
    g_eph_port = (uint16_t)(g_eph_port + 1u);
    if (g_eph_port < 49152u)
        g_eph_port = 49152u;
    return p;
}

/* ---- ARP cache ---- */
static void cache_add(uint32_t ip, const uint8_t mac[6])
{
    if (ip == 0 || ip == 0xFFFFFFFFu || (ip >> 28) == 0xEu)
        return; /* unspecified/broadcast/multicast never cached */
    int slot = -1;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (g_arp[i].valid && g_arp[i].ip == ip) {
            slot = i;
            break;
        }
        if (!g_arp[i].valid) {
            slot = i;
            break;
        }
        if (g_arp[i].tick < oldest) {
            oldest = g_arp[i].tick;
            slot = i;
        }
    }
    g_arp[slot].ip = ip;
    memcpy(g_arp[slot].mac, mac, 6);
    g_arp[slot].tick = pit_ticks();
    g_arp[slot].valid = 1;
}
static int cache_lookup(uint32_t ip, uint8_t mac[6])
{
    uint64_t ttl = ((uint64_t)ARP_CACHE_TTL_MS * ticks_per_sec()) / 1000u;
    for (int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (g_arp[i].valid && g_arp[i].ip == ip
            && pit_ticks() - g_arp[i].tick <= ttl) {
            memcpy(mac, g_arp[i].mac, 6);
            return 1;
        }
    }
    return 0;
}
static void cache_clear(void)
{
    memset(g_arp, 0, sizeof(g_arp));
}

/* ---- transmit path ---- */
static int send_eth(const uint8_t dst[6], uint16_t type,
                    const uint8_t *payload, uint32_t len)
{
    if (len > NETP_MTU)
        return NET_ERR_INVAL;
    int hdr = netp_eth_build(g_tx, sizeof(g_tx), dst, g_info.mac, type);
    if (hdr < 0)
        return NET_ERR_INVAL;
    memcpy(g_tx + NETP_ETH_HDR_LEN, payload, len);
    int rc = virtio_net_tx(&g_dev, g_tx, NETP_ETH_HDR_LEN + len);
    return rc == VIRTIO_NET_OK ? NET_OK : NET_ERR_IO;
}
/* Send an IPv4 packet to a known next-hop MAC. Never waits: safe
 * from process_frame(). Payload must not live in g_ip/g_tx. */
static int send_ipv4_mac(uint32_t dst, const uint8_t mac[6], uint8_t proto,
                         const uint8_t *payload, uint32_t len)
{
    int total = netp_ipv4_build(g_ip, sizeof(g_ip), g_info.ip, dst, proto,
                                g_ip_id++, payload, len);
    if (total < 0)
        return NET_ERR_INVAL;
    return send_eth(mac, NETP_ETHERTYPE_IPV4, g_ip, (uint32_t)total);
}

static void process_frame(const uint8_t *frame, uint32_t len);
static int pump_once(void)
{
    int len = virtio_net_rx_poll(&g_dev, g_rx, sizeof(g_rx));
    if (len <= 0)
        return 0;
    process_frame(g_rx, (uint32_t)len);
    return 1;
}
/* Wait until ctx->done or deadline. Returns NET_OK / NET_ERR_TIMEOUT.
 * A spin cap guards against a dead PIT (ticks never advancing):
 * without it a frozen clock would hang the kernel forever. */
static int wait_event(wait_ctx_t *ctx, uint64_t deadline)
{
    wait_ctx_t *prev = g_wait;
    g_wait = ctx;
    uint64_t last_tick = pit_ticks();
    uint32_t spins = 0;
    int rc = NET_ERR_TIMEOUT;
    for (;;) {
        if (ctx->done) {
            rc = NET_OK;
            break;
        }
        if (past(deadline))
            break;
        if (!pump_once()) {
            hal_pause();
            uint64_t t = pit_ticks();
            if (t != last_tick) {
                last_tick = t;
                spins = 0;
            } else if (++spins > 20000000u) {
                break; /* timer dead: fail bounded, never hang */
            }
        }
    }
    g_wait = prev;
    return rc;
}

/* Resolve an on-link address to a MAC, waiting (bounded by
 * deadline) and retransmitting the request every ~250 ms.
 * Operation context only. */
static int arp_resolve(uint32_t ip, uint8_t mac[6], uint64_t deadline)
{
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    static const uint8_t zero[6] = { 0, 0, 0, 0, 0, 0 };
    if (ip == 0xFFFFFFFFu) {
        memcpy(mac, bcast, 6);
        return NET_OK;
    }
    if (cache_lookup(ip, mac))
        return NET_OK;
    uint8_t req[NETP_ARP_LEN];
    if (netp_arp_build(req, sizeof(req), NETP_ARP_REQUEST, g_info.mac,
                       g_info.ip, zero, ip) < 0)
        return NET_ERR_INVAL;
    while (!past(deadline)) {
        int rc = send_eth(bcast, NETP_ETHERTYPE_ARP, req, sizeof(req));
        if (rc != NET_OK)
            return rc;
        wait_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.kind = W_ARP;
        ctx.ip = ip;
        if (wait_event(&ctx, earlier(deadline, deadline_in_ms(250)))
                == NET_OK) {
            memcpy(mac, ctx.mac, 6);
            return NET_OK;
        }
        if (cache_lookup(ip, mac)) /* learned from a request, say */
            return NET_OK;
    }
    return NET_ERR_TIMEOUT;
}

static uint32_t next_hop(uint32_t dst)
{
    if (g_info.netmask && (dst & g_info.netmask) == (g_info.ip & g_info.netmask))
        return dst;
    if (g_info.gateway)
        return g_info.gateway;
    return dst;
}
/* Send IPv4, resolving ARP first if needed. Operation context only
 * (arp_resolve waits). arp_deadline bounds that resolution. */
static int send_ipv4(uint32_t dst, uint8_t proto, const uint8_t *payload,
                     uint32_t len, uint64_t arp_deadline)
{
    uint8_t mac[6];
    int rc = arp_resolve(next_hop(dst), mac, arp_deadline);
    if (rc != NET_OK)
        return rc;
    return send_ipv4_mac(dst, mac, proto, payload, len);
}

/* ---- TCP segment handling (called from process_frame) ---- */
static int seq_gt(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }
static int seq_leq(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }
static int seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }

static int tcp_send_segment(tcp_conn_t *c, uint8_t flags, uint32_t seq,
                            const uint8_t *payload, uint32_t len)
{
    uint32_t window = c->recv_cap > c->recv_len
                    ? c->recv_cap - c->recv_len : 0;
    if (window > 0xFFFFu)
        window = 0xFFFFu;
    int total = netp_tcp_build(g_l4, sizeof(g_l4), g_info.ip, c->peer_ip,
                               c->local_port, c->peer_port, seq,
                               (flags & NETP_TCP_ACK) ? c->rcv_nxt : 0,
                               flags, (uint16_t)window,
                               (flags & NETP_TCP_SYN) ? TCP_MSS : 0,
                               payload, len);
    if (total < 0)
        return NET_ERR_INVAL;
    return send_ipv4_mac(c->peer_ip, c->next_hop_mac, NETP_IP_PROTO_TCP,
                         g_l4, (uint32_t)total);
}
static void tcp_event(tcp_conn_t *c)
{
    if (g_wait && g_wait->kind == W_TCP && g_wait->tcp == c)
        g_wait->done = 1;
}
static void tcp_on_segment(tcp_conn_t *c, const uint8_t src_mac[6],
                           const netp_tcp_t *seg, const uint8_t *payload)
{
    memcpy(c->next_hop_mac, src_mac, 6); /* freshest next-hop MAC */
    if (seg->flags & NETP_TCP_RST) {
        int acceptable = (c->state == 0)
            ? ((seg->flags & NETP_TCP_ACK) && seg->ack == c->snd_nxt)
            : (seg->seq == c->rcv_nxt);
        if (acceptable) {
            c->reset = 1;
            c->state = 3;
            tcp_event(c);
        }
        return;
    }
    if (c->state == 0) { /* SYN_SENT */
        if ((seg->flags & (NETP_TCP_SYN | NETP_TCP_ACK))
                == (NETP_TCP_SYN | NETP_TCP_ACK)
            && seg->ack == c->snd_nxt) {
            c->rcv_nxt = seg->seq + 1u;
            c->snd_una = seg->ack;
            c->peer_window = seg->window;
            c->peer_mss = seg->mss ? seg->mss : 536u;
            c->state = 1;
            (void)tcp_send_segment(c, NETP_TCP_ACK, c->snd_nxt, NULL, 0);
            tcp_event(c);
        }
        return; /* anything else in SYN_SENT is dropped */
    }
    if (c->state != 1 && c->state != 2)
        return;
    if (seg->flags & NETP_TCP_SYN) {
        /* Retransmitted SYN-ACK (our ACK was lost): re-ACK. */
        if (seg->seq + 1u == c->rcv_nxt)
            (void)tcp_send_segment(c, NETP_TCP_ACK, c->snd_nxt, NULL, 0);
        return;
    }
    c->peer_window = seg->window;
    if ((seg->flags & NETP_TCP_ACK) && seq_gt(seg->ack, c->snd_una)
        && seq_leq(seg->ack, c->snd_nxt)) {
        c->snd_una = seg->ack;
        tcp_event(c);
    }
    /* Data: in-order only, with overlap trim for retransmits. A gap
     * is dropped with a duplicate ACK; the peer retransmits. There
     * is no out-of-order reassembly buffer. */
    if (seg->payload_len > 0 && c->state == 1) {
        uint32_t seq = seg->seq;
        const uint8_t *data = payload;
        uint32_t dlen = seg->payload_len;
        if (seq_lt(seq, c->rcv_nxt)) {
            uint32_t overlap = c->rcv_nxt - seq;
            if (overlap >= dlen) {
                dlen = 0; /* fully old retransmit */
            } else {
                seq += overlap;
                data += overlap;
                dlen -= overlap;
            }
        }
        if (dlen > 0 && seq == c->rcv_nxt) {
            uint32_t room = c->recv_cap > c->recv_len
                          ? c->recv_cap - c->recv_len : 0;
            uint32_t n = dlen < room ? dlen : room;
            if (n > 0) {
                memcpy(c->recv + c->recv_len, data, n);
                c->recv_len += n;
                c->rcv_nxt += n; /* uncopied tail stays unacked */
                tcp_event(c);
            }
        }
        /* ACK what we have (also the duplicate ACK for gaps/old). */
        (void)tcp_send_segment(c, NETP_TCP_ACK, c->snd_nxt, NULL, 0);
    }
    if (seg->flags & NETP_TCP_FIN) {
        uint32_t fin_seq = seg->seq + seg->payload_len;
        if (fin_seq == c->rcv_nxt && !c->peer_fin) {
            c->rcv_nxt += 1u;
            c->peer_fin = 1;
            if (c->state == 1)
                c->state = 2;
            tcp_event(c);
        }
        if (seq_leq(fin_seq, c->rcv_nxt))
            (void)tcp_send_segment(c, NETP_TCP_ACK, c->snd_nxt, NULL, 0);
    }
}

/* ---- receive dispatch ---- */
static void process_frame(const uint8_t *frame, uint32_t len)
{
    netp_eth_t eth;
    if (netp_eth_parse(frame, len, &eth) != 0)
        return;
    if (!netp_mac_eq(eth.dst, g_info.mac)
        && !netp_mac_is_broadcast(eth.dst))
        return; /* not for us (multicast etc.) */
    const uint8_t *body = frame + NETP_ETH_HDR_LEN;
    uint32_t body_len = len - NETP_ETH_HDR_LEN;

    if (eth.type == NETP_ETHERTYPE_ARP) {
        netp_arp_t arp;
        if (netp_arp_parse(body, body_len, &arp) != 0)
            return;
        /* Only learn from ARP that is coherent (sha == Ethernet
         * source) and either solicited (reply we are waiting for)
         * or addressed to us: unsolicited poisoning is ignored
         * (review M9/M10). */
        if (arp.spa != 0 && netp_mac_eq(arp.sha, eth.src) &&
            ((arp.op == NETP_ARP_REPLY && g_wait &&
              g_wait->kind == W_ARP && arp.spa == g_wait->ip) ||
             (arp.op == NETP_ARP_REQUEST && arp.tpa == g_info.ip)))
            cache_add(arp.spa, arp.sha);
        if (arp.op == NETP_ARP_REQUEST && g_info.ip != 0
            && arp.tpa == g_info.ip) {
            uint8_t reply[NETP_ARP_LEN];
            if (netp_arp_build(reply, sizeof(reply), NETP_ARP_REPLY,
                               g_info.mac, g_info.ip, arp.sha, arp.spa) > 0)
                (void)send_eth(eth.src, NETP_ETHERTYPE_ARP, reply,
                               sizeof(reply));
        }
        if (g_wait && g_wait->kind == W_ARP && arp.op == NETP_ARP_REPLY
            && arp.spa == g_wait->ip) {
            memcpy(g_wait->mac, arp.sha, 6);
            g_wait->done = 1;
        }
        return;
    }
    if (eth.type != NETP_ETHERTYPE_IPV4)
        return;
    netp_ipv4_t ip;
    if (netp_ipv4_parse(body, body_len, &ip) != 0)
        return; /* malformed or fragment: drop */
    if (g_info.ip != 0) {
        if (ip.dst != g_info.ip && ip.dst != 0xFFFFFFFFu)
            return;
        /* Do not learn MACs from IPv4 senders: trivially spoofable
         * (review M9/M10). ARP resolution is the only source. */
    } else if (ip.proto != NETP_IP_PROTO_UDP) {
        return; /* before DHCP only DHCP (UDP) is meaningful; the
                   destination may be our offered address */
    }
    const uint8_t *payload = body + ip.payload_off;
    uint32_t plen = ip.payload_len;

    if (ip.proto == NETP_IP_PROTO_ICMP) {
        netp_icmp_t icmp;
        if (netp_icmp_parse(payload, plen, &icmp) != 0)
            return;
        if (icmp.type == NETP_ICMP_ECHO_REQUEST && icmp.code == 0
            && ip.dst == g_info.ip && g_info.ip != 0) {
            int total = netp_icmp_echo_build(
                g_reply_l4, sizeof(g_reply_l4), NETP_ICMP_ECHO_REPLY,
                icmp.id, icmp.seq, payload + icmp.payload_off,
                icmp.payload_len);
            if (total > 0)
                (void)send_ipv4_mac(ip.src, eth.src, NETP_IP_PROTO_ICMP,
                                    g_reply_l4, (uint32_t)total);
        } else if (icmp.type == NETP_ICMP_ECHO_REPLY && g_wait
                   && g_wait->kind == W_ICMP && ip.src == g_wait->ip
                   && icmp.id == g_wait->id && icmp.seq == g_wait->seq) {
            g_wait->done = 1;
        }
        return;
    }
    if (ip.proto == NETP_IP_PROTO_UDP) {
        netp_udp_t udp;
        if (netp_udp_parse(payload, plen, ip.src, ip.dst, &udp) != 0)
            return;
        if (g_wait && g_wait->kind == W_UDP
            && udp.dst_port == g_wait->local_port
            && (g_wait->ip == 0 || ip.src == g_wait->ip)
            && (g_wait->port == 0 || udp.src_port == g_wait->port)) {
            if (udp.payload_len > g_wait->cap) {
                g_wait->error = NET_ERR_PROTO; /* never truncate */
            } else {
                memcpy(g_wait->buf, payload + udp.payload_off,
                       udp.payload_len);
                g_wait->len = udp.payload_len;
                g_wait->error = NET_OK;
            }
            g_wait->src_ip = ip.src;
            g_wait->src_port = udp.src_port;
            g_wait->done = 1;
        }
        return;
    }
    if (ip.proto == NETP_IP_PROTO_TCP) {
        netp_tcp_t seg;
        if (netp_tcp_parse(payload, plen, ip.src, ip.dst, &seg) != 0)
            return;
        if (g_tcp && ip.src == g_tcp->peer_ip
            && seg.src_port == g_tcp->peer_port
            && seg.dst_port == g_tcp->local_port) {
            tcp_on_segment(g_tcp, eth.src, &seg,
                           payload + seg.payload_off);
        } else if (g_info.ip != 0 && ip.dst == g_info.ip
                   && !(seg.flags & NETP_TCP_RST)) {
            /* Closed port: RST per RFC 793. */
            uint8_t flags;
            uint32_t seq, ack;
            if (seg.flags & NETP_TCP_ACK) {
                flags = NETP_TCP_RST;
                seq = seg.ack;
                ack = 0;
            } else {
                flags = NETP_TCP_RST | NETP_TCP_ACK;
                seq = 0;
                ack = seg.seq + seg.payload_len
                    + ((seg.flags & (NETP_TCP_SYN | NETP_TCP_FIN)) ? 1u : 0u);
            }
            int total = netp_tcp_build(g_reply_l4, sizeof(g_reply_l4),
                                       g_info.ip, ip.src, seg.dst_port,
                                       seg.src_port, seq, ack, flags, 0, 0,
                                       NULL, 0);
            if (total > 0)
                (void)send_ipv4_mac(ip.src, eth.src, NETP_IP_PROTO_TCP,
                                    g_reply_l4, (uint32_t)total);
        }
        return;
    }
    /* other protocols: drop */
}

/* ---- public API ---- */
static uint64_t alloc_cb(uint32_t n, void *ctx)
{
    (void)ctx;
    return frames_alloc_contiguous(n);
}
static void *p2v_cb(uint64_t pa, void *ctx)
{
    (void)ctx;
    return phys_ptr(pa);
}

int net_init(void)
{
    if (g_present && virtio_net_present(&g_dev)) {
        sync_info();
        return NET_OK;
    }
    if (g_busy)
        return NET_ERR_IO;
    static pci_device_t devs[32];
    int n = pci_scan(devs, 32);
    if (n < 0)
        return NET_ERR_IO;
    const pci_device_t *nic = NULL;
    int saw_modern = 0;
    for (int i = 0; i < n; i++) {
        if (devs[i].vendor != VIRTIO_NET_VENDOR_ID)
            continue;
        if (devs[i].device == VIRTIO_NET_DEVICE_ID && !nic)
            nic = &devs[i]; /* first NIC wins: deterministic */
        if (devs[i].device == VIRTIO_NET_DEVICE_ID_MODERN)
            saw_modern = 1;
    }
    if (!nic) {
        klog(LOG_WARN, "net", saw_modern
             ? "only modern virtio-net present, legacy required; degraded"
             : "no virtio-net device; degraded");
        g_present = 0;
        return NET_ERR_NODEV;
    }
    memset(&g_info, 0, sizeof(g_info));
    int rc = virtio_net_init(&g_dev, nic, alloc_cb, p2v_cb, NULL);
    if (rc != VIRTIO_NET_OK) {
        klog(LOG_ERROR, "net", "virtio-net init failed rc=%d", (int64_t)rc);
        g_present = 0;
        return NET_ERR_IO;
    }
    g_present = 1;
    virtio_net_mac(&g_dev, g_info.mac);
    cache_clear();
    sync_info();
    klog(LOG_INFO, "net", "virtio-net mac=%x:%x:%x:%x:%x:%x link=%u",
         (uint64_t)g_info.mac[0], (uint64_t)g_info.mac[1],
         (uint64_t)g_info.mac[2], (uint64_t)g_info.mac[3],
         (uint64_t)g_info.mac[4], (uint64_t)g_info.mac[5],
         (uint64_t)g_info.link_up);
    return NET_OK;
}

int net_dhcp(void)
{
    int rc = check_ready(0);
    if (rc != NET_OK)
        return rc;
    if (g_busy)
        return NET_ERR_IO;
    g_busy = 1;
    rc = NET_ERR_TIMEOUT;

    uint32_t xid = (uint32_t)pit_ticks() * 2654435761u
                 ^ ((uint32_t)g_info.mac[3] << 16)
                 ^ ((uint32_t)g_info.mac[4] << 8) ^ g_info.mac[5];
    if (xid == 0)
        xid = 0x54555348u; /* "TUSH" */

    for (int cycle = 0; cycle < 2 && rc != NET_OK; cycle++) {
        netp_dhcp_t offer;
        int have_offer = 0;
        uint32_t offer_src = 0;
        for (int attempt = 0; attempt < 3 && !have_offer; attempt++) {
            uint8_t msg[NETP_DHCP_MIN_LEN];
            int mlen = netp_dhcp_build(msg, sizeof(msg), NETP_DHCP_DISCOVER,
                                       xid, g_info.mac, 0, 0);
            int ulen = mlen > 0
                ? netp_udp_build(g_l4, sizeof(g_l4), 0, 0xFFFFFFFFu,
                                 68, 67, msg, (uint32_t)mlen) : -1;
            if (ulen < 0
                || send_ipv4(0xFFFFFFFFu, NETP_IP_PROTO_UDP, g_l4,
                             (uint32_t)ulen, deadline_in_ms(100)) != NET_OK) {
                rc = NET_ERR_IO;
                goto out;
            }
            uint64_t deadline = deadline_in_ms(1500);
            while (!past(deadline) && !have_offer) {
                wait_ctx_t ctx;
                memset(&ctx, 0, sizeof(ctx));
                ctx.kind = W_UDP;
                ctx.port = 67;
                ctx.local_port = 68;
                ctx.buf = g_dhcp_buf;
                ctx.cap = sizeof(g_dhcp_buf);
                if (wait_event(&ctx, deadline) != NET_OK)
                    break;
                if (ctx.error != NET_OK)
                    continue;
                netp_dhcp_t parsed;
                if (netp_dhcp_parse(g_dhcp_buf, ctx.len, &parsed) != 0)
                    continue;
                if (parsed.xid != xid
                    || !netp_mac_eq(parsed.chaddr, g_info.mac))
                    continue; /* someone else's lease */
                if (parsed.msg_type == NETP_DHCP_OFFER
                    && parsed.yiaddr != 0) {
                    offer = parsed;
                    offer_src = ctx.src_ip;
                    have_offer = 1;
                }
            }
        }
        if (!have_offer)
            continue; /* next cycle, then timeout */
        uint32_t server = offer.server_id ? offer.server_id : offer_src;
        for (int attempt = 0; attempt < 3; attempt++) {
            uint8_t msg[NETP_DHCP_MIN_LEN];
            int mlen = netp_dhcp_build(msg, sizeof(msg), NETP_DHCP_REQUEST,
                                       xid, g_info.mac, offer.yiaddr,
                                       server);
            int ulen = mlen > 0
                ? netp_udp_build(g_l4, sizeof(g_l4), 0, 0xFFFFFFFFu,
                                 68, 67, msg, (uint32_t)mlen) : -1;
            if (ulen < 0
                || send_ipv4(0xFFFFFFFFu, NETP_IP_PROTO_UDP, g_l4,
                             (uint32_t)ulen, deadline_in_ms(100)) != NET_OK) {
                rc = NET_ERR_IO;
                goto out;
            }
            uint64_t deadline = deadline_in_ms(1500);
            int nak = 0;
            while (!past(deadline)) {
                wait_ctx_t ctx;
                memset(&ctx, 0, sizeof(ctx));
                ctx.kind = W_UDP;
                ctx.port = 67;
                ctx.local_port = 68;
                ctx.buf = g_dhcp_buf;
                ctx.cap = sizeof(g_dhcp_buf);
                if (wait_event(&ctx, deadline) != NET_OK)
                    break;
                if (ctx.error != NET_OK)
                    continue;
                netp_dhcp_t parsed;
                if (netp_dhcp_parse(g_dhcp_buf, ctx.len, &parsed) != 0)
                    continue;
                if (parsed.xid != xid
                    || !netp_mac_eq(parsed.chaddr, g_info.mac))
                    continue;
                if (parsed.msg_type == NETP_DHCP_NAK) {
                    nak = 1;
                    rc = NET_ERR_PROTO;
                    break;
                }
                if (parsed.msg_type == NETP_DHCP_ACK
                    && parsed.yiaddr != 0) {
                    g_info.ip = parsed.yiaddr;
                    g_info.netmask = parsed.subnet ? parsed.subnet
                                                   : 0xFFFFFF00u;
                    g_info.gateway = parsed.gateway;
                    g_info.dns = parsed.dns;
                    cache_clear();
                    rc = NET_OK;
                    break;
                }
            }
            if (rc == NET_OK || nak)
                break;
        }
    }
    if (rc == NET_OK) {
        char ip[16], gw[16], dns[16];
        netp_format_ipv4(g_info.ip, ip, sizeof(ip));
        netp_format_ipv4(g_info.gateway, gw, sizeof(gw));
        netp_format_ipv4(g_info.dns, dns, sizeof(dns));
        klog(LOG_INFO, "net", "dhcp ip=%s gw=%s dns=%s", ip, gw, dns);
        /* Gratuitous ARP announcement (request form, spa == tpa). */
        static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
        uint8_t ann[NETP_ARP_LEN];
        if (netp_arp_build(ann, sizeof(ann), NETP_ARP_REQUEST, g_info.mac,
                           g_info.ip, bcast, g_info.ip) > 0)
            (void)send_eth(bcast, NETP_ETHERTYPE_ARP, ann, sizeof(ann));
    } else {
        klog(LOG_WARN, "net", "dhcp failed rc=%d; no address", (int64_t)rc);
    }
out:
    sync_info();
    g_busy = 0;
    return rc;
}

int net_ping(uint32_t ip, uint32_t timeout_ticks)
{
    if (ip == 0 || ip == 0xFFFFFFFFu)
        return NET_ERR_INVAL;
    int rc = check_ready(1);
    if (rc != NET_OK)
        return rc;
    if (g_busy)
        return NET_ERR_IO;
    if (timeout_ticks == 0)
        timeout_ticks = 2u * ticks_per_sec();
    g_busy = 1;
    uint64_t start = pit_ticks();
    uint64_t deadline = start + timeout_ticks;
    uint16_t id = (uint16_t)(pit_ticks() ^ 0x5455u);
    uint16_t seq = ++g_icmp_seq;
    uint8_t payload[32];
    for (uint32_t i = 0; i < sizeof(payload); i++)
        payload[i] = (uint8_t)(0xA0u + i);
    rc = NET_ERR_TIMEOUT;
    for (int attempt = 0; attempt < 2 && !past(deadline); attempt++) {
        uint8_t msg[8 + sizeof(payload)];
        int mlen = netp_icmp_echo_build(msg, sizeof(msg),
                                        NETP_ICMP_ECHO_REQUEST, id, seq,
                                        payload, sizeof(payload));
        if (mlen < 0) {
            rc = NET_ERR_INVAL;
            break;
        }
        rc = send_ipv4(ip, NETP_IP_PROTO_ICMP, msg, (uint32_t)mlen,
                       deadline);
        if (rc != NET_OK)
            break; /* ARP timeout / IO: counts against the deadline */
        wait_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.kind = W_ICMP;
        ctx.ip = ip;
        ctx.id = id;
        ctx.seq = seq;
        uint64_t sub = attempt == 0 ? start + timeout_ticks / 2u : deadline;
        if (wait_event(&ctx, earlier(sub, deadline)) == NET_OK) {
            rc = NET_OK;
            break;
        }
        rc = NET_ERR_TIMEOUT; /* resend once at half-time */
    }
    g_busy = 0;
    return rc;
}

int net_dns(const char *name, uint32_t *ip_out)
{
    if (!name || !ip_out)
        return NET_ERR_INVAL;
    int ok = 0;
    uint32_t literal = netp_parse_ipv4(name, &ok);
    if (ok) {
        *ip_out = literal;
        return NET_OK;
    }
    if (g_info.dns == 0)
        return NET_ERR_NOADDR;
    return net_dns_at(name, g_info.dns, 53, ip_out);
}

int net_dns_at(const char *name, uint32_t server_ip, uint16_t server_port,
               uint32_t *ip_out)
{
    if (!name || !ip_out)
        return NET_ERR_INVAL;
    int ok = 0;
    uint32_t literal = netp_parse_ipv4(name, &ok);
    if (ok) {
        *ip_out = literal;
        return NET_OK;
    }
    if (server_ip == 0 || server_port == 0)
        return NET_ERR_INVAL;
    uint16_t id = (uint16_t)(pit_ticks() ^ 0x444Eu);
    uint8_t query[512];
    int qlen = netp_dns_build_query(query, sizeof(query), id, name);
    if (qlen < 0)
        return NET_ERR_INVAL;
    int rc = check_ready(1);
    if (rc != NET_OK)
        return rc;
    if (g_busy)
        return NET_ERR_IO;
    g_busy = 1;
    uint16_t local = ephemeral_port();
    rc = NET_ERR_TIMEOUT;
    for (int attempt = 0; attempt < 3 && rc == NET_ERR_TIMEOUT; attempt++) {
        int ulen = netp_udp_build(g_l4, sizeof(g_l4), g_info.ip, server_ip,
                                  local, server_port, query, (uint32_t)qlen);
        if (ulen < 0
            || send_ipv4(server_ip, NETP_IP_PROTO_UDP, g_l4,
                         (uint32_t)ulen, deadline_in_ms(2000)) != NET_OK) {
            rc = NET_ERR_IO;
            break;
        }
        uint64_t deadline = deadline_in_ms(1500);
        while (!past(deadline)) {
            wait_ctx_t ctx;
            memset(&ctx, 0, sizeof(ctx));
            ctx.kind = W_UDP;
            ctx.ip = server_ip;
            ctx.port = server_port;
            ctx.local_port = local;
            ctx.buf = g_dns_buf;
            ctx.cap = sizeof(g_dns_buf);
            if (wait_event(&ctx, deadline) != NET_OK)
                break;
            if (ctx.error != NET_OK)
                continue;
            int prc = netp_dns_parse_response(g_dns_buf, ctx.len, id,
                                              ip_out);
            if (prc == 0) {
                rc = NET_OK;
                break;
            }
            if (prc == -2) { /* NXDOMAIN etc.: retrying won't help */
                rc = NET_ERR_PROTO;
                break;
            }
            /* malformed/wrong id: keep waiting until deadline */
        }
    }
    g_busy = 0;
    return rc;
}

int net_udp_exchange(uint32_t ip, uint16_t port,
                     const uint8_t *send, uint32_t send_len,
                     uint8_t *recv, uint32_t recv_cap, uint32_t *recv_len,
                     uint32_t timeout_ticks)
{
    if (!recv_len || (send_len && !send) || (recv_cap && !recv)
        || ip == 0 || port == 0
        || send_len > NETP_MTU - NETP_IPV4_HDR_LEN - NETP_UDP_HDR_LEN)
        return NET_ERR_INVAL;
    *recv_len = 0;
    int rc = check_ready(1);
    if (rc != NET_OK)
        return rc;
    if (g_busy)
        return NET_ERR_IO;
    if (timeout_ticks == 0)
        timeout_ticks = 2u * ticks_per_sec();
    g_busy = 1;
    uint16_t local = ephemeral_port();
    uint64_t deadline = pit_ticks() + timeout_ticks;
    rc = NET_ERR_TIMEOUT;
    for (int attempt = 0; attempt < 3 && !past(deadline); attempt++) {
        int ulen = netp_udp_build(g_l4, sizeof(g_l4), g_info.ip, ip,
                                  local, port, send, send_len);
        if (ulen < 0) {
            rc = NET_ERR_INVAL;
            break;
        }
        rc = send_ipv4(ip, NETP_IP_PROTO_UDP, g_l4, (uint32_t)ulen,
                       deadline);
        if (rc != NET_OK)
            break;
        wait_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.kind = W_UDP;
        ctx.ip = ip;
        ctx.port = port;
        ctx.local_port = local;
        ctx.buf = recv;
        ctx.cap = recv_cap;
        uint64_t remain = deadline - pit_ticks();
        uint64_t sub = pit_ticks() + remain / (uint64_t)(3 - attempt);
        if (wait_event(&ctx, earlier(sub, deadline)) == NET_OK) {
            if (ctx.error == NET_OK)
                *recv_len = ctx.len;
            rc = ctx.error;
            break;
        }
        rc = NET_ERR_TIMEOUT;
    }
    g_busy = 0;
    return rc;
}

int net_tcp_exchange(uint32_t ip, uint16_t port,
                     const uint8_t *send, uint32_t send_len,
                     uint8_t *recv, uint32_t recv_cap, uint32_t *recv_len)
{
    if (!recv_len || (send_len && !send) || (recv_cap && !recv)
        || ip == 0 || ip == 0xFFFFFFFFu || port == 0)
        return NET_ERR_INVAL;
    *recv_len = 0;
    int rc = check_ready(1);
    if (rc != NET_OK)
        return rc;
    if (g_busy || g_tcp)
        return NET_ERR_IO;
    g_busy = 1;
    uint64_t overall = deadline_in_ms(TCP_OVERALL_MS);

    tcp_conn_t conn;
    memset(&conn, 0, sizeof(conn));
    conn.peer_ip = ip;
    conn.peer_port = port;
    conn.local_port = ephemeral_port();
    conn.recv = recv;
    conn.recv_cap = recv_cap;
    conn.peer_mss = 536;
    /* Resolve the next hop up front: after this, every segment
     * (including ACKs sent from process_frame) goes direct-MAC and
     * nothing in the connection ever waits for ARP. */
    rc = arp_resolve(next_hop(ip), conn.next_hop_mac, deadline_in_ms(2000));
    if (rc != NET_OK)
        goto out;

    uint32_t isn = (uint32_t)pit_ticks() * 2654435761u
                 ^ ((uint32_t)conn.local_port << 16)
                 ^ ((uint32_t)g_info.mac[4] << 8) ^ g_info.mac[5];
    conn.snd_una = isn;
    conn.snd_nxt = isn;
    conn.state = 0;
    g_tcp = &conn;

    /* Connect: SYN with bounded retransmits. */
    rc = NET_ERR_TIMEOUT;
    for (int attempt = 0; attempt < 4 && conn.state == 0 && !conn.reset;
         attempt++) {
        if (tcp_send_segment(&conn, NETP_TCP_SYN, isn, NULL, 0) != NET_OK) {
            rc = NET_ERR_IO;
            goto close_out;
        }
        conn.snd_nxt = isn + 1u;
        wait_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.kind = W_TCP;
        ctx.tcp = &conn;
        (void)wait_event(&ctx, earlier(deadline_in_ms(1000), overall));
    }
    if (conn.reset) {
        rc = NET_ERR_RESET;
        goto close_out;
    }
    if (conn.state == 0) {
        rc = NET_ERR_TIMEOUT;
        goto close_out;
    }

    /* Send: stop-and-wait per segment, bounded retransmits. Data
     * arriving meanwhile is buffered by tcp_on_segment. */
    rc = NET_OK;
    uint32_t offset = 0;
    while (offset < send_len && !conn.reset && !past(overall)) {
        uint32_t chunk = send_len - offset;
        uint32_t mss = conn.peer_mss < TCP_MSS ? conn.peer_mss : TCP_MSS;
        if (chunk > mss)
            chunk = mss;
        if (conn.peer_window == 0) {
            /* Wait for a window update, bounded. Data events may
             * wake us early; keep waiting until the deadline. */
            uint64_t wdeadline = earlier(deadline_in_ms(2000), overall);
            while (conn.peer_window == 0 && !conn.reset
                   && !past(wdeadline)) {
                wait_ctx_t ctx;
                memset(&ctx, 0, sizeof(ctx));
                ctx.kind = W_TCP;
                ctx.tcp = &conn;
                if (wait_event(&ctx, wdeadline) != NET_OK)
                    break;
            }
            if (conn.peer_window == 0 && !conn.reset) {
                rc = NET_ERR_TIMEOUT;
                break;
            }
            continue;
        }
        if (chunk > conn.peer_window)
            chunk = conn.peer_window;
        uint32_t seq = conn.snd_nxt;
        int acked = 0;
        for (int attempt = 0; attempt < 4 && !conn.reset && !acked;
             attempt++) {
            if (tcp_send_segment(&conn, NETP_TCP_PSH | NETP_TCP_ACK, seq,
                                 send + offset, chunk) != NET_OK) {
                rc = NET_ERR_IO;
                break;
            }
            conn.snd_nxt = seq + chunk;
            /* Wait for this chunk's ACK until the attempt deadline;
             * incoming-data events wake us but do not consume the
             * retransmit attempt. */
            uint64_t adeadline = earlier(deadline_in_ms(1000), overall);
            while (!seq_leq(seq + chunk, conn.snd_una) && !conn.reset
                   && !past(adeadline)) {
                wait_ctx_t ctx;
                memset(&ctx, 0, sizeof(ctx));
                ctx.kind = W_TCP;
                ctx.tcp = &conn;
                if (wait_event(&ctx, adeadline) != NET_OK)
                    break;
            }
            acked = seq_leq(seq + chunk, conn.snd_una);
        }
        if (rc != NET_OK)
            break;
        if (!acked) {
            rc = conn.reset ? NET_ERR_RESET : NET_ERR_TIMEOUT;
            break;
        }
        offset += chunk;
    }
    if (conn.reset)
        rc = NET_ERR_RESET;

    /* Receive until FIN, full buffer, or idle timeout. */
    if (rc == NET_OK && !conn.peer_fin && conn.recv_len < recv_cap) {
        uint64_t last_progress = pit_ticks();
        uint32_t last_len = conn.recv_len;
        uint64_t idle = ((uint64_t)TCP_IDLE_MS * ticks_per_sec()) / 1000u;
        while (!conn.peer_fin && !conn.reset
               && conn.recv_len < recv_cap && !past(overall)) {
            if (pit_ticks() - last_progress >= idle)
                break;
            wait_ctx_t ctx;
            memset(&ctx, 0, sizeof(ctx));
            ctx.kind = W_TCP;
            ctx.tcp = &conn;
            (void)wait_event(&ctx,
                             earlier(last_progress + idle, overall));
            if (conn.recv_len > last_len) {
                last_len = conn.recv_len;
                last_progress = pit_ticks();
            }
        }
        if (conn.reset)
            rc = NET_ERR_RESET;
        else if (conn.recv_len == 0 && !conn.peer_fin)
            rc = NET_ERR_TIMEOUT; /* connected, but peer said nothing */
    }

close_out:
    if (g_tcp == &conn && !conn.reset && conn.state != 0) {
        /* Orderly close: FIN, bounded wait for its ACK / peer FIN.
         * The result of the exchange is already decided; close
         * trouble does not change it. */
        uint32_t fin_seq = conn.snd_nxt;
        if (tcp_send_segment(&conn, NETP_TCP_FIN | NETP_TCP_ACK, fin_seq,
                             NULL, 0) == NET_OK) {
            conn.snd_nxt = fin_seq + 1u;
            uint64_t deadline = deadline_in_ms(500);
            while (!past(deadline) && !conn.reset
                   && !(seq_gt(conn.snd_una, fin_seq) && conn.peer_fin)) {
                wait_ctx_t ctx;
                memset(&ctx, 0, sizeof(ctx));
                ctx.kind = W_TCP;
                ctx.tcp = &conn;
                if (wait_event(&ctx, deadline) != NET_OK)
                    break;
            }
        }
    }
    *recv_len = conn.recv_len;
    g_tcp = NULL;
out:
    sync_info();
    g_busy = 0;
    return rc;
}

void net_poll(void)
{
    if (g_busy || !g_present)
        return;
    g_busy = 1;
    for (int i = 0; i < 16; i++) {
        if (!pump_once())
            break;
    }
    sync_info();
    g_busy = 0;
}

const net_info_t *net_info(void)
{
    sync_info();
    return &g_info;
}

uint32_t net_parse_ipv4(const char *s, int *ok)
{
    return netp_parse_ipv4(s, ok);
}
