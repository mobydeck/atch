<div align="center">

# atch

**Detach from a terminal program, come back later. Nothing in between.**

[![CI](https://github.com/mobydeck/atch/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/mobydeck/atch/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/mobydeck/atch)](https://github.com/mobydeck/atch/releases/latest)
[![License](https://img.shields.io/badge/license-GPL--3.0--or--later-blue)](LICENSE)

[Install](#installation) · [Quick start](#quick-start) · [Commands](#commands) · [Examples](#examples) · [How it compares](#how-it-compares)

<img src="docs/demo.gif" width="720" alt="A deploy script runs in an atch session, keeps running while detached, and its full output is there after attaching again">

</div>

`atch` is a small C utility that keeps terminal programs running after you
disconnect, like the detach feature of `tmux` and `screen`, but without their
terminal emulation, windows and configuration.

**It is transparent.** The raw output of your program goes straight to your
terminal, as if you had started it in a plain shell. Mouse, scrolling, true color,
images and `$TERM` work the way they do without `atch`, because there is nothing
in the way.

**It remembers.** Recent output is kept in a log on disk and replayed when you open
the session again, even if the program has ended, crashed, or the machine was
rebooted in the meantime.

## Quick start

```sh
atch work                # open the session "work", or create it
                         # press Ctrl-\ to detach
atch list                # see what is running
atch work                # come back
```

Anything you can run in a terminal works, not just a shell:

```sh
atch build make -j4      # open a session that runs a command
atch start sync ./sync   # start one in the background
atch tail -f sync        # watch it without attaching
atch kill sync           # stop it
```

## Features

- **Nothing to configure.** No escape sequences rewritten, no terminfo entries, no
  configuration file.
- **History on disk.** The last 1 MB of output by default, readable without
  attaching (`atch log`, `atch tail -f`).
- **Clean re-attach.** Mouse reporting, the alternate screen and other terminal
  modes are restored, and turned off again when you detach.
- **Several terminals at once.** Attach to the same session from as many as you like.
- **Made for scripts.** Start sessions in the background, push input to them, and
  check exit codes.
- **Easy housekeeping.** List, rename, kill and clean up sessions, with tab
  completion for bash and zsh.
- **Safe nesting.** A session inside a session works; attaching to yourself is refused.
- **Small.** On Linux and FreeBSD, one static binary with no dependencies, built
  from a few C files that you can read yourself.

## How it compares

| | atch | tmux, screen | dtach |
|---|:---:|:---:|:---:|
| Programs keep running after you disconnect | ✓ | ✓ | ✓ |
| Several terminals on one session | ✓ | ✓ | ✓ |
| Output reaches your terminal unchanged | ✓ | – | ✓ |
| Recent output is there when you re-attach | ✓ | ✓ | – |
| History survives exit, crash and reboot | ✓ | – | – |
| Windows and panes | – | ✓ | – |

If you want windows and panes, use `tmux`. If your terminal already has tabs and
splits and you only want programs to survive a disconnect, use `atch`.

## Installation

### Linux

The [release binaries](https://github.com/mobydeck/atch/releases) are static and run
on any distribution, on x86-64 and arm64:

```sh
arch=$(uname -m | sed 's/x86_64/amd64/;s/aarch64/arm64/')
curl -Lo atch.tgz https://github.com/mobydeck/atch/releases/latest/download/atch-linux-${arch}.tgz
tar -xzf atch.tgz atch
sudo mv atch /usr/local/bin/
rm -f atch.tgz
```

### macOS

The release binary runs on Apple silicon and Intel, with macOS 11 or later:

```sh
curl -Lo atch.tgz https://github.com/mobydeck/atch/releases/latest/download/atch-macos-universal.tgz
tar -xzf atch.tgz atch
sudo mkdir -p /usr/local/bin
sudo mv atch /usr/local/bin/
rm -f atch.tgz
```

It is not notarized by Apple. If you download it with a browser instead of `curl`,
macOS refuses to run it until you allow it with
`xattr -d com.apple.quarantine atch`.

### FreeBSD

The release binaries are static and run on FreeBSD 14.5 or later, on x86-64 and
arm64:

```sh
arch=$(uname -m)
fetch -o atch.tgz https://github.com/mobydeck/atch/releases/latest/download/atch-freebsd-${arch}.tgz
tar -xzf atch.tgz atch
mv atch /usr/local/bin/        # as root
rm -f atch.tgz
```

All archives also contain the manual page (`atch.1`) and the
[shell completion](#shell-completion).

### From source

```sh
git clone https://github.com/mobydeck/atch.git
cd atch
make
sudo make install
```

This needs GNU make and a C compiler, and installs the binary and the bash completion
under `/usr/local`.

<details>
<summary>Platform notes and install options</summary>

- **Linux:** the binary is linked statically, so the static C library must be
  installed (`glibc-static` on RHEL and Fedora). `make build-docker` builds the
  same kind of musl binary as the releases, using an Alpine container.
- **macOS:** install the Xcode command line tools (`xcode-select --install`).
  The binary is linked dynamically.
- **FreeBSD:** install GNU make (`pkg install gmake`) and use `gmake` instead of
  `make`. It uses the compiler of the base system and links statically.
- **Another compiler:** the makefile calls `gcc`; use `make CC=cc` if yours has
  another name.

Set `PREFIX` for another place, for example `make install PREFIX="$HOME/.local"`, and
`DESTDIR` to build a package. The manual page is included if you have built it
with `make man`, which needs [pandoc](https://pandoc.org/). `make uninstall` with
the same settings removes the files again.

</details>

### Shell completion

[completions/atch.bash](completions/atch.bash) completes commands, options,
session names and the command to run in a session. `make install` puts it where
the bash-completion package finds it. Otherwise, load it from your `~/.bashrc`:

```sh
source /path/to/completions/atch.bash
```

For zsh, add this to your `~/.zshrc`, after `compinit`:

```sh
autoload -U bashcompinit && bashcompinit
source /path/to/completions/atch.bash
```

## Usage

```
atch [<session> [command...]]   Attach to session or create it (default)
atch <command> [options] ...
```

A session has a name, which is stored as a socket under `~/.cache/atch/`. A name
that contains a `/` is used as a file system path instead. If no command is given,
`$SHELL` is used.

> [!NOTE]
> A session that has the same name as a command, such as `log`, needs the command
> spelled out: `atch attach log`.

## Commands

### Open and create

| Command | Description |
|---------|-------------|
| `atch <session> [cmd...]` | Attach to a session, or create it if it doesn't exist. |
| `attach <session>` | Attach, but fail if the session isn't running. |
| `new <session> [cmd...]` | Create a session and attach to it. |
| `start <session> [cmd...]` | Create a session in the background. |
| `run <session> [cmd...]` | Like `start`, but `atch` itself stays in the foreground, for example under a service manager. |

### Look and interact

| Command | Description |
|---------|-------------|
| `list [-a]` | List sessions. `[attached]` means that a terminal is connected, `[stale]` that the session died without cleaning up. `-a` adds `[exited]` sessions that still have a log. |
| `log [-f] [-n N] <session>` | Print the session log, or only its last N lines. Works for running and exited sessions. `-f` follows new output. |
| `tail [-f] [-n N] <session>` | Like `log`, but print only the last 10 lines unless `-n` says otherwise. |
| `push <session>` | Send stdin to the session as if it was typed. |
| `current` | Print the name of the session you are in. Exits with 1 outside of a session. |

### Manage

| Command | Description |
|---------|-------------|
| `kill [-f] <session>` | Stop a session and its foreground job: SIGTERM, then SIGKILL after 5 seconds if needed. An interactive shell gets SIGHUP once its foreground job has ended, and passes it on to its background jobs. `-f` (`--force`) sends SIGKILL right away; background jobs may survive that. |
| `rename [<session>] <name>` | Rename a session, running or not. Without `<session>`, rename the one you are in. |
| `clear [<session>]` | Empty the session log. Without `<session>`, that of the one you are in. |
| `rm [-a] [<session>]` | Remove a stale or exited session and its log. `-a` removes all of them. Running sessions are refused; use `kill` first. |

`list` and `rm -a` cover the [session directory](#session-storage), not sessions that
were created with a path.

Short aliases: `a` → `attach`, `n` → `new`, `s` → `start`, `p` → `push`,
`k` → `kill`, `l` / `ls` → `list`.

## Options

Options can always appear before the subcommand (`atch -q start work`). With
`attach`, `new`, `start` and `run` they can also appear before or after the
session name, and with plain `atch <session>` after it. The other commands
accept only their own flags after the command name.

| Flag | Description |
|------|-------------|
| `-e <char>` | Set the detach character. Accepts `^X` notation. Default: `^\`. Also recognized when a program has switched the terminal to an extended keyboard protocol (kitty or xterm `modifyOtherKeys`). |
| `-E` | Disable the detach character entirely. |
| `-r <method>` | Redraw method on attach: `none`, `ctrl_l`, or `winch` (default). |
| `-R <method>` | Clear method on attach: `none`, `move` or `scrollback`. `move` resets the terminal before the history is replayed, so the screen holds nothing but the session. `scrollback` also erases the terminal's scrollback. |
| `-z` | Disable suspend-key (`^Z`) processing (pass it to the program instead). |
| `-q` | Suppress informational messages. |
| `-t` | Disable VT100 assumptions. |
| `-C <size>` | Set the on-disk log cap for the session being created. Accepts a bare number (bytes), or a number with `k`/`K` (KiB) or `m`/`M` (MiB) suffix. `0` disables the log entirely. Default: `1m`. |
| `-n <lines>` | Replay only the last lines of the history when attaching. Only for `attach`, `new` and `atch <session>`, and only after the command or session name, because `atch -n` is [the old syntax](#backward-compatibility) for `start`. |

Use `--` to separate atch options from command arguments that start with `-`:

```sh
atch new mysession -- grep -r foo /var/log
```

## Examples

**Work in a session**

```sh
atch work                      # open or create it; Ctrl-\ detaches
atch new build -- make -j4     # run a command instead of a shell
atch attach work               # fail if it isn't running
atch attach -n 100 work        # replay only the last 100 lines
atch -e '^A' attach work       # detach with Ctrl-A instead
```

**Run a command in a shell that stays open**

```sh
atch start build
echo 'make -j4' | atch push build
atch attach build
```

The command runs in the session's own shell, so its exit status (`$?`) and any
variables it exports are there when you attach.

**Run something in the background**

```sh
atch start daemon myserver     # atch: session 'daemon' started
atch start -q daemon myserver  # the same without the message, for scripts
printf 'reload\n' | atch push daemon
```

**Read the output**

```sh
atch tail -n 20 work           # the last 20 lines
atch tail -f work              # follow it without attaching
atch log work | less -R        # everything
atch log work | grep -a error
```

**Clean up**

```sh
atch list -a                   # including exited sessions
atch rename work project       # inside the session: atch rename project
atch kill project
atch rm project                # remove the log of an exited session
atch rm -a                     # remove all that are no longer running
```

**Reach a session on another machine**

```sh
ssh -t server atch work
```

## Session storage

By default, session sockets are stored in `~/.cache/atch/`. The directory is
created automatically, including `~/.cache` if it does not yet exist.

When `$HOME` is unset or empty, `atch` looks up the home directory from the
system user database (`/etc/passwd`). If that also yields nothing useful (or
points to `/`), sockets fall back to `/tmp/.atch-<uid>/`.

The session directory must be a real directory (not a symlink), owned by you,
with mode `0700`. `atch` creates it that way and refuses to use it otherwise.

> [!TIP]
> If you see `refusing to use directory with mode ...`, run
> `chmod 700 ~/.cache/atch`.

Set `ATCH_SESSION_DIR` to keep the sessions somewhere else:

```sh
export ATCH_SESSION_DIR=/srv/me/atch
```

It must be an absolute path without colons, and the same rules for the owner and
mode apply. `atch` only sees the sessions in the directory that is currently set.

> [!IMPORTANT]
> These permissions are the only access control: any process that runs as your user
> can read, type into and stop your sessions, and other users cannot.

Each session uses up to three files:

| File | Purpose |
|------|---------|
| `<session>` | The socket. Exists while the session is running, or is left behind (`[stale]`) if it was killed abruptly. |
| `<session>.log` | The on-disk history. Kept after the session ends. |
| `<session>.ppid` | Process ID of the session's program and the path the session was started with, used to detect self-attach and to find renamed sessions. Removed when the session ends. |

To use a custom path, include a `/` in the session name:

```sh
atch new /tmp/mysession
```

The files are then stored at that path. `atch list` and `atch rm -a` only look
in the default directory, so they do not see these sessions; use the same path
with the other commands.

`atch` sets the `ATCH_SESSION` environment variable inside each session to a
colon-separated ancestry chain of socket paths, outermost first. A
non-nested session has a single path; nested sessions accumulate:

```
outer session:   ATCH_SESSION=/home/user/.cache/atch/outer
inner session:   ATCH_SESSION=/home/user/.cache/atch/outer:/home/user/.cache/atch/inner
```

This serves two purposes: self-attach prevention and session detection from
scripts. Attaching to any session in the chain is refused, but only when the
process really runs inside the innermost one. A value that leaked out of a
session, for example through a terminal emulator started from inside it, does
not block attaching.

The environment of a program cannot be changed from outside, so `ATCH_SESSION`
still has the old path after `atch rename`. `atch` itself finds the renamed
session, and `atch current` prints the new name.

Use `atch current` to get the human-readable session name — it prints just the
basenames separated by ` > `:

```sh
# exit code: 0 inside a session, 1 outside
name=$(atch current) && echo "inside session: $name"

# nested session example:
# outer > inner

# shell prompt example (bash; zsh also needs: setopt PROMPT_SUBST)
PS1='$(s=$(atch current 2>/dev/null) && echo "[$s] ")$ '
```

To test whether you are inside any `atch` session:

```sh
[ -n "$ATCH_SESSION" ] && echo "inside a session"
```

Both this test and `atch current` rely on the variable, so they also report a
session when the value has leaked out of one.

## Session history

`atch` keeps two history stores: a log on disk and a buffer in memory. When you
attach, it replays the log, or the buffer if there is no log. No configuration
is required.

Live output always reaches your terminal unchanged. A replay differs in two ways:

- Requests that make a terminal answer, such as asking for its colors or cursor
  position, are left out. The program that asked is no longer waiting, and the
  answers would appear as stray characters at your prompt. `atch log` and
  `atch tail` leave them out too when they print to a terminal.
- Terminal modes that a program has turned on, such as mouse reporting, the
  alternate screen, bracketed paste or the kitty keyboard protocol, are restored
  even if the output that turned them on is no longer in the history. When you
  detach, they are turned off again for your shell.

To replay less, use `atch attach -n <lines>`.

With several clients attached, a slow one does not hold up the others: once it is
more than about 1 MB behind, it skips ahead to the most recent output.

### On-disk log (persistent)

Everything written to the pty is appended to a log file on disk
(`~/.cache/atch/<session>.log`). Once the log reaches its size limit, the
oldest output is dropped. The log persists across everything:

- **Detach / re-attach** — re-attaching to a running session replays the
  log before the live stream begins.
- **Session exit** — once the program exits, the log remains on disk.
  Running `atch mysession` again starts a fresh session but first shows
  the log from the previous one, so you know what it did. Use
  `atch list -a` to see all sessions that still have a log, including exited ones.
- **Machine reboot** — the log file survives a reboot. The next time you
  open the session with `atch mysession` you see the saved output before the
  new shell starts.
- **Crash recovery** — if the session process is killed unexpectedly, the
  log stays on disk.

The strict `atch attach` does not replay the log of a session that is no longer
running; it only reports the error. Use `atch log` to read such a log.

This is fundamentally different from `tmux` and `screen`, which hold history
only in memory, and from `dtach`, which keeps none. When the process exits or
the machine restarts, their output is gone. With `atch` the raw byte stream
stays on disk until newer output replaces it or you clear it with `atch clear`
(or `atch clear <session>`).

To inspect the log without attaching to the session, use `atch log` or `atch tail`:

```sh
atch log mysession           # everything
atch tail mysession          # last 10 lines
atch tail -n 50 mysession    # last 50 lines
atch tail -f mysession       # follow live output
```

This works whether the session is running, exited, or from a previous boot.

The log cap is 1 MB by default. When the log outgrows it, the oldest quarter is
dropped, so the log holds between 768 KB and 1 MB of the most recent output. You
can change the cap per session with `-C`:

```sh
atch -C 4m new mysession       # 4 MB cap
atch -C 128k start daemon      # 128 KB cap
atch -C 0 start daemon         # no log at all
```

When the log is disabled with `-C 0`, re-attaching to a **running** session
still replays recent output from the in-memory ring buffer. Only cold replay
of a dead session (after the master has exited) is unavailable.

<details>
<summary>Change the default when building</summary>

To change the compiled-in default, build with:

```sh
make clean
make CC="gcc -DLOG_MAX_SIZE=$((4*1024*1024))"
```

Setting it through `CC` keeps the makefile's own `CFLAGS`, which hold the
optimization level and the version number.

</details>

### In-memory ring buffer

While the session is running, `atch` maintains a 128 KB ring buffer of the most
recent output in the master process. It is replayed when there is no on-disk log
to read, for example when logging is disabled with `-C 0`, and when you resume
an attached client that you suspended with `^Z`.

The ring is lost when the master exits; the on-disk log covers that case.

<details>
<summary>Change the size when building</summary>

To adjust the ring size, build with:

```sh
make clean
make CC="gcc -DSCROLLBACK_SIZE=$((256*1024))"
```

The value must be a power of two.

</details>

### Clearing history

To wipe the on-disk log and start clean on the next attach:

```sh
atch clear            # inside a session — clears the current session's log
atch clear mysession  # from outside — clear a named session's log
```

To completely remove a session that is no longer running (deletes the log and any leftover socket and `.ppid` files):

```sh
atch rm mysession     # remove one stale or exited session
atch rm -a            # remove all stale and exited sessions at once
```

`rm` refuses to touch a running session — use `atch kill` first if you want to stop and remove it.

To clear the log automatically whenever you run `clear`, add a shell function
to your `.bashrc` / `.zshrc`:

```sh
clear() { command clear; [ -z "$ATCH_SESSION" ] || atch -q clear; }
```

This only fires for the literal `clear` command, not for full-screen programs
like `vim` or `htop` that also erase the terminal.

## Why C and a static binary?

`atch` opens pseudo-terminals, listens on Unix sockets and forwards bytes. These are
system calls, and C maps to them directly: no runtime, no framework, no interpreter
to start. The Linux release binaries are linked statically against
[musl libc](https://musl.libc.org/), so you can copy the one file to any Linux
machine, from a bare container to an old server, and it runs. The FreeBSD ones are
static too.

## Backward compatibility

The original flag-based syntax is still supported:

```
atch -a <session>              # same as: atch attach <session>
atch -A <session> [cmd...]     # same as: atch [<session> [cmd...]]
atch -c <session> [cmd...]     # same as: atch new <session> [cmd...]
atch -n <session> [cmd...]     # same as: atch start <session> [cmd...]
atch -N <session> [cmd...]     # same as: atch run <session> [cmd...]
atch -p <session>              # same as: atch push <session>
atch -k <session>              # same as: atch kill <session>
atch -l                        # same as: atch list
atch -i                        # same as: atch current
```

Existing scripts do not need to be updated. The one difference is that `-A`, `-c`
and `-n` do not print the "created" or "started" confirmation.

## License

Free software under the GNU General Public License, version 3 or later
(`GPL-3.0-or-later`). See [LICENSE](LICENSE).

Based on [dtach](https://github.com/crigler/dtach), Copyright (C) 2001, 2004-2016
Ned T. Crigler, which is licensed under the GPL, version 2 or later.
