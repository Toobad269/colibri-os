# Crash reports

When something crashes, Colibri Lite writes down what happened. **Where the report goes is
up to you**: the kernel only writes it. You write the program that sends it on (to the
owners over the control line, to a server, by SMS ...) and name it in `config/colibri.conf`.

## What happens

| What crashed | What Colibri does |
|---|---|
| a program | ends only that program, writes a report, runs on |
| the kernel | shows the crash screen, writes a report and saves it (best effort: the kernel is broken), restarts after `crash_reboot_seconds` |
| too hot (`overheat_temp`, Pi 5) | writes a report, switches off cleanly |

## Settings (`config/colibri.conf`, fixed when Colibri is built)

```
crash_reports         = 1      # 1 = write reports, 0 = never
crash_keep            = 20     # at most this many; the oldest goes
crash_reboot_seconds  = 30     # after a kernel crash: restart after this long (0 = stay)
crash_program         = ""     # your program that sends them on ("" = none)
```

## The reports

`/system/crashes/crash-0001.txt`, `crash-0002.txt` ... (the highest number is the newest).
They are vault files: **encrypted on the stick**. **Only the kernel and `crash_program` can
read them**, not even `sudo`, because they hold the newest log lines.

```
Colibri Lite crash report
version:  0.15.5.7
kind:     program            (program / kernel / overheat)
time:     1765630000 (seconds since 1970, 0 = clock not set)
uptime:   57012 ms
program:  ls
user:     admin
what:     Page fault
address:  0x...   memory address: 0x...
lockdown: no

--- the newest log lines ---
...
```

## Writing `crash_program`

The kernel starts it as a **service**: right after the start, again if it ends, with
`sudo` for good, exactly like `ctld` or `netd`. A minimal one:

```c
/* bin/crashd.c -- send every new crash report on, then delete it */
#include "common.h"

int main(int argc, char **argv) {
    cmd_start(argc, argv);
    for (;;) {
        DIR *d = opendir("/system/crashes");
        struct dirent *e;
        while (d && (e = readdir(d))) {
            char path[128];
            if (strncmp(e->d_name, "crash-", 6)) continue;
            snprintf(path, sizeof(path), "/system/crashes/%s", e->d_name);
            /* ... read it, send it (UDP to your server, ctl to the owners, an SMS
               through modemd) ... and only when it arrived: */
            remove(path);
        }
        if (d) closedir(d);
        sleep(10);
    }
}
```

Then: `crash_program = "/system/bin/crashd"` in `config/colibri.conf`, a line for it in
`config/integrity.conf` if it needs the network, and build again (`docs/EXTENDING.md`).

Code: `kernel/crash.c` (writing), `kernel/process.c` (`user_fault`, who may read),
`kernel/arch/aarch64/panic.c` (kernel crash on the Pi).
