/* host NAME -- the address of a name (also: nslookup) */
#include "nethelp.h"

int main(int argc, char **argv) {
    int bad = 0;
    cmd_start(argc, argv);
    if (argc < 2) { fail("which name? e.g. host example.com"); return 2; }
    for (int i = 1; i < argc; i++) {
        unsigned ip;
        if (!net_resolve(argv[i], &ip)) { bad = 1; continue; }
        printf("%s has address %s\n", argv[i], c_ip_text(ip));
    }
    return bad;
}
