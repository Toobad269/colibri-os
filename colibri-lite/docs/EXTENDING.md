# Colibri Lite -- how to build on it

Colibri Lite is meant to be changed: every site wants it a little different.
This page says where things live and how to add the usual pieces without
breaking the security rules. Build with `python3 build.py`; test with
`python3 tools/run.py SCRIPT` (QEMU, see the top of tools/run.py).

## Where things live

| Folder | What |
|---|---|
| `kernel/` | the kernel, compiled as one file (`kernel/all.c` lists the parts in order) |
| `kernel/process.c` | programs and **every system call with its checks** (`syscall_dispatch`) |
| `kernel/console.c` | the text screen, the shell at the console, starting the services |
| `kernel/base.c` / `base.h` | small helpers for the whole kernel: `format`, `format_add`, `same_name`, `lower`, memory and text functions |
| `sdk/abi.h` | system call numbers and the structs programs and kernel share |
| `sdk/include/colibri.h` | what a program can ask the system for (one function per call) |
| `sdk/lib/system.c` | those functions |
| `bin/` | the commands: one `.c` file = one program in `/system/bin` |
| `bin/common.c` / `common.h` | shared by every command: `fail`, `have_sudo`, `ask_yes`, `read_secret`, `now_ms`, `nls_locked`, colours ... |
| `system/` | configuration that goes onto the stick (`net.conf`, `modem.conf`, `ssh/sshd.conf`, `integrity.conf`) |
| `crypto/` | Monocypher and BearSSL (other people's audited code: never edit, only update) |

## A new command

1. Write `bin/NAME.c`. Start from a small one (`bin/whoami.c`, `bin/df.c`):

   ```c
   /* NAME -- one line on what it does. */
   #include "common.h"

   int main(int argc, char **argv) {
       cmd_start(argc, argv);                 /* first thing: sets prog, on_screen */
       if (argc < 2) { fail("what? e.g. NAME something"); return 2; }
       ...
       return 0;                              /* 0 = fine, 1 = did not work, 2 = wrong use */
   }
   ```

2. Build. `build.py` compiles every `bin/*.c`, links `bin/common.c` in and
   signs it (it goes into `/system/manifest.txt`). Nothing else to register.
3. A second name for the same program: add it to `aliases` in `build_commands`
   (`build.py`); the program sees the name in `prog`.

Rules of the house:
- Output on the console may have colours (`col(...)`, only when `on_screen`);
  into a pipe: plain text, one thing per line.
- Messages in plain words, errors through `fail()`.
- Something only an administrator may do: check `have_sudo()` and say
  "this needs sudo" -- but the **kernel** must refuse it too. The check in the
  command is only for a friendly message.
- A helper two commands need goes into `common.c`, not into both.

## A new service (a program that always runs)

Services are started by the kernel after the start, restarted 5 s after they
end, run with sudo, and print only to the log.

1. Write it as a command (`bin/NAMEd.c`) with an endless loop that sleeps
   (`usleep`) when there is nothing to do. Never wait long on one thing:
   other work of the service waits with it (see how `sshd` greets new
   connections step by step).
2. Add its path to `service_programs[]` in `kernel/process.c`. That one list
   is used for starting it (`console.c`) and for its rights.
3. A secret only it may read (like `/system/ssh/host.key`): add a line to
   `path_secret()` in `kernel/process.c`.
4. Its settings: a file in `system/` copied by `build.py` (like `sshd.conf`),
   read again every few seconds so changes need no restart.
5. In lockdown (`nls_locked()`) it should stop doing anything from outside.

## A new system call

1. Pick a free number in `sdk/abi.h` (`SYS_...`) and write next to it what it
   takes and returns. Shared structs go there as well.
2. In `kernel/process.c`, `syscall_dispatch`: a `case`. Check everything the
   program hands over before using it:
   - addresses: `user_ok(addr, length)`; text: `fetch_string`; paths: `fetch_path`
     (it also applies the user's folders and the access rules);
   - who may: `has_sudo(current)`, `process_is_service(current)`,
     `current->user`, `nls_locked()`.
3. One function for it in `sdk/lib/system.c`, declared in `sdk/include/colibri.h`
   with a one-line comment.
4. Answers: `>= 0` fine, `-C_E...` an error (the program sees it as `errno`).

## A new setting

Small values a program keeps: `c_pref_int` / `c_pref_text` and the `set`
functions (`colibri.h`). A key without a dot is the program's own
(`netd` writing `interval` stores `netd.interval`). Settings an operator
edits by hand belong in a file in `system/` instead.

## A new kernel part

A new `kernel/NAME.c`: add it to `kernel/all.c` (before the files that use it),
put what others call into `kernel/kernel.h`, keep the rest `static`.
Something that must run regularly: call it from `console_loop` in
`kernel/console.c` (it runs about every 20 ms; never wait there).

## What never to do

- Weaken a check in `kernel/process.c` to make a program work: give the program
  the right instead (sudo, a service, its own secret).
- Put a key or password into the repository or onto a stick image you hand on
  (see the list in `.gitignore`).
- Edit `crypto/` -- update the whole library from its source instead and note
  the version in its `SOURCE.txt`.
