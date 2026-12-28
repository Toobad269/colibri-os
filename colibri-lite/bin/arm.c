/* arm -- is this device armed (docs/ARM.md)? And, once, at the device: burn its chip secret.

     arm              what is armed and what is not
     sudo arm chip    burn a new random secret into the chip (Raspberry Pi 5 OTP) -- FOREVER.
                      From the next start the vault opens only on this chip: the stick
                      moved to another device stays sealed. */
#include "common.h"

static void line(const char *what, int ok, const char *yes, const char *no) {
    printf("  %-22s %s%s\033[0m\n", what, ok ? "\033[92m" : "\033[93m", ok ? yes : no);
}

int main(int argc, char **argv) {
    CVaultStatus v;
    int chip;
    cmd_start(argc, argv);
    chip = c_arm(0);
    if (argc < 2) {
        memset(&v, 0, sizeof(v));
        c_vault_status(&v);
        printf("Arming (docs/ARM.md)\n");
        line("this version", CFG_ARMED, "armed: only the signed programs, nothing new", "NOT armed: a test version");
        line("chip secret", chip > 0 && (chip & 1), "burned (OTP)", (chip & 2) ? "not burned yet -- sudo arm chip" : "this machine has none");
        line("vault", v.on && v.chip_slot && !v.setup, "opens only on this chip", v.setup ? "the setup key still opens it" : "owners open it");
        line("emergency console", !CFG_RESCUE_CONSOLE, "off", "on (F8)");
        printf("  Secure boot: burned with Raspberry Pi's tools on the Mac/PC side (docs/SECUREBOOT.md);\n"
               "  this device cannot see it itself yet.\n");
        return 0;
    }
    if (strcmp(argv[1], "chip") || argc != 2) { fail("arm   or   sudo arm chip"); return 2; }
    if (!have_sudo()) { fail("needs sudo: sudo arm chip"); return 1; }
    if (chip > 0 && (chip & 1)) { fail("the chip secret is burned already -- it cannot be burned twice"); return 1; }
    if (!(chip & 2)) { fail("this machine has no chip secret Colibri can burn (only the Raspberry Pi 5 / CM5)"); return 1; }
    printf("\033[91;1mThis burns a secret into the chip. It can NEVER be undone.\033[0m\n"
           "Only on a FINISHED device -- never on a test Pi. Afterwards this stick opens only on this chip.\n");
    if (!ask_yes("Type yes to burn")) { printf("Nothing burned.\n"); return 1; }
    {
        char word[16];
        fprintf(stderr, "Type BURN in capitals to be sure: ");
        if (!fgets(word, sizeof(word), stdin) || strncmp(word, "BURN", 4) || (word[4] && word[4] != '\n')) { printf("Nothing burned.\n"); return 1; }
    }
    if (c_arm(1) < 0) { fail("the chip did not take it (see the log) -- nothing changed that can be used"); return 1; }
    printf("\033[92mBurned.\033[0m Restart: from then on the vault opens with this chip, and the setup key is deleted.\n");
    return 0;
}
