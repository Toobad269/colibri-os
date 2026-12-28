# Your own programs

Colibri Lite programs are small C programs. Each one is a command in `/system/bin`,
signed together with the system, so nobody can change it on the device.

## Write one

```bash
python3 tools/program.py new mytool      # programs/mytool.c from a template
# edit programs/mytool.c
python3 tools/program.py check mytool    # compile for the PC and the Pi 5, show every problem
python3 tools/program.py build           # the whole system with it (build.py and build.py pi5)
```

`programs/hello.c` is a working example. A program starts like this:

```c
#include "common.h"

int main(int argc, char **argv) {
    cmd_start(argc, argv);                 /* first thing */
    if (argc < 2) { fail("what? e.g. mytool something"); return 2; }
    printf("got %s\n", argv[1]);
    return 0;                              /* 0 = fine, 1 = did not work, 2 = wrong use */
}
```

## What a program can use

| Header | What |
|---|---|
| `sdk/include/stdio.h`, `string.h`, `stdlib.h`, `time.h`, `unistd.h`, ... | the usual C library (a small one: see the header for what is there) |
| `sdk/include/colibri.h` | everything Colibri offers: network (`c_tcp_connect`, `c_dns_lookup`, ...), sensors (`c_sensors`), header pins and I2C (`c_gpio_*`, `c_i2c`, docs/SENSORS.md), serial ports, the vault status, lockdown (`c_nls_*`) ... one function per system call |
| `sdk/include/tls.h` | HTTPS / TLS client (BearSSL) |
| `bin/common.h` | shared by all commands: `fail`, `have_sudo`, `ask_yes`, `read_secret`, colours |
| `CFG_...` | every setting of `config/colibri.conf`, as a number or text, fixed at build time |

The kernel still decides what a program may do: sudo-only calls stay sudo-only, the vault's
secret files stay closed, a lockdown stops everything. A program can not do more than the
user who runs it.

## A service (runs by itself)

Name it in `config/colibri.conf`: `own_service = "/system/bin/NAME"` (up to three:
`own_service`, `own_service_2`, `own_service_3`). The kernel starts it at start and again if
it stops, also in a lockdown. Services may do a few things a normal program may not (set the
clock, the header pins and I2C, lock down, write report-extra). Examples to start from:
`programs/casewatch.c` (a sensor watcher, docs/SENSORS.md), `bin/netd.c`, `bin/ctld.c`.
More: add them to `service_programs` in `kernel/process.c`.

## After arming

An armed device (docs/ARM.md) runs only what was in its signed list when it was built.
A new program means a new version: build and sign it with the same keys, then the
signed card again (docs/SECUREBOOT.md, step 6). On the device itself nothing new can be
added -- not with sudo, not with `ctl sign`.
