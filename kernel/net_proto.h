/* Pure wire-format helpers for the M9 IPv4 stack: Ethernet, ARP,
 * IPv4, ICMP, UDP, DHCP, DNS and TCP header build/parse plus the
 * Internet checksum. Header-only, no kernel dependencies, no
 * allocation, no struct-packing assumptions: every field is read and
 * written byte by byte in network order, so this file is host
 * testable as-is (tests/host/test_net.c) and kernel/net.c uses these
 * exact helpers instead of duplicating wire logic.
 *
 * Conventions:
 *  - IPv4 addresses are uint32_t in HOST byte order everywhere in
 *    this API: 10.0.2.15 == 0x0A00020Fu. Builders emit big-endian
 *    bytes, parsers return host-order values.
 *  - Builders return the number of bytes written (> 0) or -1 on bad
 *    arguments / insufficient capacity. They never write past `cap`.
 *  - Parsers return 0 on success, -1 on a malformed packet. The IPv4
 *    parser additionally returns -2 for a fragmented datagram (the
 *    stack drops fragments; there is no reassembly). Parsers never
 *    read past `len` and validate lengths and checksums before
 *    trusting any field.
 *  - Payload pointers are reported as offsets into the caller's
 *    buffer, so no alignment is assumed. */
#ifndef TUSHI_KERNEL_NET_PROTO_H
#define TUSHI_KERNEL_NET_PROTO_H

#include <stdint.h>
#include <stddef.h>

/* ---- constants ---- */
#define NETP_ETH_HDR_LEN   14u
#define NETP_ETHERTYPE_IPV4 0x0800u
#define NETP_ETHERTYPE_ARP  0x0806u
#define NETP_ARP_LEN       28u
#define NETP_ARP_REQUEST   1u
#define NETP_ARP_REPLY     2u
#define NETP_IPV4_HDR_LEN  20u
#define NETP_IP_PROTO_ICMP 1u
#define NETP_IP_PROTO_TCP  6u
#define NETP_IP_PROTO_UDP  17u
#define NETP_ICMP_ECHO_REPLY   0u
#define NETP_ICMP_ECHO_REQUEST 8u
#define NETP_UDP_HDR_LEN   8u
#define NETP_TCP_HDR_LEN   20u
#define NETP_TCP_FIN 0x01u
#define NETP_TCP_SYN 0x02u
#define NETP_TCP_RST 0x04u
#define NETP_TCP_PSH 0x08u
#define NETP_TCP_ACK 0x10u
#define NETP_TCP_URG 0x20u
#define NETP_DHCP_MIN_LEN  300u /* BOOTP minimum, RFC 2131 */
#define NETP_DHCP_DISCOVER 1u
#define NETP_DHCP_OFFER    2u
#define NETP_DHCP_REQUEST  3u
#define NETP_DHCP_ACK      5u
#define NETP_DHCP_NAK      6u
#define NETP_DNS_HDR_LEN   12u
#define NETP_DNS_TYPE_A    1u
#define NETP_DNS_CLASS_IN  1u
#define NETP_MTU           1500u
#define NETP_MAX_FRAME     (NETP_ETH_HDR_LEN + NETP_MTU) /* 1514 */

/* ---- byte order primitives ---- */
static inline uint16_t netp_rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static inline uint32_t netp_rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
         | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static inline void netp_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static inline void netp_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}
static inline void netp_copy(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        dst[i] = src[i];
}
static inline int netp_mac_eq(const uint8_t *a, const uint8_t *b)
{
    for (int i = 0; i < 6; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}
static inline int netp_mac_is_broadcast(const uint8_t *mac)
{
    for (int i = 0; i < 6; i++)
        if (mac[i] != 0xFFu)
            return 0;
    return 1;
}

/* ---- Internet checksum (RFC 1071) ---- */
/* Accumulate `len` bytes into a running ones-complement sum. The
 * caller may chain calls (pseudo-header + segment) as long as all
 * but the last chunk have even length. */
static inline uint32_t netp_csum_partial(const uint8_t *data, uint32_t len,
                                         uint32_t sum)
{
    uint32_t i = 0;
    while (i + 1u < len) {
        sum += ((uint32_t)data[i] << 8) | (uint32_t)data[i + 1u];
        i += 2u;
    }
    if (i < len)
        sum += (uint32_t)data[i] << 8; /* odd trailing byte, padded */
    return sum;
}
static inline uint16_t netp_csum_finish(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)~sum;
}
/* Checksum of one buffer. A correctly checksummed packet (checksum
 * field included) yields 0. */
static inline uint16_t netp_checksum(const uint8_t *data, uint32_t len)
{
    return netp_csum_finish(netp_csum_partial(data, len, 0));
}
/* TCP/UDP checksum including the IPv4 pseudo-header. src/dst are
 * host-order addresses; `seg` is the whole L4 segment with its
 * checksum field zeroed (build) or present (verify: result 0). */
static inline uint16_t netp_l4_checksum(uint32_t src, uint32_t dst,
                                        uint8_t proto, const uint8_t *seg,
                                        uint32_t len)
{
    uint8_t pseudo[12];
    netp_wr32(pseudo, src);
    netp_wr32(pseudo + 4, dst);
    pseudo[8] = 0;
    pseudo[9] = proto;
    netp_wr16(pseudo + 10, (uint16_t)len);
    uint32_t sum = netp_csum_partial(pseudo, 12, 0);
    sum = netp_csum_partial(seg, len, sum);
    return netp_csum_finish(sum);
}

/* ---- dotted-quad text ---- */
/* Strict parse: four decimal octets 0..255, no leading zeros except
 * a bare "0", nothing else. Sets *ok (if non-NULL) to 1/0; returns
 * the host-order address, or 0 on failure (0.0.0.0 parses fine and
 * also returns 0, hence *ok). */
static inline uint32_t netp_parse_ipv4(const char *s, int *ok)
{
    uint32_t addr = 0;
    if (ok)
        *ok = 0;
    if (!s)
        return 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9')
            return 0;
        if (s[0] == '0' && s[1] >= '0' && s[1] <= '9')
            return 0; /* leading zero: ambiguous, reject */
        uint32_t v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10u + (uint32_t)(*s - '0');
            if (v > 255u || ++digits > 3)
                return 0;
            s++;
        }
        addr = (addr << 8) | v;
        if (part < 3) {
            if (*s != '.')
                return 0;
            s++;
        }
    }
    if (*s != '\0')
        return 0;
    if (ok)
        *ok = 1;
    return addr;
}
/* Write "a.b.c.d" plus NUL into buf[16]. Returns chars written
 * (excluding NUL) or -1 if cap < 16. */
static inline int netp_format_ipv4(uint32_t ip, char *buf, uint32_t cap)
{
    if (!buf || cap < 16u)
        return -1;
    uint32_t pos = 0;
    for (int part = 3; part >= 0; part--) {
        uint32_t v = (ip >> (part * 8)) & 0xFFu;
        char tmp[3];
        int n = 0;
        do {
            tmp[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        } while (v);
        while (n > 0)
            buf[pos++] = tmp[--n];
        if (part > 0)
            buf[pos++] = '.';
    }
    buf[pos] = '\0';
    return (int)pos;
}

/* ---- Ethernet ---- */
typedef struct {
    uint8_t dst[6];
    uint8_t src[6];
    uint16_t type;
} netp_eth_t;

static inline int netp_eth_build(uint8_t *buf, uint32_t cap,
                                 const uint8_t *dst, const uint8_t *src,
                                 uint16_t type)
{
    if (!buf || !dst || !src || cap < NETP_ETH_HDR_LEN)
        return -1;
    netp_copy(buf, dst, 6);
    netp_copy(buf + 6, src, 6);
    netp_wr16(buf + 12, type);
    return (int)NETP_ETH_HDR_LEN;
}
static inline int netp_eth_parse(const uint8_t *buf, uint32_t len,
                                 netp_eth_t *out)
{
    if (!buf || !out || len < NETP_ETH_HDR_LEN)
        return -1;
    netp_copy(out->dst, buf, 6);
    netp_copy(out->src, buf + 6, 6);
    out->type = netp_rd16(buf + 12);
    return 0;
}

/* ---- ARP (Ethernet/IPv4 only) ---- */
typedef struct {
    uint16_t op; /* NETP_ARP_REQUEST / NETP_ARP_REPLY */
    uint8_t sha[6];
    uint32_t spa;
    uint8_t tha[6];
    uint32_t tpa;
} netp_arp_t;

static inline int netp_arp_build(uint8_t *buf, uint32_t cap, uint16_t op,
                                 const uint8_t *sha, uint32_t spa,
                                 const uint8_t *tha, uint32_t tpa)
{
    if (!buf || !sha || !tha || cap < NETP_ARP_LEN)
        return -1;
    netp_wr16(buf, 1);                 /* htype Ethernet */
    netp_wr16(buf + 2, NETP_ETHERTYPE_IPV4);
    buf[4] = 6;                        /* hlen */
    buf[5] = 4;                        /* plen */
    netp_wr16(buf + 6, op);
    netp_copy(buf + 8, sha, 6);
    netp_wr32(buf + 14, spa);
    netp_copy(buf + 18, tha, 6);
    netp_wr32(buf + 24, tpa);
    return (int)NETP_ARP_LEN;
}
static inline int netp_arp_parse(const uint8_t *buf, uint32_t len,
                                 netp_arp_t *out)
{
    if (!buf || !out || len < NETP_ARP_LEN)
        return -1;
    if (netp_rd16(buf) != 1 || netp_rd16(buf + 2) != NETP_ETHERTYPE_IPV4
        || buf[4] != 6 || buf[5] != 4)
        return -1;
    out->op = netp_rd16(buf + 6);
    if (out->op != NETP_ARP_REQUEST && out->op != NETP_ARP_REPLY)
        return -1;
    netp_copy(out->sha, buf + 8, 6);
    out->spa = netp_rd32(buf + 14);
    netp_copy(out->tha, buf + 18, 6);
    out->tpa = netp_rd32(buf + 24);
    return 0;
}

/* ---- IPv4 ---- */
typedef struct {
    uint32_t src, dst;
    uint8_t proto;
    uint8_t ttl;
    uint16_t id;
    uint16_t total_len;  /* header + payload, from the wire */
    uint32_t hdr_len;    /* >= 20, options included */
    uint32_t payload_off; /* == hdr_len */
    uint32_t payload_len; /* total_len - hdr_len */
} netp_ipv4_t;

/* Build a 20-byte header (no options, DF set) + payload.
 * _ex carries the socket's IP_TTL/IP_TOS; plain build is 64/0. */
static inline int netp_ipv4_build_ex(uint8_t *buf, uint32_t cap,
                                     uint32_t src, uint32_t dst,
                                     uint8_t proto, uint16_t id,
                                     const uint8_t *payload,
                                     uint32_t payload_len, uint8_t ttl,
                                     uint8_t tos)
{
    uint32_t total = NETP_IPV4_HDR_LEN + payload_len;
    if (!buf || (payload_len && !payload) || total > 0xFFFFu || cap < total)
        return -1;
    buf[0] = 0x45; /* version 4, IHL 5 */
    buf[1] = tos;
    netp_wr16(buf + 2, (uint16_t)total);
    netp_wr16(buf + 4, id);
    netp_wr16(buf + 6, 0x4000); /* DF, fragment offset 0 */
    buf[8] = ttl ? ttl : 64;
    buf[9] = proto;
    netp_wr16(buf + 10, 0);
    netp_wr32(buf + 12, src);
    netp_wr32(buf + 16, dst);
    netp_wr16(buf + 10, netp_checksum(buf, NETP_IPV4_HDR_LEN));
    if (payload_len)
        netp_copy(buf + NETP_IPV4_HDR_LEN, payload, payload_len);
    return (int)total;
}
static inline int netp_ipv4_build(uint8_t *buf, uint32_t cap, uint32_t src,
                                  uint32_t dst, uint8_t proto, uint16_t id,
                                  const uint8_t *payload, uint32_t payload_len)
{
    return netp_ipv4_build_ex(buf, cap, src, dst, proto, id, payload,
                              payload_len, 64, 0);
}
/* Validate version/IHL/lengths/checksum. Trailing bytes beyond
 * total_len (Ethernet padding) are allowed and ignored. Returns -2
 * for fragments (MF set or nonzero offset): caller drops them. */
static inline int netp_ipv4_parse(const uint8_t *buf, uint32_t len,
                                  netp_ipv4_t *out)
{
    if (!buf || !out || len < NETP_IPV4_HDR_LEN)
        return -1;
    if ((buf[0] >> 4) != 4)
        return -1;
    uint32_t hdr_len = (uint32_t)(buf[0] & 0x0Fu) * 4u;
    if (hdr_len < NETP_IPV4_HDR_LEN || hdr_len > len)
        return -1;
    uint16_t total = netp_rd16(buf + 2);
    if ((uint32_t)total < hdr_len || (uint32_t)total > len)
        return -1;
    if (netp_checksum(buf, hdr_len) != 0)
        return -1;
    uint16_t flags_off = netp_rd16(buf + 6);
    if ((flags_off & 0x2000u) || (flags_off & 0x1FFFu))
        return -2; /* fragmented: no reassembly in this stack */
    out->id = netp_rd16(buf + 4);
    out->ttl = buf[8];
    out->proto = buf[9];
    out->src = netp_rd32(buf + 12);
    out->dst = netp_rd32(buf + 16);
    out->total_len = total;
    out->hdr_len = hdr_len;
    out->payload_off = hdr_len;
    out->payload_len = (uint32_t)total - hdr_len;
    return 0;
}

/* ---- ICMP echo ---- */
typedef struct {
    uint8_t type, code;
    uint16_t id, seq;
    uint32_t payload_off, payload_len;
} netp_icmp_t;

static inline int netp_icmp_echo_build(uint8_t *buf, uint32_t cap, uint8_t type,
                                       uint16_t id, uint16_t seq,
                                       const uint8_t *payload,
                                       uint32_t payload_len)
{
    uint32_t total = 8u + payload_len;
    if (!buf || (payload_len && !payload) || cap < total)
        return -1;
    buf[0] = type;
    buf[1] = 0;
    netp_wr16(buf + 2, 0);
    netp_wr16(buf + 4, id);
    netp_wr16(buf + 6, seq);
    if (payload_len)
        netp_copy(buf + 8, payload, payload_len);
    netp_wr16(buf + 2, netp_checksum(buf, total));
    return (int)total;
}
static inline int netp_icmp_parse(const uint8_t *buf, uint32_t len,
                                  netp_icmp_t *out)
{
    if (!buf || !out || len < 8u)
        return -1;
    if (netp_checksum(buf, len) != 0)
        return -1;
    out->type = buf[0];
    out->code = buf[1];
    out->id = netp_rd16(buf + 4);
    out->seq = netp_rd16(buf + 6);
    out->payload_off = 8;
    out->payload_len = len - 8u;
    return 0;
}

/* ICMP destination-unreachable (type 3): build with the original
 * IPv4 header + first 8 payload bytes quoted (RFC 792), and parse
 * the quoted header back out (proto + L4 ports) so a connected
 * UDP/TCP endpoint can learn ECONNREFUSED. */
#define NETP_ICMP_DEST_UNREACH 3u
#define NETP_ICMP_PORT_UNREACH 3u
static inline int netp_icmp_unreach_build(uint8_t *buf, uint32_t cap,
                                          uint8_t code,
                                          const uint8_t *orig_ip,
                                          uint32_t orig_len)
{
    if (!buf || !orig_ip || orig_len < NETP_IPV4_HDR_LEN)
        return -1;
    uint32_t ihl = (uint32_t)(orig_ip[0] & 0x0Fu) * 4u;
    if (ihl < NETP_IPV4_HDR_LEN || orig_len < ihl)
        return -1;
    uint32_t quote = ihl + 8u;
    if (quote > orig_len)
        quote = orig_len;
    uint32_t total = 8u + quote;
    if (cap < total)
        return -1;
    buf[0] = NETP_ICMP_DEST_UNREACH;
    buf[1] = code;
    netp_wr16(buf + 2, 0);
    netp_wr32(buf + 4, 0);
    netp_copy(buf + 8, orig_ip, quote);
    netp_wr16(buf + 2, netp_checksum(buf, total));
    return (int)total;
}
typedef struct {
    uint8_t code;
    uint8_t proto;      /* quoted IPv4 protocol */
    uint32_t src, dst;  /* quoted addresses */
    uint16_t src_port, dst_port; /* quoted L4 ports, 0 if absent */
} netp_icmp_unreach_t;
static inline int netp_icmp_unreach_parse(const uint8_t *buf,
                                          uint32_t len,
                                          netp_icmp_unreach_t *out)
{
    if (!buf || !out || len < 8u + NETP_IPV4_HDR_LEN)
        return -1;
    if (netp_checksum(buf, len) != 0 || buf[0] != NETP_ICMP_DEST_UNREACH)
        return -1;
    const uint8_t *ip = buf + 8;
    if ((ip[0] >> 4) != 4)
        return -1;
    uint32_t ihl = (uint32_t)(ip[0] & 0x0Fu) * 4u;
    if (ihl < NETP_IPV4_HDR_LEN || 8u + ihl > len)
        return -1;
    out->code = buf[1];
    out->proto = ip[9];
    out->src = netp_rd32(ip + 12);
    out->dst = netp_rd32(ip + 16);
    out->src_port = out->dst_port = 0;
    if (8u + ihl + 4u <= len) {
        out->src_port = netp_rd16(ip + ihl);
        out->dst_port = netp_rd16(ip + ihl + 2);
    }
    return 0;
}

/* ---- UDP ---- */
typedef struct {
    uint16_t src_port, dst_port;
    uint32_t payload_off, payload_len;
} netp_udp_t;

static inline int netp_udp_build(uint8_t *buf, uint32_t cap, uint32_t src_ip,
                                 uint32_t dst_ip, uint16_t src_port,
                                 uint16_t dst_port, const uint8_t *payload,
                                 uint32_t payload_len)
{
    uint32_t total = NETP_UDP_HDR_LEN + payload_len;
    if (!buf || (payload_len && !payload) || total > 0xFFFFu || cap < total)
        return -1;
    netp_wr16(buf, src_port);
    netp_wr16(buf + 2, dst_port);
    netp_wr16(buf + 4, (uint16_t)total);
    netp_wr16(buf + 6, 0);
    if (payload_len)
        netp_copy(buf + NETP_UDP_HDR_LEN, payload, payload_len);
    uint16_t c = netp_l4_checksum(src_ip, dst_ip, NETP_IP_PROTO_UDP,
                                  buf, total);
    netp_wr16(buf + 6, c ? c : 0xFFFFu); /* 0 on wire means "none" */
    return (int)total;
}
/* A zero checksum field is accepted (legal for IPv4); a nonzero one
 * must verify. Bytes beyond the UDP length are ignored. */
static inline int netp_udp_parse(const uint8_t *buf, uint32_t len,
                                 uint32_t src_ip, uint32_t dst_ip,
                                 netp_udp_t *out)
{
    if (!buf || !out || len < NETP_UDP_HDR_LEN)
        return -1;
    uint32_t udp_len = netp_rd16(buf + 4);
    if (udp_len < NETP_UDP_HDR_LEN || udp_len > len)
        return -1;
    if (netp_rd16(buf + 6) != 0
        && netp_l4_checksum(src_ip, dst_ip, NETP_IP_PROTO_UDP,
                            buf, udp_len) != 0)
        return -1;
    out->src_port = netp_rd16(buf);
    out->dst_port = netp_rd16(buf + 2);
    out->payload_off = NETP_UDP_HDR_LEN;
    out->payload_len = udp_len - NETP_UDP_HDR_LEN;
    return 0;
}

/* ---- DHCP (client side) ---- */
typedef struct {
    uint8_t msg_type; /* NETP_DHCP_OFFER / ACK / NAK ... */
    uint32_t xid;
    uint32_t yiaddr;  /* offered/assigned address */
    uint32_t subnet;  /* option 1, 0 if absent */
    uint32_t gateway; /* option 3 first entry, 0 if absent */
    uint32_t dns;     /* option 6 first entry, 0 if absent */
    uint32_t server_id; /* option 54, 0 if absent */
    uint32_t lease;   /* option 51 seconds, 0 if absent */
    uint8_t chaddr[6];
} netp_dhcp_t;

/* Build a DISCOVER or REQUEST. requested_ip / server_id are only
 * emitted when nonzero (REQUEST). Asks for subnet/router/DNS/lease.
 * Output is padded to NETP_DHCP_MIN_LEN; cap must hold that. */
static inline int netp_dhcp_build(uint8_t *buf, uint32_t cap, uint8_t msg_type,
                                  uint32_t xid, const uint8_t *mac,
                                  uint32_t requested_ip, uint32_t server_id)
{
    if (!buf || !mac || cap < NETP_DHCP_MIN_LEN)
        return -1;
    for (uint32_t i = 0; i < NETP_DHCP_MIN_LEN; i++)
        buf[i] = 0;
    buf[0] = 1; /* BOOTREQUEST */
    buf[1] = 1; /* htype Ethernet */
    buf[2] = 6; /* hlen */
    netp_wr32(buf + 4, xid);
    netp_wr16(buf + 10, 0x8000); /* broadcast replies: no address yet */
    netp_copy(buf + 28, mac, 6); /* chaddr */
    netp_wr32(buf + 236, 0x63825363u); /* magic cookie */
    uint32_t pos = 240;
    buf[pos++] = 53; buf[pos++] = 1; buf[pos++] = msg_type;
    if (requested_ip) {
        buf[pos++] = 50; buf[pos++] = 4;
        netp_wr32(buf + pos, requested_ip); pos += 4;
    }
    if (server_id) {
        buf[pos++] = 54; buf[pos++] = 4;
        netp_wr32(buf + pos, server_id); pos += 4;
    }
    buf[pos++] = 55; buf[pos++] = 4;
    buf[pos++] = 1; buf[pos++] = 3; buf[pos++] = 6; buf[pos++] = 51;
    buf[pos++] = 255; /* end */
    return (int)NETP_DHCP_MIN_LEN;
}
/* Parse a server reply. The caller still checks xid/chaddr against
 * its request. Option walking is strictly bounded; a truncated or
 * overrunning option rejects the whole packet. */
static inline int netp_dhcp_parse(const uint8_t *buf, uint32_t len,
                                  netp_dhcp_t *out)
{
    if (!buf || !out || len < 240u)
        return -1;
    if (buf[0] != 2 || buf[1] != 1 || buf[2] != 6) /* BOOTREPLY, eth */
        return -1;
    if (netp_rd32(buf + 236) != 0x63825363u)
        return -1;
    out->msg_type = 0;
    out->xid = netp_rd32(buf + 4);
    out->yiaddr = netp_rd32(buf + 16);
    out->subnet = out->gateway = out->dns = 0;
    out->server_id = out->lease = 0;
    netp_copy(out->chaddr, buf + 28, 6);
    uint32_t pos = 240;
    while (pos < len) {
        uint8_t code = buf[pos++];
        if (code == 0)
            continue; /* pad */
        if (code == 255)
            break;    /* end */
        if (pos >= len)
            return -1;
        uint32_t olen = buf[pos++];
        if (olen > len - pos)
            return -1;
        const uint8_t *val = buf + pos;
        switch (code) {
        case 53:
            if (olen != 1)
                return -1;
            out->msg_type = val[0];
            break;
        case 1:
            if (olen >= 4) out->subnet = netp_rd32(val);
            break;
        case 3:
            if (olen >= 4) out->gateway = netp_rd32(val);
            break;
        case 6:
            if (olen >= 4) out->dns = netp_rd32(val);
            break;
        case 51:
            if (olen >= 4) out->lease = netp_rd32(val);
            break;
        case 54:
            if (olen >= 4) out->server_id = netp_rd32(val);
            break;
        default:
            break; /* unknown option: skip */
        }
        pos += olen;
    }
    if (out->msg_type == 0)
        return -1;
    return 0;
}

/* ---- DNS (A record query/response) ---- */
/* Build a one-question A/IN query with RD set. Name: dot-separated
 * labels, optional trailing dot, labels 1..63 of [A-Za-z0-9_-]. */
static inline int netp_dns_build_query(uint8_t *buf, uint32_t cap, uint16_t id,
                                       const char *name)
{
    if (!buf || !name || cap < NETP_DNS_HDR_LEN + 5u)
        return -1;
    for (uint32_t i = 0; i < NETP_DNS_HDR_LEN; i++)
        buf[i] = 0;
    netp_wr16(buf, id);
    netp_wr16(buf + 2, 0x0100); /* RD */
    netp_wr16(buf + 4, 1);      /* qdcount */
    uint32_t pos = NETP_DNS_HDR_LEN;
    const char *p = name;
    if (*p == '\0')
        return -1;
    while (*p) {
        const char *dot = p;
        while (*dot && *dot != '.')
            dot++;
        uint32_t lab = (uint32_t)(dot - p);
        if (lab == 0 || lab > 63u)
            return -1;
        if (pos + 1u + lab + 5u > cap || pos + 1u + lab > 255u)
            return -1;
        buf[pos++] = (uint8_t)lab;
        for (uint32_t i = 0; i < lab; i++) {
            char c = p[i];
            int okc = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                   || (c >= '0' && c <= '9') || c == '-' || c == '_';
            if (!okc)
                return -1;
            buf[pos++] = (uint8_t)c;
        }
        p = (*dot == '.') ? dot + 1 : dot;
        if (*p == '\0' && dot > name && dot[-1] == '.')
            break; /* trailing dot consumed */
    }
    if (pos + 5u > cap)
        return -1;
    buf[pos++] = 0; /* root */
    netp_wr16(buf + pos, NETP_DNS_TYPE_A); pos += 2;
    netp_wr16(buf + pos, NETP_DNS_CLASS_IN); pos += 2;
    return (int)pos;
}
/* Skip a possibly compressed name at `off`. Returns the offset just
 * past the name in the original stream, or -1 if malformed.
 * Compression pointers must target a strictly earlier offset (as
 * RFC 1035 intends: "a prior occurrence"), which makes pointer
 * loops impossible; jump count is bounded anyway. The pointed-to
 * name is fully validated before returning. */
static inline int netp_dns_skip_name(const uint8_t *buf, uint32_t len,
                                     uint32_t off)
{
    if (!buf || off >= len)
        return -1;
    uint32_t pos = off;
    int32_t ret = -1; /* offset past the name, set at first pointer/end */
    int jumps = 0;
    for (;;) {
        if (pos >= len)
            return -1;
        uint8_t b = buf[pos];
        if (b == 0) {
            if (ret < 0)
                ret = (int32_t)(pos + 1u);
            return (int)ret;
        }
        if ((b & 0xC0u) == 0xC0u) {
            if (pos + 2u > len)
                return -1;
            uint32_t target = ((uint32_t)(b & 0x3Fu) << 8) | buf[pos + 1u];
            if (target >= pos || target >= len)
                return -1; /* forward/self pointer: loop or garbage */
            if (ret < 0)
                ret = (int32_t)(pos + 2u);
            if (++jumps > 16)
                return -1;
            pos = target;
            continue;
        }
        if (b & 0xC0u)
            return -1; /* reserved label type */
        if ((uint32_t)b > len - pos - 1u)
            return -1; /* label overruns packet */
        pos += 1u + b;
    }
}
/* Parse a response and return the first A record in *ip_out.
 * expect_id must match (pass the query id). Returns 0 on success,
 * -1 malformed/truncated/no A record, -2 if the server answered
 * with an error rcode (e.g. NXDOMAIN). CNAMEs are skipped over, not
 * chased: a response whose answers contain only a CNAME yields -1
 * unless an A record follows in the same message (the usual case
 * from recursive resolvers, including slirp's). */
static inline int netp_dns_parse_response(const uint8_t *buf, uint32_t len,
                                          uint16_t expect_id,
                                          uint32_t *ip_out)
{
    if (!buf || !ip_out || len < NETP_DNS_HDR_LEN)
        return -1;
    if (netp_rd16(buf) != expect_id)
        return -1;
    uint16_t flags = netp_rd16(buf + 2);
    if (!(flags & 0x8000u))
        return -1; /* not a response */
    if (flags & 0x0200u)
        return -1; /* truncated: no TCP fallback in this stack */
    if (flags & 0x000Fu)
        return -2; /* rcode error */
    uint32_t qd = netp_rd16(buf + 4);
    uint32_t an = netp_rd16(buf + 6);
    uint32_t pos = NETP_DNS_HDR_LEN;
    for (uint32_t i = 0; i < qd; i++) {
        int next = netp_dns_skip_name(buf, len, pos);
        if (next < 0 || (uint32_t)next + 4u > len)
            return -1;
        pos = (uint32_t)next + 4u; /* qtype + qclass */
    }
    for (uint32_t i = 0; i < an; i++) {
        int next = netp_dns_skip_name(buf, len, pos);
        if (next < 0 || (uint32_t)next + 10u > len)
            return -1;
        pos = (uint32_t)next;
        uint16_t type = netp_rd16(buf + pos);
        uint16_t class_ = netp_rd16(buf + pos + 2);
        uint32_t rdlen = netp_rd16(buf + pos + 8);
        pos += 10u;
        if (rdlen > len - pos)
            return -1;
        if (type == NETP_DNS_TYPE_A && class_ == NETP_DNS_CLASS_IN
            && rdlen == 4u) {
            *ip_out = netp_rd32(buf + pos);
            return 0;
        }
        pos += rdlen;
    }
    return -1; /* no A record */
}

/* ---- TCP ---- */
typedef struct {
    uint16_t src_port, dst_port;
    uint32_t seq, ack;
    uint8_t flags;
    uint16_t window;
    uint16_t mss; /* from MSS option, 0 if absent */
    uint32_t hdr_len;
    uint32_t payload_off, payload_len;
} netp_tcp_t;

/* Build one segment. If flags has SYN and mss > 0, an MSS option is
 * emitted (24-byte header). Checksum covers the pseudo-header. */
static inline int netp_tcp_build(uint8_t *buf, uint32_t cap, uint32_t src_ip,
                                 uint32_t dst_ip, uint16_t src_port,
                                 uint16_t dst_port, uint32_t seq, uint32_t ack,
                                 uint8_t flags, uint16_t window, uint16_t mss,
                                 const uint8_t *payload, uint32_t payload_len)
{
    uint32_t hdr_len = NETP_TCP_HDR_LEN
                     + (((flags & NETP_TCP_SYN) && mss) ? 4u : 0u);
    uint32_t total = hdr_len + payload_len;
    if (!buf || (payload_len && !payload) || cap < total)
        return -1;
    netp_wr16(buf, src_port);
    netp_wr16(buf + 2, dst_port);
    netp_wr32(buf + 4, seq);
    netp_wr32(buf + 8, ack);
    buf[12] = (uint8_t)((hdr_len / 4u) << 4);
    buf[13] = flags;
    netp_wr16(buf + 14, window);
    netp_wr16(buf + 16, 0); /* checksum, filled below */
    netp_wr16(buf + 18, 0); /* urgent pointer */
    if (hdr_len > NETP_TCP_HDR_LEN) {
        buf[20] = 2; buf[21] = 4; /* MSS option */
        netp_wr16(buf + 22, mss);
    }
    if (payload_len)
        netp_copy(buf + hdr_len, payload, payload_len);
    netp_wr16(buf + 16, netp_l4_checksum(src_ip, dst_ip, NETP_IP_PROTO_TCP,
                                         buf, total));
    return (int)total;
}
static inline int netp_tcp_parse(const uint8_t *buf, uint32_t len,
                                 uint32_t src_ip, uint32_t dst_ip,
                                 netp_tcp_t *out)
{
    if (!buf || !out || len < NETP_TCP_HDR_LEN)
        return -1;
    uint32_t hdr_len = (uint32_t)(buf[12] >> 4) * 4u;
    if (hdr_len < NETP_TCP_HDR_LEN || hdr_len > len)
        return -1;
    if (netp_l4_checksum(src_ip, dst_ip, NETP_IP_PROTO_TCP, buf, len) != 0)
        return -1;
    out->src_port = netp_rd16(buf);
    out->dst_port = netp_rd16(buf + 2);
    out->seq = netp_rd32(buf + 4);
    out->ack = netp_rd32(buf + 8);
    out->flags = buf[13];
    out->window = netp_rd16(buf + 14);
    out->mss = 0;
    uint32_t pos = NETP_TCP_HDR_LEN;
    while (pos < hdr_len) {
        uint8_t kind = buf[pos];
        if (kind == 0)
            break; /* EOL */
        if (kind == 1) { /* NOP */
            pos++;
            continue;
        }
        if (pos + 2u > hdr_len)
            return -1;
        uint32_t olen = buf[pos + 1u];
        if (olen < 2u || olen > hdr_len - pos)
            return -1;
        if (kind == 2 && olen == 4u)
            out->mss = netp_rd16(buf + pos + 2);
        pos += olen;
    }
    out->hdr_len = hdr_len;
    out->payload_off = hdr_len;
    out->payload_len = len - hdr_len;
    return 0;
}

#endif /* TUSHI_KERNEL_NET_PROTO_H */
