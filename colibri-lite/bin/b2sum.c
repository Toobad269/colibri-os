/* b2sum -- the fingerprint (BLAKE2b-512) of files, to see whether they changed.
   b2sum file ...     one line per file: fingerprint, two spaces, name
   (no file: what comes in, e.g. "echo hi | b2sum") */
#include "common.h"
#include <fcntl.h>
#include "monocypher.h"

static int sum(int fd, const char *name) {
    crypto_blake2b_ctx ctx;
    unsigned char buf[4096], h[64];
    long n;
    crypto_blake2b_init(&ctx, 64);
    while ((n = read(fd, buf, sizeof(buf))) > 0) crypto_blake2b_update(&ctx, buf, (size_t)n);
    if (n < 0) { fail("%s: cannot read", name); return 1; }
    crypto_blake2b_final(&ctx, h);
    for (int i = 0; i < 64; i++) printf("%02x", h[i]);
    printf("  %s\n", name);
    return 0;
}

int main(int argc, char **argv) {
    int bad = 0;
    cmd_start(argc, argv);
    if (argc < 2 && no_input()) return 2;
    if (argc < 2) return sum(0, "-");
    for (int i = 1; i < argc; i++) {
        char p[300];
        full_path(argv[i], p, sizeof(p));
        if (is_dir(p)) { fail("%s: is a folder", argv[i]); bad = 1; continue; }
        int fd = open(p, O_RDONLY);
        if (fd < 0) { fail_missing(argv[i]); bad = 1; continue; }
        bad |= sum(fd, argv[i]);
        close(fd);
    }
    return bad;
}
