/* hello -- an example of your own program (see docs/PROGRAMS.md).
   Every .c file in programs/ becomes a command in /system/bin, signed with the rest. */
#include "common.h"

int main(int argc, char **argv) {
    cmd_start(argc, argv);                 /* first thing: sets the program's name for messages */
    printf("Hello from your own Colibri program%s%s\n", argc > 1 ? ", " : "", argc > 1 ? argv[1] : "");
    return 0;                              /* 0 = fine, 1 = did not work, 2 = wrong use */
}
