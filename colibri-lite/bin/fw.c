/* fw -- the firewall
     fw                      what is in effect: both sides and every rule
     fw log                  the last things that tried to come in
     fw allow ... / fw deny ...   checks a rule, e.g.  fw allow outside tcp 22 from 203.0.113.0/24
   Rules count from the top; the first that fits decides. They are set in
   config/net.conf before building -- never while Colibri runs. */
#include "netconf.h"

int main(int argc, char **argv) {
    CNetConf c;
    CFwRule r[64];
    CNetInfo info;
    int n;
    cmd_start(argc, argv);
    if (argc > 1 && (!strcmp(argv[1], "allow") || !strcmp(argv[1], "deny"))) return netconf_add(argc - 1, argv + 1);
    if (argc > 1 && !strcmp(argv[1], "log")) {
        CFwEvent e[64];
        n = c_net_table(C_NT_LOG, e, 64);
        if (n <= 0) { printf("nothing tried to come in yet\n"); return 0; }
        for (int i = 0; i < n; i++) {
            long s = (long)(e[i].when_ms / 1000);
            char what[16];
            if (e[i].proto == 1) snprintf(what, sizeof(what), "ping");
            else snprintf(what, sizeof(what), "%s %u", e[i].proto == 6 ? "tcp" : "udp", e[i].port);
            printf("%3ld:%02ld:%02ld  %s%-4s%s  %-16s %-10s %s\n", s / 3600, s / 60 % 60, s % 60,
                   e[i].allowed ? col(C_OK) : col(C_WARN), e[i].allowed ? "in" : "kept", col(C_OFF), c_ip_text(e[i].ip),
                   what, e[i].zone ? "(outside)" : "(local)");
        }
        printf("%s(time since the start; 'kept' = kept out)%s\n", col(C_DIM), col(C_OFF));
        return 0;
    }
    if (argc > 1) { fail("fw | fw log | fw allow ... | fw deny ...  (allow/deny check a rule for config/net.conf)"); return 2; }
    c_net_table(C_NT_CONF, &c, 1);
    c_net_info(&info);
    n = c_net_table(C_NT_RULES, r, 64);
    printf("this card, %s, is on the %s%s%s side\n", info.card[0] ? info.card : "none", col(C_FOLDER),
           info.zone ? "outside" : "local", col(C_OFF));
    printf("  local side    %s when no rule fits%s\n", c.allow_local ? "open" : "closed", c.stealth_local ? ", invisible" : "");
    printf("  outside side  %s when no rule fits%s\n", c.allow_outside ? "open" : "closed", c.stealth_outside ? ", invisible" : "");
    printf("  sides         cable %s, WiFi %s, LTE %s\n", c.zone_cable ? "outside" : "local", c.zone_wifi ? "outside" : "local",
           c.zone_lte ? "outside" : "local");
    if (n <= 0) printf("no rules\n");
    for (int i = 0; i < n; i++) {
        char t[128];
        netconf_rule_text(&r[i], t, sizeof(t));
        printf("%3d  %s%s%s\n", i + 1, r[i].allow ? col(C_OK) : col(C_WARN), t, col(C_OFF));
    }
    printf("%s%llu kept out since the start%s\n", col(C_DIM), info.blocked, col(C_OFF));
    return 0;
}
