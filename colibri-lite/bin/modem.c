/* modem -- the mobile network (LTE): what the modem service sees

     modem                         modem, SIM card, network, signal, data, SMS
     sudo modem sms NUMBER "text"  send an SMS (at most 160 letters)

   Settings: /system/modem.conf (port, data_port, pin, apn, data, sms). */
#include "common.h"
#include <time.h>

int main(int argc, char **argv) {
    cmd_start(argc, argv);
    if (argc == 4 && !strcmp(argv[1], "sms")) {
        char path[80];
        FILE *f;
        struct timespec t;
        if (!have_sudo()) { fail("sending an SMS needs sudo"); return 1; }
        if (strlen(argv[3]) > 160) { fail("at most 160 letters in one SMS"); return 1; }
        clock_gettime(CLOCK_MONOTONIC, &t);
        mkdir("/system/modem", 0755);
        mkdir("/system/modem/outbox", 0755);
        snprintf(path, sizeof(path), "/system/modem/outbox/%lld.txt", (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000);
        if (!(f = fopen(path, "w"))) { fail("cannot write the outbox"); return 1; }
        fprintf(f, "%s\n%s", argv[2], argv[3]);
        fclose(f);
        printf("handed to the modem (it sends within a few seconds)\n");
        return 0;
    }
    if (argc > 1) { fail("modem | sudo modem sms NUMBER \"text\""); return 2; }
    {
        FILE *f = fopen("/system/modem/status", "r");
        char line[200];
        if (!f) { printf("no modem news yet (the modem service writes /system/modem/status)\n"); return 0; }
        while (fgets(line, sizeof(line), f)) fputs(line, stdout);
        fclose(f);
    }
    return 0;
}
