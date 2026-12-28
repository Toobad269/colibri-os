/* dig -- ask a name server, and see its whole answer

     dig NAME                 the addresses (A)
     dig NAME TYPE            A AAAA MX TXT NS CNAME SOA PTR SRV CAA ANY
     dig -x 1.2.3.4           which name belongs to an address (PTR)
     dig NAME TYPE @SERVER    ask this name server instead of the usual one

   (host / nslookup only give the address; dig shows every record, how long it may be
   kept (TTL) and how long the answer took.) */
#include "nethelp.h"
#include "dns.h"

int main(int argc, char **argv) {
    const char *name = 0, *tname = "A", *server = 0;
    char rev[80];
    unsigned srv;
    int type;
    DnsAnswer a;
    cmd_start(argc, argv);
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '@') server = argv[i] + 1;
        else if (!strcmp(argv[i], "-x") && i + 1 < argc) {
            unsigned ip, m;
            if (!c_parse_ip(argv[++i], &ip, &m)) { fail("-x needs an address like 1.2.3.4"); return 2; }
            snprintf(rev, sizeof(rev), "%u.%u.%u.%u.in-addr.arpa", ip & 255, ip >> 8 & 255, ip >> 16 & 255, ip >> 24);
            name = rev; tname = "PTR";
        } else if (!name) name = argv[i];
        else tname = argv[i];
    }
    if (!name) { fail("dig NAME [TYPE] [@SERVER]  |  dig -x ADDRESS"); return 2; }
    if ((type = dns_type_number(tname)) < 0) { fail("unknown type %s (A AAAA MX TXT NS CNAME SOA PTR SRV CAA ANY)", tname); return 2; }
    if (server) { if (!net_resolve(server, &srv)) return 2; }
    else {
        CNetInfo ni;
        if (c_net_info(&ni) < 0 || !ni.dns) { fail("no name server known (no network?)"); return 1; }
        srv = ni.dns;
    }
    if (dns_query(srv, name, type, &a) < 0) { fail("no answer from %s", c_ip_text(srv)); return 1; }
    printf("%s;; %s %s from %s in %d ms -- %s%s%s\n", col(C_DIM), name, dns_type_name(type), c_ip_text(srv), a.ms,
           dns_rcode_text(a.rcode), a.truncated ? ", cut short (too long for UDP)" : "", col(C_OFF));
    for (int i = 0; i < a.n; i++) {
        DnsRecord *r = &a.rec[i];
        printf("%s%-32s %s%6u %-5s %s%s\n", r->section ? col(C_DIM) : "", r->name, r->section ? "" : col(C_DIM), r->ttl,
               dns_type_name(r->type), r->section ? "" : col(C_OFF), r->text);
        if (r->section) printf("%s", col(C_OFF));
    }
    if (!a.n && a.rcode == 0) printf("(no records of this type)\n");
    return a.rcode == 0 ? 0 : 1;
}
