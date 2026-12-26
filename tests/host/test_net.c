/* Host unit tests for the M9 networking wire formats:
 * kernel/net_proto.h (pure header-only helpers used by kernel/net.c)
 * plus the device-visible layout arithmetic in drivers/virtio_net.h.
 * The driver/stack state machines themselves only run against real
 * (QEMU) hardware; everything byte-shaped is proven here.
 *
 * Standalone, no -I flags needed (relative includes on purpose):
 *   gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       tests/host/test_net.c -o /tmp/test_net && /tmp/test_net */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../../kernel/net_proto.h"
#include "../../drivers/virtio_net.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

#define IP(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) \
                      | ((uint32_t)(c) << 8) | (uint32_t)(d))

static void test_checksum(void)
{
    /* RFC 1071 worked example. */
    static const uint8_t rfc1071[] = { 0x00, 0x01, 0xf2, 0x03,
                                       0xf4, 0xf5, 0xf6, 0xf7 };
    CHECK("csum rfc1071 vector", netp_checksum(rfc1071, sizeof(rfc1071))
                                 == 0x220d);
    CHECK("csum empty", netp_checksum(rfc1071, 0) == 0xFFFF);
    /* Odd length: single byte 0x01 pads to 0x0100 -> ~ = 0xFEFF. */
    static const uint8_t one[] = { 0x01 };
    CHECK("csum odd byte", netp_checksum(one, 1) == 0xFEFF);
    /* Chained partial sums equal the one-shot sum (even split). */
    uint32_t s = netp_csum_partial(rfc1071, 4, 0);
    s = netp_csum_partial(rfc1071 + 4, 4, s);
    CHECK("csum chained partial", netp_csum_finish(s) == 0x220d);
}

static void test_ipv4_text(void)
{
    int ok = -1;
    CHECK("parse 10.0.2.15", netp_parse_ipv4("10.0.2.15", &ok) == IP(10,0,2,15)
                             && ok == 1);
    CHECK("parse 0.0.0.0 ok flag", netp_parse_ipv4("0.0.0.0", &ok) == 0
                                   && ok == 1);
    CHECK("parse 255.255.255.255",
          netp_parse_ipv4("255.255.255.255", &ok) == 0xFFFFFFFFu && ok == 1);
    static const char *bad[] = {
        "", "10.0.2", "10.0.2.15.1", "10.0.2.256", "10.0.2.-1",
        "10.0.2.x", "10..2.15", ".10.0.2.15", "10.0.2.15 ",
        " 10.0.2.15", "010.0.2.15", "10.0.2.015", "1234.0.0.1",
        "10.0.2.15\n", "a.b.c.d", NULL
    };
    int all_bad = 1;
    for (int i = 0; bad[i]; i++) {
        ok = -1;
        (void)netp_parse_ipv4(bad[i], &ok);
        if (ok != 0)
            all_bad = 0;
    }
    CHECK("parse rejects malformed", all_bad);
    ok = -1;
    (void)netp_parse_ipv4(NULL, &ok);
    CHECK("parse NULL", ok == 0);
    char buf[16];
    CHECK("format 10.0.2.15",
          netp_format_ipv4(IP(10,0,2,15), buf, sizeof(buf)) == 9
          && strcmp(buf, "10.0.2.15") == 0);
    CHECK("format 255.255.255.255",
          netp_format_ipv4(0xFFFFFFFFu, buf, sizeof(buf)) == 15
          && strcmp(buf, "255.255.255.255") == 0);
    CHECK("format small cap", netp_format_ipv4(IP(1,2,3,4), buf, 8) == -1);
}

static void test_eth_arp(void)
{
    static const uint8_t dst[6] = { 0x52, 0x54, 0, 0x12, 0x34, 0x56 };
    static const uint8_t src[6] = { 0x52, 0x54, 0, 0x74, 0x75, 0x73 };
    uint8_t frame[64];
    CHECK("eth build len",
          netp_eth_build(frame, sizeof(frame), dst, src,
                         NETP_ETHERTYPE_ARP) == 14);
    netp_eth_t eth;
    CHECK("eth roundtrip", netp_eth_parse(frame, 14, &eth) == 0
          && netp_mac_eq(eth.dst, dst) && netp_mac_eq(eth.src, src)
          && eth.type == NETP_ETHERTYPE_ARP);
    CHECK("eth truncated", netp_eth_parse(frame, 13, &eth) == -1);
    CHECK("eth build small cap",
          netp_eth_build(frame, 13, dst, src, NETP_ETHERTYPE_ARP) == -1);

    uint8_t arp[NETP_ARP_LEN];
    static const uint8_t zero[6] = { 0, 0, 0, 0, 0, 0 };
    CHECK("arp build len",
          netp_arp_build(arp, sizeof(arp), NETP_ARP_REQUEST, src,
                         IP(10,0,2,15), zero, IP(10,0,2,2)) == 28);
    netp_arp_t parsed;
    CHECK("arp roundtrip", netp_arp_parse(arp, sizeof(arp), &parsed) == 0
          && parsed.op == NETP_ARP_REQUEST
          && netp_mac_eq(parsed.sha, src) && parsed.spa == IP(10,0,2,15)
          && parsed.tpa == IP(10,0,2,2));
    CHECK("arp truncated", netp_arp_parse(arp, 27, &parsed) == -1);
    arp[1] = 2; /* htype != Ethernet */
    CHECK("arp bad htype", netp_arp_parse(arp, sizeof(arp), &parsed) == -1);
    arp[1] = 1;
    arp[7] = 3; /* op neither request nor reply */
    CHECK("arp bad op", netp_arp_parse(arp, sizeof(arp), &parsed) == -1);
}

static void test_ipv4(void)
{
    /* Wikipedia IPv4 header example: checksum must be 0xb861. */
    uint8_t payload[95];
    memset(payload, 0x5A, sizeof(payload));
    uint8_t pkt[20 + sizeof(payload)];
    int total = netp_ipv4_build(pkt, sizeof(pkt), IP(192,168,0,1),
                                IP(192,168,0,199), NETP_IP_PROTO_UDP, 0,
                                payload, sizeof(payload));
    CHECK("ipv4 build total 0x73", total == 0x73);
    CHECK("ipv4 known header checksum", netp_rd16(pkt + 10) == 0xb861);
    netp_ipv4_t ip;
    CHECK("ipv4 roundtrip", netp_ipv4_parse(pkt, (uint32_t)total, &ip) == 0
          && ip.src == IP(192,168,0,1) && ip.dst == IP(192,168,0,199)
          && ip.proto == NETP_IP_PROTO_UDP && ip.payload_len == 95
          && ip.hdr_len == 20 && ip.ttl == 64);
    /* Ethernet padding beyond total_len is tolerated. */
    CHECK("ipv4 padding tolerated",
          netp_ipv4_parse(pkt, (uint32_t)total + 0, &ip) == 0);
    uint8_t padded[sizeof(pkt) + 10];
    memcpy(padded, pkt, (size_t)total);
    memset(padded + total, 0, 10);
    CHECK("ipv4 trailing pad ignored",
          netp_ipv4_parse(padded, (uint32_t)total + 10, &ip) == 0
          && ip.payload_len == 95);
    CHECK("ipv4 truncated", netp_ipv4_parse(pkt, 19, &ip) == -1);
    CHECK("ipv4 total>len", netp_ipv4_parse(pkt, 60, &ip) == -1);

    uint8_t bad[sizeof(pkt)];
    memcpy(bad, pkt, (size_t)total);
    bad[8] ^= 0xFF; /* TTL flip breaks header checksum */
    CHECK("ipv4 bad checksum", netp_ipv4_parse(bad, (uint32_t)total, &ip)
                               == -1);
    memcpy(bad, pkt, (size_t)total);
    bad[0] = 0x65; /* version 6 */
    netp_wr16(bad + 10, 0);
    netp_wr16(bad + 10, netp_checksum(bad, 20));
    CHECK("ipv4 version 6 rejected",
          netp_ipv4_parse(bad, (uint32_t)total, &ip) == -1);
    memcpy(bad, pkt, (size_t)total);
    bad[0] = 0x44; /* IHL 4 */
    netp_wr16(bad + 10, 0);
    netp_wr16(bad + 10, netp_checksum(bad, 20));
    CHECK("ipv4 ihl 4 rejected",
          netp_ipv4_parse(bad, (uint32_t)total, &ip) == -1);
    /* Fragments: MF set, and nonzero offset. Both -> -2 (drop). */
    memcpy(bad, pkt, (size_t)total);
    netp_wr16(bad + 6, 0x2000);
    netp_wr16(bad + 10, 0);
    netp_wr16(bad + 10, netp_checksum(bad, 20));
    CHECK("ipv4 MF fragment dropped",
          netp_ipv4_parse(bad, (uint32_t)total, &ip) == -2);
    memcpy(bad, pkt, (size_t)total);
    netp_wr16(bad + 6, 0x0001);
    netp_wr16(bad + 10, 0);
    netp_wr16(bad + 10, netp_checksum(bad, 20));
    CHECK("ipv4 offset fragment dropped",
          netp_ipv4_parse(bad, (uint32_t)total, &ip) == -2);
    /* Header with options (IHL 6) parses, payload offset shifts. */
    uint8_t opt[24 + 4];
    memset(opt, 0, sizeof(opt));
    opt[0] = 0x46;
    netp_wr16(opt + 2, sizeof(opt));
    netp_wr16(opt + 6, 0x4000);
    opt[8] = 64; opt[9] = NETP_IP_PROTO_ICMP;
    netp_wr32(opt + 12, IP(10,0,2,2));
    netp_wr32(opt + 16, IP(10,0,2,15));
    opt[20] = 1; opt[21] = 1; opt[22] = 1; opt[23] = 0; /* NOPs + EOL */
    netp_wr16(opt + 10, netp_checksum(opt, 24));
    CHECK("ipv4 options header", netp_ipv4_parse(opt, sizeof(opt), &ip) == 0
          && ip.hdr_len == 24 && ip.payload_off == 24
          && ip.payload_len == 4);
    CHECK("ipv4 build small cap",
          netp_ipv4_build(pkt, 30, IP(1,2,3,4), IP(5,6,7,8), 1, 1,
                          payload, sizeof(payload)) == -1);
}

static void test_icmp_udp(void)
{
    uint8_t msg[64];
    static const uint8_t data[] = "tushi-ping";
    int len = netp_icmp_echo_build(msg, sizeof(msg), NETP_ICMP_ECHO_REQUEST,
                                   0x1234, 7, data, sizeof(data) - 1);
    CHECK("icmp build len", len == 8 + 10);
    netp_icmp_t icmp;
    CHECK("icmp roundtrip", netp_icmp_parse(msg, (uint32_t)len, &icmp) == 0
          && icmp.type == NETP_ICMP_ECHO_REQUEST && icmp.id == 0x1234
          && icmp.seq == 7 && icmp.payload_len == 10
          && memcmp(msg + icmp.payload_off, data, 10) == 0);
    msg[10] ^= 1;
    CHECK("icmp bad checksum", netp_icmp_parse(msg, (uint32_t)len, &icmp)
                               == -1);
    CHECK("icmp truncated", netp_icmp_parse(msg, 7, &icmp) == -1);

    uint32_t src = IP(10,0,2,15), dst = IP(10,0,2,3);
    len = netp_udp_build(msg, sizeof(msg), src, dst, 49152, 53,
                         data, sizeof(data) - 1);
    CHECK("udp build len", len == 8 + 10);
    netp_udp_t udp;
    CHECK("udp roundtrip", netp_udp_parse(msg, (uint32_t)len, src, dst,
                                          &udp) == 0
          && udp.src_port == 49152 && udp.dst_port == 53
          && udp.payload_len == 10);
    CHECK("udp checksum nonzero on wire", netp_rd16(msg + 6) != 0);
    CHECK("udp wrong dst fails csum",
          netp_udp_parse(msg, (uint32_t)len, src, IP(10,0,2,2), &udp) == -1);
    uint8_t bad[64];
    memcpy(bad, msg, (size_t)len);
    bad[12] ^= 1;
    CHECK("udp bad checksum", netp_udp_parse(bad, (uint32_t)len, src, dst,
                                             &udp) == -1);
    memcpy(bad, msg, (size_t)len);
    netp_wr16(bad + 6, 0); /* zero checksum: legal for IPv4 */
    CHECK("udp zero checksum accepted",
          netp_udp_parse(bad, (uint32_t)len, src, dst, &udp) == 0);
    memcpy(bad, msg, (size_t)len);
    netp_wr16(bad + 4, 7); /* length below header */
    CHECK("udp len too small", netp_udp_parse(bad, (uint32_t)len, src, dst,
                                              &udp) == -1);
    memcpy(bad, msg, (size_t)len);
    netp_wr16(bad + 4, 600); /* length beyond buffer */
    CHECK("udp len beyond buffer",
          netp_udp_parse(bad, (uint32_t)len, src, dst, &udp) == -1);
    CHECK("udp truncated", netp_udp_parse(msg, 7, src, dst, &udp) == -1);
}

static void test_dhcp(void)
{
    static const uint8_t mac[6] = { 0x52, 0x54, 0, 0x12, 0x34, 0x56 };
    uint8_t msg[NETP_DHCP_MIN_LEN];
    int len = netp_dhcp_build(msg, sizeof(msg), NETP_DHCP_DISCOVER,
                              0xDEADBEEF, mac, 0, 0);
    CHECK("dhcp discover len 300", len == 300);
    CHECK("dhcp discover fields", msg[0] == 1 && msg[1] == 1 && msg[2] == 6
          && netp_rd32(msg + 4) == 0xDEADBEEF
          && netp_rd16(msg + 10) == 0x8000
          && memcmp(msg + 28, mac, 6) == 0
          && netp_rd32(msg + 236) == 0x63825363u);
    /* Options: 53=DISCOVER then parameter request list, then end. */
    CHECK("dhcp discover options", msg[240] == 53 && msg[241] == 1
          && msg[242] == NETP_DHCP_DISCOVER && msg[243] == 55);
    len = netp_dhcp_build(msg, sizeof(msg), NETP_DHCP_REQUEST, 0xDEADBEEF,
                          mac, IP(10,0,2,15), IP(10,0,2,2));
    CHECK("dhcp request options", len == 300 && msg[242] == NETP_DHCP_REQUEST
          && msg[243] == 50 && netp_rd32(msg + 245) == IP(10,0,2,15)
          && msg[249] == 54 && netp_rd32(msg + 251) == IP(10,0,2,2));
    CHECK("dhcp build small cap",
          netp_dhcp_build(msg, 299, NETP_DHCP_DISCOVER, 1, mac, 0, 0) == -1);

    /* Synthetic slirp-style OFFER. */
    uint8_t offer[340];
    memset(offer, 0, sizeof(offer));
    offer[0] = 2; offer[1] = 1; offer[2] = 6;
    netp_wr32(offer + 4, 0xDEADBEEF);
    netp_wr32(offer + 16, IP(10,0,2,15)); /* yiaddr */
    memcpy(offer + 28, mac, 6);
    netp_wr32(offer + 236, 0x63825363u);
    uint32_t pos = 240;
    offer[pos++] = 53; offer[pos++] = 1; offer[pos++] = NETP_DHCP_OFFER;
    offer[pos++] = 54; offer[pos++] = 4;
    netp_wr32(offer + pos, IP(10,0,2,2)); pos += 4;
    offer[pos++] = 51; offer[pos++] = 4;
    netp_wr32(offer + pos, 86400); pos += 4;
    offer[pos++] = 1; offer[pos++] = 4;
    netp_wr32(offer + pos, IP(255,255,255,0)); pos += 4;
    offer[pos++] = 3; offer[pos++] = 4;
    netp_wr32(offer + pos, IP(10,0,2,2)); pos += 4;
    offer[pos++] = 6; offer[pos++] = 8; /* two DNS servers: first wins */
    netp_wr32(offer + pos, IP(10,0,2,3)); pos += 4;
    netp_wr32(offer + pos, IP(8,8,8,8)); pos += 4;
    offer[pos++] = 0; /* pad */
    offer[pos++] = 99; offer[pos++] = 3; /* unknown option skipped */
    offer[pos++] = 1; offer[pos++] = 2; offer[pos++] = 3;
    offer[pos++] = 255;
    netp_dhcp_t parsed;
    CHECK("dhcp offer parse", netp_dhcp_parse(offer, pos, &parsed) == 0
          && parsed.msg_type == NETP_DHCP_OFFER
          && parsed.xid == 0xDEADBEEF && parsed.yiaddr == IP(10,0,2,15)
          && parsed.subnet == IP(255,255,255,0)
          && parsed.gateway == IP(10,0,2,2)
          && parsed.dns == IP(10,0,2,3)
          && parsed.server_id == IP(10,0,2,2)
          && parsed.lease == 86400
          && netp_mac_eq(parsed.chaddr, mac));

    uint8_t bad[340];
    memcpy(bad, offer, pos);
    bad[0] = 1; /* BOOTREQUEST is not a reply */
    CHECK("dhcp request not parsed as reply",
          netp_dhcp_parse(bad, pos, &parsed) == -1);
    memcpy(bad, offer, pos);
    netp_wr32(bad + 236, 0x12345678u);
    CHECK("dhcp bad magic", netp_dhcp_parse(bad, pos, &parsed) == -1);
    memcpy(bad, offer, pos);
    bad[241] = 2; /* msg-type option with length 2 */
    CHECK("dhcp msg-type bad len", netp_dhcp_parse(bad, pos, &parsed) == -1);
    /* Option claiming more bytes than remain. */
    memcpy(bad, offer, pos);
    bad[240] = 1; bad[241] = 200;
    CHECK("dhcp option overrun", netp_dhcp_parse(bad, 250, &parsed) == -1);
    /* No msg-type option at all. */
    memset(bad, 0, sizeof(bad));
    bad[0] = 2; bad[1] = 1; bad[2] = 6;
    netp_wr32(bad + 236, 0x63825363u);
    bad[240] = 255;
    CHECK("dhcp missing msg-type", netp_dhcp_parse(bad, 300, &parsed) == -1);
    CHECK("dhcp truncated", netp_dhcp_parse(offer, 239, &parsed) == -1);
}

static void test_dns(void)
{
    uint8_t q[512];
    int len = netp_dns_build_query(q, sizeof(q), 0xBEEF, "example.com");
    /* header 12 + (7+1)+(3+1)+1 root + 4 = 29 */
    CHECK("dns query len", len == 29);
    CHECK("dns query fields", netp_rd16(q) == 0xBEEF
          && netp_rd16(q + 2) == 0x0100 && netp_rd16(q + 4) == 1
          && q[12] == 7 && memcmp(q + 13, "example", 7) == 0
          && q[20] == 3 && memcmp(q + 21, "com", 3) == 0
          && q[24] == 0 && netp_rd16(q + 25) == 1
          && netp_rd16(q + 27) == 1);
    CHECK("dns query trailing dot",
          netp_dns_build_query(q, sizeof(q), 1, "example.com.") == 29);
    CHECK("dns query bad names",
          netp_dns_build_query(q, sizeof(q), 1, "") == -1
          && netp_dns_build_query(q, sizeof(q), 1, ".example.com") == -1
          && netp_dns_build_query(q, sizeof(q), 1, "exa mple.com") == -1
          && netp_dns_build_query(q, sizeof(q), 1, "a..b") == -1
          && netp_dns_build_query(q, sizeof(q), 1, NULL) == -1);
    char long_label[70];
    memset(long_label, 'a', 64);
    memcpy(long_label + 64, ".com", 5);
    CHECK("dns query label too long",
          netp_dns_build_query(q, sizeof(q), 1, long_label) == -1);

    /* Response: question + CNAME answer + A answer, both names
     * compressed pointers to the question name at offset 12. */
    uint8_t resp[256];
    memset(resp, 0, sizeof(resp));
    netp_wr16(resp, 0xBEEF);
    netp_wr16(resp + 2, 0x8180); /* QR RD RA, rcode 0 */
    netp_wr16(resp + 4, 1);      /* qd */
    netp_wr16(resp + 6, 2);      /* an */
    uint32_t pos = 12;
    resp[pos++] = 7; memcpy(resp + pos, "example", 7); pos += 7;
    resp[pos++] = 3; memcpy(resp + pos, "com", 3); pos += 3;
    resp[pos++] = 0;
    netp_wr16(resp + pos, 1); pos += 2;
    netp_wr16(resp + pos, 1); pos += 2;
    /* answer 1: CNAME -> pointer to itself-ish target (offset 12) */
    resp[pos++] = 0xC0; resp[pos++] = 0x0C;
    netp_wr16(resp + pos, 5); pos += 2;   /* type CNAME */
    netp_wr16(resp + pos, 1); pos += 2;
    netp_wr32(resp + pos, 300); pos += 4; /* ttl */
    netp_wr16(resp + pos, 2); pos += 2;   /* rdlen */
    resp[pos++] = 0xC0; resp[pos++] = 0x0C;
    /* answer 2: A 93.184.216.34 */
    resp[pos++] = 0xC0; resp[pos++] = 0x0C;
    netp_wr16(resp + pos, 1); pos += 2;
    netp_wr16(resp + pos, 1); pos += 2;
    netp_wr32(resp + pos, 300); pos += 4;
    netp_wr16(resp + pos, 4); pos += 2;
    netp_wr32(resp + pos, IP(93,184,216,34)); pos += 4;
    uint32_t ip = 0;
    CHECK("dns response compression + cname skip",
          netp_dns_parse_response(resp, pos, 0xBEEF, &ip) == 0
          && ip == IP(93,184,216,34));
    CHECK("dns wrong id", netp_dns_parse_response(resp, pos, 0x1234, &ip)
                          == -1);
    uint8_t bad[256];
    memcpy(bad, resp, pos);
    netp_wr16(bad + 2, 0x8183); /* NXDOMAIN */
    CHECK("dns nxdomain is -2",
          netp_dns_parse_response(bad, pos, 0xBEEF, &ip) == -2);
    memcpy(bad, resp, pos);
    netp_wr16(bad + 2, 0x8380); /* TC set */
    CHECK("dns truncated flag rejected",
          netp_dns_parse_response(bad, pos, 0xBEEF, &ip) == -1);
    memcpy(bad, resp, pos);
    netp_wr16(bad + 2, 0x0100); /* QR clear: a query, not response */
    CHECK("dns query not response",
          netp_dns_parse_response(bad, pos, 0xBEEF, &ip) == -1);
    /* Answer name pointer pointing at itself: loop must be refused. */
    memcpy(bad, resp, pos);
    uint32_t ans1 = 12 + 13 + 4; /* first answer offset */
    bad[ans1] = 0xC0;
    bad[ans1 + 1] = (uint8_t)ans1;
    CHECK("dns pointer loop rejected",
          netp_dns_parse_response(bad, pos, 0xBEEF, &ip) == -1);
    /* Forward pointer. */
    memcpy(bad, resp, pos);
    bad[ans1] = 0xC0;
    bad[ans1 + 1] = (uint8_t)(ans1 + 10);
    CHECK("dns forward pointer rejected",
          netp_dns_parse_response(bad, pos, 0xBEEF, &ip) == -1);
    /* rdlen overrunning the packet. */
    CHECK("dns truncated answer",
          netp_dns_parse_response(resp, pos - 2, 0xBEEF, &ip) == -1);
    /* skip_name directly: plain, compressed, reserved label type. */
    CHECK("dns skip plain name",
          netp_dns_skip_name(resp, pos, 12) == 12 + 13);
    CHECK("dns skip compressed name",
          netp_dns_skip_name(resp, pos, ans1) == (int)ans1 + 2);
    bad[12] = 0x40; /* reserved label type */
    CHECK("dns skip reserved label",
          netp_dns_skip_name(bad, pos, 12) == -1);
    bad[12] = 63; /* label longer than packet */
    CHECK("dns skip label overrun",
          netp_dns_skip_name(bad, 20, 12) == -1);
}

static void test_tcp(void)
{
    uint32_t src = IP(10,0,2,15), dst = IP(93,184,216,34);
    uint8_t seg[128];
    int len = netp_tcp_build(seg, sizeof(seg), src, dst, 49152, 80,
                             1000, 0, NETP_TCP_SYN, 65535, 1460, NULL, 0);
    CHECK("tcp syn len with mss option", len == 24);
    netp_tcp_t tcp;
    CHECK("tcp syn roundtrip", netp_tcp_parse(seg, (uint32_t)len, src, dst,
                                              &tcp) == 0
          && tcp.src_port == 49152 && tcp.dst_port == 80
          && tcp.seq == 1000 && tcp.ack == 0
          && tcp.flags == NETP_TCP_SYN && tcp.window == 65535
          && tcp.mss == 1460 && tcp.payload_len == 0);
    static const uint8_t http[] = "GET / HTTP/1.0\r\n\r\n";
    len = netp_tcp_build(seg, sizeof(seg), src, dst, 49152, 80,
                         1001, 5001, NETP_TCP_PSH | NETP_TCP_ACK, 4096, 0,
                         http, sizeof(http) - 1);
    CHECK("tcp data len", len == 20 + 18);
    CHECK("tcp data roundtrip", netp_tcp_parse(seg, (uint32_t)len, src, dst,
                                               &tcp) == 0
          && tcp.seq == 1001 && tcp.ack == 5001 && tcp.mss == 0
          && tcp.payload_len == 18
          && memcmp(seg + tcp.payload_off, http, 18) == 0);
    uint8_t bad[128];
    memcpy(bad, seg, (size_t)len);
    bad[25] ^= 1;
    CHECK("tcp bad checksum", netp_tcp_parse(bad, (uint32_t)len, src, dst,
                                             &tcp) == -1);
    CHECK("tcp wrong peer fails csum",
          netp_tcp_parse(seg, (uint32_t)len, src, IP(1,2,3,4), &tcp) == -1);
    memcpy(bad, seg, (size_t)len);
    bad[12] = 0x40; /* data offset 4 */
    netp_wr16(bad + 16, 0);
    netp_wr16(bad + 16, netp_l4_checksum(src, dst, NETP_IP_PROTO_TCP,
                                         bad, (uint32_t)len));
    CHECK("tcp data offset too small",
          netp_tcp_parse(bad, (uint32_t)len, src, dst, &tcp) == -1);
    memcpy(bad, seg, (size_t)len);
    bad[12] = 0xF0; /* data offset 15 > segment */
    netp_wr16(bad + 16, 0);
    netp_wr16(bad + 16, netp_l4_checksum(src, dst, NETP_IP_PROTO_TCP,
                                         bad, (uint32_t)len));
    CHECK("tcp data offset beyond segment",
          netp_tcp_parse(bad, (uint32_t)len, src, dst, &tcp) == -1);
    /* Options: NOP, NOP, MSS 1200, EOL padding to 28-byte header. */
    uint8_t opt[28];
    memset(opt, 0, sizeof(opt));
    netp_wr16(opt, 80); netp_wr16(opt + 2, 49152);
    netp_wr32(opt + 4, 5000); netp_wr32(opt + 8, 1001);
    opt[12] = 0x70; /* offset 7 */
    opt[13] = NETP_TCP_SYN | NETP_TCP_ACK;
    netp_wr16(opt + 14, 8192);
    opt[20] = 1; opt[21] = 1; opt[22] = 2; opt[23] = 4;
    netp_wr16(opt + 24, 1200);
    opt[26] = 0; opt[27] = 0;
    netp_wr16(opt + 16, netp_l4_checksum(dst, src, NETP_IP_PROTO_TCP,
                                         opt, sizeof(opt)));
    CHECK("tcp options nop+mss parse",
          netp_tcp_parse(opt, sizeof(opt), dst, src, &tcp) == 0
          && tcp.mss == 1200 && tcp.hdr_len == 28);
    opt[23] = 60; /* option length overruns header */
    netp_wr16(opt + 16, 0);
    netp_wr16(opt + 16, netp_l4_checksum(dst, src, NETP_IP_PROTO_TCP,
                                         opt, sizeof(opt)));
    CHECK("tcp option overrun rejected",
          netp_tcp_parse(opt, sizeof(opt), dst, src, &tcp) == -1);
    CHECK("tcp truncated", netp_tcp_parse(seg, 19, src, dst, &tcp) == -1);
}

static void test_virtio_net_layout(void)
{
    CHECK("virtio net hdr size 10",
          sizeof(virtio_net_hdr_t) == VIRTIO_NET_HDR_SIZE);
    CHECK("virtio net hdr offsets",
          offsetof(virtio_net_hdr_t, flags) == 0
          && offsetof(virtio_net_hdr_t, gso_type) == 1
          && offsetof(virtio_net_hdr_t, hdr_len) == 2
          && offsetof(virtio_net_hdr_t, gso_size) == 4
          && offsetof(virtio_net_hdr_t, csum_start) == 6
          && offsetof(virtio_net_hdr_t, csum_offset) == 8);
    CHECK("virtio net desc size 16", sizeof(vnet_desc_t) == 16);
    CHECK("virtio net queue pages q0", virtio_net_queue_pages(0) == 0);
    CHECK("virtio net queue pages q32", virtio_net_queue_pages(32) == 2);
    CHECK("virtio net queue pages q256", virtio_net_queue_pages(256) == 3);
    CHECK("virtio net queue pages q1024",
          virtio_net_queue_pages(1024) == 8);
    CHECK("virtio net buf holds max frame",
          VIRTIO_NET_BUF_SIZE >= VIRTIO_NET_HDR_SIZE + VIRTIO_NET_MAX_FRAME);
}

/* Feed every truncation and a batch of deterministic corruptions of
 * a valid packet to every parser: the only assertion is "no crash,
 * no OOB" (ASan/UBSan are the judges). */
static void test_malformed_never_crashes(void)
{
    uint8_t frame[NETP_MAX_FRAME];
    static const uint8_t mac[6] = { 0x52, 0x54, 0, 0x12, 0x34, 0x56 };
    uint8_t seg[64];
    int slen = netp_tcp_build(seg, sizeof(seg), IP(10,0,2,15),
                              IP(10,0,2,2), 49152, 80, 1, 1,
                              NETP_TCP_PSH | NETP_TCP_ACK, 1024, 0,
                              (const uint8_t *)"hello", 5);
    int ilen = netp_ipv4_build(frame + 14, sizeof(frame) - 14,
                               IP(10,0,2,15), IP(10,0,2,2),
                               NETP_IP_PROTO_TCP, 1, seg, (uint32_t)slen);
    netp_eth_build(frame, sizeof(frame), mac, mac, NETP_ETHERTYPE_IPV4);
    uint32_t total = 14u + (uint32_t)ilen;

    netp_eth_t eth; netp_arp_t arp; netp_ipv4_t ip; netp_icmp_t icmp;
    netp_udp_t udp; netp_tcp_t tcp; netp_dhcp_t dhcp; uint32_t dns_ip;
    uint8_t work[NETP_MAX_FRAME];
    uint32_t rng = 0x12345678u;
    for (uint32_t trial = 0; trial < 4000; trial++) {
        memcpy(work, frame, total);
        uint32_t len = total;
        if (trial < total) {
            len = trial; /* every truncation */
        } else {
            rng = rng * 1664525u + 1013904223u;
            uint32_t flips = 1u + (rng >> 24) % 8u;
            for (uint32_t f = 0; f < flips; f++) {
                rng = rng * 1664525u + 1013904223u;
                work[(rng >> 8) % total] ^= (uint8_t)(rng >> 24);
            }
            rng = rng * 1664525u + 1013904223u;
            len = (rng >> 8) % (total + 1u);
        }
        (void)netp_eth_parse(work, len, &eth);
        if (len >= 14) {
            (void)netp_arp_parse(work + 14, len - 14, &arp);
            (void)netp_ipv4_parse(work + 14, len - 14, &ip);
            (void)netp_icmp_parse(work + 14, len - 14, &icmp);
            (void)netp_udp_parse(work + 14, len - 14, IP(10,0,2,15),
                                 IP(10,0,2,2), &udp);
            (void)netp_tcp_parse(work + 14, len - 14, IP(10,0,2,15),
                                 IP(10,0,2,2), &tcp);
            (void)netp_dhcp_parse(work + 14, len - 14, &dhcp);
            (void)netp_dns_parse_response(work + 14, len - 14, 0xBEEF,
                                          &dns_ip);
            (void)netp_dns_skip_name(work, len, 12);
        }
    }
    CHECK("malformed inputs never crash parsers", 1);
}

static void test_m17_unreach_ttl(void)
{
    /* IPv4 build_ex carries socket IP_TTL/IP_TOS. */
    uint8_t pkt[64];
    int total = netp_ipv4_build_ex(pkt, sizeof(pkt), IP(10,0,2,15),
                                   IP(10,0,2,2), 17, 7,
                                   (const uint8_t *)"hi", 2, 99, 0xB8);
    CHECK("ipv4 build_ex ttl/tos",
          total == 22 && pkt[8] == 99 && pkt[1] == 0xB8 &&
          netp_checksum(pkt, 20) == 0);
    /* ICMP port-unreachable quoting a UDP packet round-trips. */
    uint8_t udp_pkt[64];
    int ulen = netp_udp_build(udp_pkt + 20, sizeof(udp_pkt) - 20,
                              IP(10,0,2,15), IP(10,0,2,2),
                              49152, 59996,
                              (const uint8_t *)"x", 1);
    int ilen = netp_ipv4_build(udp_pkt, sizeof(udp_pkt),
                               IP(10,0,2,15), IP(10,0,2,2), 17, 9,
                               udp_pkt + 20, (uint32_t)ulen);
    uint8_t icmp_pkt[64];
    int clen = netp_icmp_unreach_build(icmp_pkt, sizeof(icmp_pkt),
                                       NETP_ICMP_PORT_UNREACH,
                                       udp_pkt, (uint32_t)ilen);
    netp_icmp_unreach_t un;
    CHECK("icmp unreach build/parse round-trip",
          clen == 8 + 28 &&
          netp_icmp_unreach_parse(icmp_pkt, (uint32_t)clen,
                                  &un) == 0 &&
          un.code == 3 && un.proto == 17 &&
          un.src == IP(10,0,2,15) && un.dst == IP(10,0,2,2) &&
          un.src_port == 49152 && un.dst_port == 59996);
    icmp_pkt[10] ^= 0xFF; /* corrupt quoted header: csum fails */
    CHECK("icmp unreach bad checksum rejected",
          netp_icmp_unreach_parse(icmp_pkt, (uint32_t)clen,
                                  &un) != 0);
    CHECK("icmp unreach truncated rejected",
          netp_icmp_unreach_parse(icmp_pkt, 20, &un) != 0);
}

int main(void)
{
    test_checksum();
    test_ipv4_text();
    test_eth_arp();
    test_ipv4();
    test_icmp_udp();
    test_dhcp();
    test_dns();
    test_tcp();
    test_virtio_net_layout();
    test_m17_unreach_ttl();
    test_malformed_never_crashes();
    printf("%d PASS / %d FAIL / 0 SKIP\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
