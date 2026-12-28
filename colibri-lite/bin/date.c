/* date -- the time
     date        local time and UTC
     date -u     only UTC
   To set it: sudo ntp set (from the internet). */
#include "common.h"
#include <time.h>

int main(int argc, char **argv) {
    time_t t = time(0);
    char b[80];
    cmd_start(argc, argv);
    if (argc > 1 && strcmp(argv[1], "-u")) { fail("date [-u]   (to set the clock: sudo ntp set)"); return 2; }
    if (argc == 1) {
        strftime(b, sizeof(b), "%A, %d %B %Y  %H:%M:%S", localtime(&t));
        printf("%s\n", b);
    }
    strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S UTC", gmtime(&t));
    printf("%s%s%s\n", argc == 1 ? col(C_DIM) : "", b, argc == 1 ? col(C_OFF) : "");
    return 0;
}
