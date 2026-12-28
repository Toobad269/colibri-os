/* Colibri Lite -- small things the network commands share. */
#pragma once
#include "common.h"

/* a name or an address -> address; 0 = could not (message printed) */
static int net_resolve(const char *host, unsigned *ip) {
    unsigned m;
    int r;
    CNetInfo ni;
    if (c_net_info(&ni) == 0 && ni.state != 3) {         /* no connection: say so at once, no waiting */
        fail("%s: no network (%s)", host, ni.state == 0 ? "no network card" : ni.state == 1 ? "no cable" : "still getting an address");
        return 0;
    }
    if (c_parse_ip(host, ip, &m)) return 1;
    r = c_dns_lookup(host, ip, 5000);
    if (r < 0) { fail("%s: %s", host, r == -C_ENOENT ? "no such name" : r == -C_ENETUNREACH ? "no network" : "no answer from the name server"); return 0; }
    return 1;
}
static int mask_bits(unsigned m) { int b = 0; while (m & 0x80000000u) { b++; m <<= 1; } return b; }
static const char *service_name(int port) {
    static const struct { int p; const char *n; } s[] = {
        {20,"ftp-data"},{21,"ftp"},{22,"ssh"},{23,"telnet"},{25,"smtp"},{53,"dns"},{67,"dhcp"},{69,"tftp"},{80,"http"},
        {88,"kerberos"},{110,"pop3"},{111,"rpc"},{123,"ntp"},{135,"msrpc"},{137,"netbios"},{139,"netbios"},{143,"imap"},
        {161,"snmp"},{162,"snmp-trap"},{179,"bgp"},{389,"ldap"},{443,"https"},{445,"smb"},{465,"smtps"},{500,"ipsec"},
        {514,"syslog"},{515,"printer"},{587,"submission"},{623,"ipmi"},{636,"ldaps"},{873,"rsync"},{993,"imaps"},
        {995,"pop3s"},{1080,"socks"},{1194,"openvpn"},{1433,"mssql"},{1521,"oracle"},{1723,"pptp"},{1883,"mqtt"},
        {2049,"nfs"},{2222,"ssh-alt"},{3000,"web-dev"},{3306,"mysql"},{3389,"rdp"},{5060,"sip"},{5432,"postgres"},
        {5900,"vnc"},{5985,"winrm"},{6379,"redis"},{8000,"http-alt"},{8080,"http-proxy"},{8443,"https-alt"},
        {8883,"mqtt-tls"},{9000,"web-admin"},{9100,"jetdirect"},{9200,"elastic"},{10000,"webmin"},{27017,"mongodb"},
        {51820,"wireguard"},{0,0}};
    for (int i = 0; s[i].n; i++) if (s[i].p == port) return s[i].n;
    return "";
}
