/* rm [-r] name ...  /  rmdir folder ... -- delete
   Your own files go at once. A part of the system (/system) only with
   sudo, and then it asks once more: "really?" */
#include "common.h"

int main(int argc, char **argv) {
    int recursive = 0, bad = 0, only_empty = !strcmp(prog, "rmdir"), names = 0;
    cmd_start(argc, argv);
    only_empty = !strcmp(prog, "rmdir");
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] != '-') { names++; continue; }
        for (const char *o = argv[i] + 1; *o; o++)
            if (*o == 'r' || *o == 'R') recursive = 1;
            else if (*o != 'f') { fail("-%c? (rm -r deletes a folder with everything in it)", *o); return 2; }
    }
    if (!names) { fail("what? e.g. %s notes.txt", prog); return 2; }
    for (int i = 1; i < argc; i++) {
        char p[512], cwd[256];
        if (argv[i][0] == '-') continue;
        full_path(argv[i], p, sizeof(p));
        if (!exists(p)) { fail("%s is not in %s", argv[i], getcwd(cwd, sizeof(cwd)) ? cwd : "/"); bad = 1; continue; }
        if (!strcmp(p, "/") || !strcmp(p, "/users") || !strcmp(p, "/system") || !strcmp(p, "/system/core") || !strcmp(p, "/system/bin")) {
            fail("I'd rather not delete %s", p);
            bad = 1;
            continue;
        }
        if (only_empty) {
            if (!is_dir(p)) fail("%s is not a folder", argv[i]);
            else if (rmdir(p) < 0) {
                if (errno == EROFS) fail_signed(p);
                else fail(errno == EPERM ? "%s is part of the system -- use sudo" : "%s is not empty (rm -r deletes everything in it)", argv[i]);
            } else continue;
            bad = 1;
            continue;
        }
        if (is_dir(p) && !recursive) { fail("%s is a folder -- rm -r %s deletes it with everything in it", argv[i], argv[i]); bad = 1; continue; }
        if (is_system_path(p)) {                                /* part of Colibri: sudo, then "really?" */
            char question[700];
            if (!have_sudo()) { fail("%s is part of the system -- use sudo rm %s", p, argv[i]); bad = 1; continue; }
            snprintf(question, sizeof(question), "Are you really sure? %s will be deleted for good%s.\nDelete it? (y/n): ", p,
                     !strncmp(p, "/system/", 8) ? " (Colibri may not work right without it)" : "");
            if (!ask_yes(question)) { printf("Nothing deleted.\n"); continue; }
        }
        if ((is_dir(p) ? c_remove_all(p) : unlink(p)) < 0) {
            if (errno == EBUSY) fail("%s: %s", argv[i], strerror(EBUSY));
            else if (errno == EROFS) fail_signed(p);
            else if (errno == EPERM) fail("%s is part of the system -- use sudo rm %s", p, argv[i]);
            else fail("%s could not be deleted", argv[i]);
            bad = 1;
        } else if (is_system_path(p)) printf("%sDeleted %s.%s\n", col(C_OK), p, col(C_OFF));
    }
    return bad;
}
