/* wifi -- the wireless network
     wifi                        state: card, network, signal
     wifi scan                   look for networks (switches the card on)
     wifi list                   the networks found, strongest first
     sudo wifi join NAME         join (asks for the password; Enter alone = open network)
     sudo wifi off               leave the network, do not join by itself
     sudo wifi forget            forget the saved network
   WiFi counts as the "outside" side of the firewall (net.conf: zone wifi). */
#include "common.h"

static int text(int what, const char *in) {
    static char b[8192];
    int n;
    if (in) snprintf(b, sizeof(b), "%s", in); else b[0] = 0;
    n = c_wifi(what, b, sizeof(b));
    if (n < 0) { fail(n == -C_EPERM ? "this needs sudo" : n == -C_ENOSYS ? "this device has no WiFi (on the Raspberry Pi: by design -- cable, or SIM through modemd)" : "the WiFi did not answer"); return 1; }
    b[n < (int)sizeof(b) ? n : (int)sizeof(b) - 1] = 0;
    fputs(b, stdout);
    if (n && b[n - 1] != '\n') putchar('\n');
    return 0;
}

int main(int argc, char **argv) {
    cmd_start(argc, argv);
    if (argc == 1) return text(0, 0);
    if (!strcmp(argv[1], "scan")) {
        int r = text(1, 0);
        if (!r) { printf("looking ...\n"); sleep(4); r = text(2, 0); }
        return r;
    }
    if (!strcmp(argv[1], "list")) return text(2, 0);
    if (!strcmp(argv[1], "off")) return text(4, 0);
    if (!strcmp(argv[1], "forget")) {
        if (!have_sudo()) { fail("this needs sudo"); return 1; }
        c_wifi_forget();
        printf("forgotten: Colibri does not join it by itself any more\n");
        return 0;
    }
    if (!strcmp(argv[1], "join") && argc >= 3) {
        char in[200], pw[80];
        int r;
        if (!have_sudo()) { fail("joining a network needs sudo"); return 1; }
        if (read_secret("password (Enter alone: open network): ", pw, sizeof(pw))) return 1;
        snprintf(in, sizeof(in), "%s\n%s", argv[2], pw);
        r = text(3, in);
        memset(pw, 0, sizeof(pw)); memset(in, 0, sizeof(in));
        return r;
    }
    fail("wifi | wifi scan | wifi list | sudo wifi join NAME | sudo wifi off | sudo wifi forget");
    return 2;
}
