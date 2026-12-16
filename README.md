# Astia coreutils

Small native utilities for Astia.  These are intentionally independent of
GNU coreutils: each program is freestanding, statically linked against the
Astia libc, and keeps its behavior small enough to test on the real kernel.

Currently built:

`basename` `cat` `chmod` `clear` `cp` `cut` `dd` `df` `dirname` `du` `echo` `env`
`factor` `false` `find` `grep` `head` `id` `install` `ln` `login` `ls` `mkdir` `mktemp` `mv`
`nohup` `poweroff` `printenv` `ps` `pwd` `readlink` `realpath` `reboot` `rm` `sleep` `sort`
`stat` `tail` `tee` `timeout` `touch` `truncate` `tty` `uname` `users` `who`
`whoami` `wc` `yes`

Build them with:

```sh
ASTIA_SYSROOT=/tmp/astia-zsh-build/sysroot \
  utils/coreutils/build.sh /tmp/astia-zsh-build/astia/image/crt0.o
```

The resulting executables are placed in `utils/coreutils/build/bin/`.  The zsh QEMU
launcher builds and installs them into `/bin` automatically.

`env` prints `NAME=VALUE` entries in `environ` order; `env -s` /
`--sorted` prints them byte-lexicographically by the whole entry (C-locale
`strcmp`: `A=10` before `A=2`, uppercase before lowercase). Sorting never
mutates `environ` and never changes the environment of `env COMMAND`.

The utilities deliberately use only native Astia primitives (`read`, `write`,
`open`, `close`, `mkdir`, `unlink`, `rmdir`, `environ`, native power operations
through `astia_power`, process exit, and the libc directory API).  The
QEMU regression suite can be run with `utils/coreutils/tests/run.sh`; it builds the
utilities and checks their exit status and output on the real kernel.

`ls -l` prints native mode, link count, numeric owner IDs, size, timestamp, and
symlink targets. `grep` supports `-n`, `-i`, and `-v` with the usual 0/1/2
match/error statuses; `PATTERN` is a POSIX basic regular expression with
anchors, `.`, `*`, bracket expressions, `\{m,n\}` intervals, `\(...\)` groups,
and `\1`-`\9` back-references. `touch FILE...` creates missing files and
updates the native modification timestamp through the Astia VFS/libc ABI. `-c` skips
creation and `-m` selects that supported modification-time update; the current
timestamp ABI has no access-time or explicit-time operation, so requests using
`-a` are rejected rather than faked.

`sleep` and `timeout` accept fractional durations with `s`, `m`, `h` and `d`
suffixes; `timeout` sends `TERM` by default (`-s`, `-k`, `--preserve-status` and
`--foreground` are supported) and reports the usual 124/125/126/127 statuses.
`mktemp` fills a template's trailing `X`s for files (`-u`, `-q`) or directories
(`-d`), honouring `-p`, `-t` and `--suffix`; `truncate` implements `-s`, `-r`,
`-c` and `-o` with GNU size suffixes, and `printenv` prints one or all
environment variables (`-0` for NUL terminators). `factor` handles unsigned
64-bit numbers with Miller-Rabin and Pollard's rho. Astia keeps no utmp/wtmp
database, so `who` and `users` report the kernel process snapshot instead: one
entry per account and controlling terminal (with `who am i` selecting the
caller's own session).

`cp -r`, `rm -r`, and the native `find PATH...` traversal use the directory API.
`ln` and `readlink` use the native symbolic-link ABI.
`chmod` supports octal and POSIX symbolic modes, including recursive `-R` traversal;
`basename` and `dirname` implement the POSIX pathname transformations.

`login` is a minimal local session launcher. It reads a username from its
controlling terminal, uses `/etc/passwd` and `/etc/group`, installs native
credentials and supplementary groups, and execs the account shell. There is
no PAM, shadow, crypt, networking, or password backend: only the `x`
convention (and an empty, explicitly passwordless field) is accepted; other
password fields are rejected clearly.

`dd` copies with `if=`, `of=`, `bs=`, `ibs=`, `obs=`, `count=`, `skip=`,
`seek=`, `status=none|noxfer` and `conv=notrunc,sync,noerror,fdatasync,fsync`
(`fdatasync` is serviced by `fsync` on Astia).  `du` summarizes disk usage
(`-a -s -h -k -m -b -c -x -d N`), `df` reports free space (`-h -k -P -a`,
using `/proc/mounts` when it exists), `stat` prints file status in its verbose,
`-t`, or `-c`/`--printf` forms (`-L` follows links), and `nohup` runs a command
with `SIGHUP` ignored, appending to `nohup.out` when standard output is a
terminal.

See [`../../docs/1/`](../../docs/1/) for the section 1 command reference.
