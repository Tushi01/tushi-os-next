/* M9 networking: our own polling IPv4 stack over the legacy
 * virtio-net driver (drivers/virtio_net.h). Ethernet, ARP, IPv4,
 * ICMP echo, UDP, DHCP client, DNS A queries and a basic TCP
 * client. Wire-format work lives in kernel/net_proto.h (pure,
 * host-tested); this module owns state, timers and the device.
 *
 * Model: single-threaded and synchronous. There is no RX interrupt
 * and no background thread: frames are only received while a call
 * below is waiting for a reply, or when net_poll() is invoked (the
 * intended hooks are init/selftest and the syscall layer; an idle
 * loop calling net_poll() keeps ARP/ICMP responsive). Calls must
 * be serialised by the caller and never made from interrupt
 * context. While any call waits, unrelated traffic is still
 * serviced: ARP requests for our address and ICMP echo requests
 * get replies, the ARP cache is updated, and stray TCP segments
 * get a RST.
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

#endif /* TUSHI_KERNEL_NET_H */
