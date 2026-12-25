/* netinfo — show M9 network state (real DHCP lease values).
 * Usage: netinfo [ping]  (ping = ICMP echo to the gateway) */
#include "tushi.h"

static void print_ip(const char *label, uint32_t ip)
{
    printf("%s %u.%u.%u.%u\n", label, (ip >> 24) & 0xff,
           (ip >> 16) & 0xff, (ip >> 8) & 0xff, ip & 0xff);
}

int main(int argc, char **argv)
{
    tushi_net_info_t ni;
    if (net_info(&ni) != 0) {
        printf("NETINFO-FAIL\n");
        return 1;
    }
    printf("mac %x:%x:%x:%x:%x:%x link=%u\n", ni.mac[0], ni.mac[1],
           ni.mac[2], ni.mac[3], ni.mac[4], ni.mac[5], ni.link_up);
    print_ip("ip", ni.ip);
    print_ip("gateway", ni.gateway);
    print_ip("dns", ni.dns);
    print_ip("netmask", ni.netmask);
    printf("rx=%llu tx=%llu\n", (unsigned long long)ni.rx_packets,
           (unsigned long long)ni.tx_packets);
    if (argc > 1 && strcmp(argv[1], "ping") == 0) {
        if (ni.gateway == 0 || net_ping(ni.gateway) != 0) {
            printf("PING-FAIL\n");
            return 1;
        }
        printf("PING-OK\n");
    }
    printf("NETINFO-OK\n");
    return 0;
}
