/* vault -- is the data on the stick encrypted, and who can open it?

     vault        the state: open or sealed, where the key is kept, how many owners

   The data key is kept in the chip (the device opens itself at start) and split among the
   owners (control.conf: owner lines, unlock_needs). A lockdown seals the vault; only the
   owners open it again, each with "ctl unlock" from their own computer. See docs/VAULT.md. */
#include "common.h"

int main(int argc, char **argv) {
    CVaultStatus v;
    cmd_start(argc, argv);
    if (argc > 1) { fail("vault  (shows the state; the owners are set in config/control.conf before building)"); return 2; }
    if (c_vault_status(&v) < 0) { fail("no answer from the kernel"); return 1; }
    if (!v.on) { printf("%soff%s -- the signed rules say so: data on the stick is NOT encrypted\n", col(C_WARN), col(C_OFF)); return 0; }
    printf("vault      %s\n", v.open ? "open (the data is readable for this device)" : "SEALED (the data stays encrypted)");
    printf("chip       %s\n", !v.chip ? "none found (a Raspberry Pi 5 has one; a PC needs the owners at every start)"
                              : v.chip_slot ? "holds the key: the device opens itself at start" : "found, but does not hold the key (a lockdown removed it)");
    if (v.owners) printf("owners     %d, any %d of them can open it (ctl unlock)\n", v.owners, v.needs);
    else printf("owners     none yet -- owner lines go into config/control.conf before building\n");
    if (v.setup) printf("%sNOT PROTECTED yet:%s the key lies plain on the stick until there is a chip or owners\n", col(C_WARN), col(C_OFF));
    if (!v.open) printf("parts      %d of %d given so far\n", v.given, v.needs);
    if (v.sealed_files) printf("files      %d encrypted in memory\n", v.sealed_files);
    if (v.outside_files) printf("%signored%s    %d files: changed on the stick or put there from outside (see the log)\n", col(C_WARN), col(C_OFF), v.outside_files);
    return 0;
}
