/* ip -- this computer in the network
     ip            card, address, router, name server, side (zone)
     ip neigh      who in the local network we know (address -> card number)
     ip route      where packets go */
#include "nethelp.h"

int main(int argc, char **argv) {
    CNetInfo n;
    const char *what = argc > 1 ? argv[1] : "";
    static const char *state[] = { "no network card", "no cable / not connected", "getting an address", "connected" };
    cmd_start(argc, argv);
    c_net_info(&n);
    if (!strcmp(what, "neigh") || !strcmp(what, "n") || !strcmp(prog, "arp")) {
        CNetNeigh t[16];
        int k = c_net_table(C_NT_NEIGH, t, 16);
        if (k <= 0) { printf("nobody known yet\n"); return 0; }
        for (int i = 0; i < k; i++)
            printf("%-16s %02x:%02x:%02x:%02x:%02x:%02x  %s%us ago%s\n", c_ip_text(t[i].ip), t[i].mac[0], t[i].mac[1], t[i].mac[2],
                   t[i].mac[3], t[i].mac[4], t[i].mac[5], col(C_DIM), t[i].age_ms / 1000, col(C_OFF));
        return 0;
    }
    if (!strcmp(what, "route") || !strcmp(what, "r")) {
        if (n.state != 3) { printf("not connected\n"); return 0; }
        printf("%s/%d  directly (local network)\n", c_ip_text(n.ip & n.mask), mask_bits(n.mask));
        if (n.gateway) printf("everything else  via %s\n", c_ip_text(n.gateway));
        return 0;
    }
    if (*what) { fail("unknown: %s (ip, ip neigh, ip route)", what); return 2; }
    printf("%s%s%s  %s\n", col(C_FOLDER), n.card[0] ? n.card : "-", col(C_OFF), state[n.state & 3]);
    printf("  side      %s\n", n.zone == C_ZONE_OUTSIDE ? "outside (strict firewall)" : "local");
    printf("  card      %02x:%02x:%02x:%02x:%02x:%02x%s\n", n.mac[0], n.mac[1], n.mac[2], n.mac[3], n.mac[4], n.mac[5], n.wifi ? "  (WiFi)" : "");
    if (n.state == 3) {
        printf("  address   %s/%d\n", c_ip_text(n.ip), mask_bits(n.mask));
        printf("  router    %s\n", c_ip_text(n.gateway));
        printf("  names     %s\n", c_ip_text(n.dns));
    }
    printf("  packets   %llu in, %llu out, %llu kept out by the firewall\n", n.rx, n.tx, n.blocked);
    return 0;
}
