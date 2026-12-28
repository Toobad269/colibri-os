/* netconf -- the network settings file /system/net.conf
     netconf               show it, with line numbers
     netconf check         what in it is not understood
     netconf add ...       checks a line, e.g.  netconf add dns 9.9.9.9
   The file comes from config/net.conf when Colibri is built: it never
   changes while Colibri runs. The words are explained in that file. */
#include "netconf.h"

int main(int argc, char **argv) {
    static char lines[512][256];
    int n;
    cmd_start(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "check")) {
        NetSetup s;
        netconf_read(&s, 1);
        if (!s.bad) printf("fine: %d rules\n", s.nrules);
        return s.bad ? 1 : 0;
    }
    if (argc > 2 && !strcmp(argv[1], "add")) return netconf_add(argc - 2, argv + 2);
    if (argc > 1) { fail("netconf | netconf check | netconf add LINE  (checks a line for config/net.conf)"); return 2; }
    n = netconf_lines(lines, 512);
    if (!n) { printf("%s is empty: the built-in settings count\n", NETCONF_PATH); return 0; }
    for (int i = 0; i < n; i++) {
        int comment = lines[i][0] == '#' || !lines[i][0];
        printf("%s%3d  %s%s\n", comment ? col(C_DIM) : "", i + 1, lines[i], comment ? col(C_OFF) : "");
    }
    return 0;
}
