/* M9 networking: our own polling IPv4 stack over the legacy
 * virtio-net driver (drivers/virtio_net.h). Ethernet, ARP, IPv4,
 * ICMP echo, UDP, DHCP client, DNS A queries and a basic TCP
 * client. Wire-format work lives in kernel/net_proto.h (pure,
 * host-tested); this module owns state, timers and the device.
 *
 * Model: single-threaded and synchronous. There is no RX interrupt
 * and no background thread: frames are only received while a call
 * below is waiting for a reply, or when net_poll()/net_service()
 * is invoked (the intended hooks are init/selftest, the socket
 * layer's blocking/poll loops, and the idle loop). Calls must be
 * serialised by the caller and never made from interrupt context.
 * While any call waits, unrelated traffic is still serviced: ARP
 * requests for our address and ICMP echo requests get replies,
 * the ARP cache is updated, persistent TCP/UDP endpoints below
 * receive their traffic, and stray TCP segments get a RST.
 *
 * M17 persistent endpoints: up to NET_TCP_MAX_CONN client TCP
 * connections and NET_UDP_MAX_EP UDP endpoints live in tables
 * here and back the Linux AF_INET sockets (kernel/ipc_sock.c).
 * They are nonblocking state machines: the socket layer drives
 * them with net_service() from its poll/blocking loops, so a
 * connection only progresses while some task is in a socket call
 * or the idle loop polls. TCP send is stop-and-wait (one segment
 * in flight, retransmitted with backoff); receive is an 8 KiB
 * ring with in-order delivery only (a gap draws a duplicate ACK
 * and the peer retransmits; no SACK/reassembly). There is still
 * no TCP listen, no IPv6, no IP fragmentation/reassembly.
 *
 * Addressing: all IPv4 values are uint32_t in HOST byte order
 * (10.0.2.15 == 0x0A00020Fu). QEMU user networking (slirp) hands
 * out 10.0.2.15/24, gateway/host 10.0.2.2, DNS 10.0.2.3 via DHCP.
 *
 * Timeouts: every wait is bounded in PIT ticks (pit_ticks/pit_hz).
 * No call panics or hangs when the device is absent or the network
 * is silent; it returns a negative NET_ERR_* and the system runs
 * degraded. IP fragmentation is not reassembled: fragments are
 * dropped. There is no TCP listen, no IPv6, no routing beyond
 * "on-link or via the DHCP gateway". */
#ifndef TUSHI_KERNEL_NET_H
#define TUSHI_KERNEL_NET_H

#include <stdint.h>

#define NET_OK           0
#define NET_ERR_INVAL    (-1) /* bad argument */
#define NET_ERR_NODEV    (-2) /* no (usable) virtio-net device */
#define NET_ERR_TIMEOUT  (-3) /* bounded wait expired */
#define NET_ERR_IO       (-4) /* driver/device error */
#define NET_ERR_PROTO    (-5) /* peer sent something unusable */
#define NET_ERR_NOADDR   (-6) /* no IPv4 address yet: run net_dhcp() */
#define NET_ERR_RESET    (-7) /* TCP peer sent RST */
#define NET_ERR_WOULD_BLOCK (-8) /* nonblocking endpoint not ready */
#define NET_ERR_REFUSED  (-9) /* RST in SYN_SENT / ICMP unreachable */

typedef struct {
    uint8_t mac[6];
    uint32_t ip, gateway, dns, netmask; /* host byte order */
    int link_up;
    uint64_t rx_packets, tx_packets;
} net_info_t;

/* Scan PCI for a legacy virtio-net device and initialise it.
 * Idempotent. Returns NET_OK if a device is present, NET_ERR_NODEV
 * if there is none (degraded, not fatal), NET_ERR_IO on driver
 * failure. Does not configure an address: call net_dhcp() next. */
int net_init(void);

/* Run a full DHCP exchange (DISCOVER/OFFER/REQUEST/ACK) and adopt
 * the lease: ip, netmask, gateway, dns in net_info(). Retries are
 * bounded (a few seconds worst case). Returns NET_OK,
 * NET_ERR_NODEV, NET_ERR_TIMEOUT or NET_ERR_PROTO (NAK/malformed). */
int net_dhcp(void);

/* ICMP echo to `ip`; NET_OK iff a matching echo reply arrives
 * within timeout_ticks PIT ticks (0 = default, ~2 s). The ARP
 * resolution, if needed, counts against the same deadline. */
int net_ping(uint32_t ip, uint32_t timeout_ticks);

/* Resolve `name` to an A record via the DHCP-provided DNS server
 * (a dotted-quad name resolves to itself without traffic).
 * Returns NET_OK with *ip_out set, or NET_ERR_NOADDR (no lease/DNS
 * server), NET_ERR_TIMEOUT, NET_ERR_PROTO (NXDOMAIN/malformed),
 * NET_ERR_INVAL (bad name). */
int net_dns(const char *name, uint32_t *ip_out);

/* Same as net_dns(), but query an explicit DNS server instead of
 * the DHCP-provided one. Exists for environments where the DHCP
 * resolver is unusable (e.g. QEMU slirp's DNS proxy when the host
 * resolver is broken): the self-test points this at a local test
 * server reachable via the gateway. server_ip is host byte order;
 * a dotted-quad `name` still resolves to itself with no traffic.
 * Returns NET_ERR_INVAL for a zero server address/port. */
int net_dns_at(const char *name, uint32_t server_ip, uint16_t server_port,
               uint32_t *ip_out);

/* One UDP request/response exchange with ip:port from an ephemeral
 * local port. timeout_ticks bounds the whole exchange including
 * retries (0 = default, ~2 s). On NET_OK, *recv_len bytes of the
 * first matching reply payload are in recv[0..recv_cap). A reply
 * larger than recv_cap is NET_ERR_PROTO, never truncated. */
int net_udp_exchange(uint32_t ip, uint16_t port,
                     const uint8_t *send, uint32_t send_len,
                     uint8_t *recv, uint32_t recv_cap, uint32_t *recv_len,
                     uint32_t timeout_ticks);

/* TCP client exchange: connect to ip:port, send send_len bytes
 * (segmented, stop-and-wait with bounded retransmits), then read
 * until the peer sends FIN, recv_cap bytes arrived, or ~2 s of
 * receive idle time passes (success if at least one byte arrived,
 * NET_ERR_TIMEOUT if none). The connection is then closed with FIN
 * and a bounded wait. Overall duration is capped (~30 s) so a
 * trickling peer cannot hold the caller forever. *recv_len is set
 * on every return path after argument validation. */
int net_tcp_exchange(uint32_t ip, uint16_t port,
                     const uint8_t *send, uint32_t send_len,
                     uint8_t *recv, uint32_t recv_cap, uint32_t *recv_len);

/* Drain a bounded number of queued frames, servicing ARP/ICMP in
 * the background and refreshing link state. Safe to call when no
 * device is present (no-op) and from an idle loop; a no-op while
 * another net call is in progress. */
void net_poll(void);

/* Current state snapshot (never NULL; zeroed when no device).
 * Counters count Ethernet frames received/transmitted. */
const net_info_t *net_info(void);

/* Strict dotted-quad parse; *ok (if non-NULL) reports success.
 * See netp_parse_ipv4 in net_proto.h for the exact rules. */
uint32_t net_parse_ipv4(const char *s, int *ok);

/* ---- M17 persistent endpoints (Linux AF_INET sockets) ---- */
#define NET_TCP_MAX_CONN 8
#define NET_UDP_MAX_EP   8
#define NET_UDP_MAX_PAYLOAD 1472 /* MTU - IPv4 - UDP, no frag */
#define NET_TCP_RX_CAP   8192

#define NET_TCP_F_CONNECTING 0x01
#define NET_TCP_F_CONNECTED  0x02
#define NET_TCP_F_EOF        0x04 /* peer FIN and ring drained */
#define NET_TCP_F_RESET      0x08
#define NET_TCP_F_REFUSED    0x10
#define NET_TCP_F_TX_READY   0x20 /* a send would accept bytes */
#define NET_TCP_F_RX_READY   0x40

/* Bring the interface up if needed: net_init() + net_dhcp() when
 * there is no address yet. NET_OK iff an address is configured. */
int net_ensure(void);

/* Pump queued frames into the persistent endpoints and run their
 * retransmit/close timers. Nonblocking, safe with no device, a
 * no-op while a synchronous operation (DHCP/exchange) runs. */
void net_service(void);

/* Start a client TCP connection (ARP + SYN are driven by
 * net_service(); this never waits). local_port 0 = ephemeral.
 * On NET_OK *handle_out is an opaque generation-tagged handle
 * and *local_out the bound local port. */
int net_tcp_connect_start(uint32_t ip, uint16_t port,
                          uint16_t local_port, int *handle_out,
                          uint16_t *local_out);
/* NET_TCP_F_* flags, or NET_ERR_INVAL for a stale handle. */
int net_tcp_state(int handle);
/* Accept up to one segment of payload for transmission (stop-
 * and-wait: NET_ERR_WOULD_BLOCK while the previous segment is
 * unacked). Returns bytes accepted (>0) or a negative NET_ERR_*. */
int net_tcp_send(int handle, const uint8_t *buf, uint32_t len);
/* Copy received bytes out: >0 count, 0 on EOF (peer FIN, ring
 * drained), NET_ERR_WOULD_BLOCK when empty, NET_ERR_RESET. */
int net_tcp_recv(int handle, uint8_t *buf, uint32_t cap, int peek);
/* Half-close: FIN once queued data is acked; recv keeps working. */
int net_tcp_shutdown_wr(int handle);
/* Stop reading: discard the ring, advertise window 0. */
int net_tcp_shutdown_rd(int handle);
/* Close: orderly FIN in the background (the table slot is freed
 * when the FIN is acked or a bounded timer expires), or an
 * immediate RST + free when abort is set (SO_LINGER 0). */
void net_tcp_close(int handle, int abort);
int net_tcp_set_ttl_tos(int handle, uint8_t ttl, uint8_t tos);
int net_tcp_mss(int handle); /* peer MSS, 0 when unknown/stale */

/* Open a UDP endpoint bound to local_port (0 = ephemeral).
 * NET_ERR_INVAL when the port is taken by another endpoint. */
int net_udp_open(uint16_t local_port, int *handle_out,
                 uint16_t *local_out);
/* Send one datagram. NET_ERR_WOULD_BLOCK while the next-hop MAC
 * is unresolved (an ARP request is issued; net_service() learns
 * the reply and the caller retries). */
int net_udp_send(int handle, uint32_t ip, uint16_t port,
                 const uint8_t *buf, uint32_t len, uint8_t ttl,
                 uint8_t tos);
/* Receive one datagram: >0 payload bytes copied (truncated to
 * cap like Linux; *full_len_out, if given, is the datagram's
 * real length), NET_ERR_WOULD_BLOCK when empty. Sender address
 * is reported when the out pointers are non-NULL. */
int net_udp_recv(int handle, uint8_t *buf, uint32_t cap, int peek,
                uint32_t *src_ip_out, uint16_t *src_port_out,
                uint32_t *full_len_out);
int net_udp_readable(int handle); /* queued datagrams, 0 stale */
/* Pending ICMP port-unreachable for this endpoint: NET_ERR_REFUSED
 * once, then cleared. 0 when none. */
int net_udp_take_error(int handle);
void net_udp_close(int handle);

/* Implemented by the socket layer (kernel/ipc_sock.c): called
 * after every successful DHCP lease so /etc/resolv.conf can be
 * rewritten with the lease's DNS server. */
void net_lease_hook(uint32_t dns_ip);

#endif /* TUSHI_KERNEL_NET_H */
