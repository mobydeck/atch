# atch

`atch` is a small C utility that lets you attach and detach terminal sessions,
similar to the detach feature of `screen/tmux` — but without the terminal emulation,
multiple windows, or other overhead.

**The key property of `atch` is transparency.** It does not interpose a
terminal emulator between you and your program. The raw byte stream flows
directly from the pty to your terminal, exactly as if you had run the program
in a plain shell. This means:

- **Mouse works.** Mouse reporting, click events, and drag sequences pass
  through unmodified. No escape-sequence re-encoding, no `set -g mouse on`,
  no fighting with terminfo databases.
- **Scroll works.** Programs that use the alternate screen buffer, or that
  emit their own scroll sequences, behave identically inside and outside an
  `atch` session. There is nothing to configure.
- **Colors and graphics work.** True-color, sixel, kitty graphics, OSC
  sequences — all pass through untouched.
- **`$TERM` is unchanged.** `atch` does not set or override your terminal
  type. The program sees exactly the same `$TERM` your shell uses.

In contrast, `tmux` and `screen` implement their own terminal emulators.
They re-encode the output stream, which frequently breaks mouse support,
scroll behavior, and newer terminal features unless you find and apply the
right obscure configuration knob — and then remember it on every new machine.
With `atch` there is nothing to remember, because there is nothing in the way.

When a program runs inside an `atch` session it is protected from the
controlling terminal. You can detach from it, disconnect, and re-attach later
from the same or a different terminal, and the program keeps running
undisturbed.

**Session history survives everything.** Everything written to the terminal
is appended to a persistent log file on disk, which keeps up to 1 MB of the most
recent output by default. When you open the session again — whether it is still
running, crashed, or you have rebooted the machine — that history is replayed
to your terminal first, so you can see what happened and pick up right where
you left off. No plugins, no configuration, no manual `script` wrappers. Other
session managers keep history only in memory, if at all: when the process dies
or the machine reboots, the output is gone. With `atch` it stays on disk until
you clear it or newer output replaces it.

## Features

- Attach and detach from running programs
- Multiple clients can attach to the same session simultaneously
- **No terminal emulation** — raw output stream is passed through unchanged
- Sessions keep running when you disconnect; their history also survives crashes and reboots
- **Session history on disk** — recent output (1 MB by default, configurable) is saved and replayed on re-attach
- **History survives process exit** — re-opening a session shows its saved output before starting fresh
- Push stdin directly to a running session
- Read a session's log without attaching to it
- Rename sessions, even from inside
- List sessions with liveness status; `list -a` also shows exited sessions that still have a log on disk
- **One-command cleanup** — `rm <session>` or `rm -a` removes stale/exited sessions and their logs
- Prevents accidental recursive self-attach
- Tab completion for bash and zsh
- Tiny and auditable

## Installation

The easiest way to get `atch` is to download a pre-built binary from the
[GitHub releases page](https://github.com/mobydeck/atch/releases). The release
binaries are statically linked against musl libc — they run on any Linux
distribution with no dependencies. Just download and extract:

```sh
arch=$(uname -m | sed 's/x86_64/amd64/;s/aarch64/arm64/')
curl -Lo atch.tgz https://github.com/mobydeck/atch/releases/latest/download/atch-linux-${arch}.tgz
tar -xzf atch.tgz atch
sudo mv atch /usr/local/bin/
rm -f atch.tgz
```

Or download the `.tgz` from the releases page and extract it manually. It also
contains the manual page (`atch.1`) and the [shell completion](#shell-completion).

## Why C and a static binary?

`atch` sits between your keyboard and your running program at the lowest
level of the Unix process model: it opens pseudo-terminals, manages Unix
domain sockets, and forwards raw byte streams. These are system-level
operations that map directly to C system calls. There is no meaningful
runtime overhead to hide, no framework to bring in, and no interpreter to
start — the binary does exactly what it advertises and nothing else.

The release binaries are statically linked against
[musl libc](https://musl.libc.org/). A static musl binary is a
**single self-contained file** that carries everything it needs. You copy
it to any Linux machine — Ubuntu, Debian, Alpine, RHEL, a bare container
image, a two-year-old distro — and it runs. There are no shared library
version mismatches, no `apt install`, no `LD_LIBRARY_PATH` gymnastics. For
a small tool you want to drop onto servers and forget about, a static binary
is the right default.

## Building from source

```sh
make
```

This needs GNU make and a C compiler. The makefile calls `gcc`; use
`make CC=cc` if your compiler has another name.

- **Linux:** the binary is linked statically, so the static C library must be
  installed (`glibc-static` on RHEL and Fedora). `make build-docker` builds the
  same kind of musl binary as the releases, using an Alpine container.
- **macOS:** install the Xcode command line tools (`xcode-select --install`).
  The binary is linked dynamically.
- **FreeBSD:** install `gmake` and run `gmake CC=cc`. FreeBSD is not covered by
  the automated tests.

To install the binary and the bash completion under `/usr/local`:

```sh
sudo make install
```

Set `PREFIX` for another place, for example `make install PREFIX="$HOME/.local"`, and
`DESTDIR` to build a package. The manual page is included if you have built it
with `make man`, which needs [pandoc](https://pandoc.org/). `make uninstall` with
the same settings removes the files again.

## Shell completion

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

Sessions are identified by name. A bare name (no `/`) is stored as a socket
under `~/.cache/atch/`. A name containing `/` is used as-is as a filesystem path.

If no command is given, `$SHELL` is used.

A session that has the same name as a command, such as `log`, needs the command
spelled out: `atch attach log`.

## Commands

| Command | Description |
|---------|-------------|
| `atch [<session> [cmd...]]` | Attach to a session, or create it if it doesn't exist (default behavior). Prints a confirmation when a new session is created. |
| `attach <session>` | Strict attach — fail if the session does not exist. |
| `new <session> [cmd...]` | Create a new session and attach to it. Prints a confirmation before attaching. |
| `start <session> [cmd...]` | Create a new session, detached (atch exits immediately). Prints a confirmation on success. |
| `run <session> [cmd...]` | Like `start`, but atch stays in the foreground instead of daemonizing. |
| `push <session>` | Copy stdin verbatim to the session. |
| `kill [-f] <session>` | Gracefully stop a session and its foreground job (SIGTERM, then SIGKILL after 5 s if needed). With `-f` / `--force`, skip the grace period and send SIGKILL immediately. |
| `clear [<session>]` | Truncate the on-disk session log. Defaults to the current session when run inside one. |
| `log [-f] [-n N] <session>` | Print the session log, or only its last N lines. Works for both running and exited sessions. With `-f`, follow new output as it is written (useful for monitoring a running session without attaching). |
| `tail [-f] [-n N] <session>` | Like `log`, but print only the last 10 lines unless `-n` says otherwise. |
| `list [-a]` | List sessions. Shows `[attached]` when a client is connected, `[stale]` for leftover sockets with no running master. With `-a`, also shows `[exited]` sessions that have a log file but are no longer running. Prints `(no sessions)` when the list is empty. Covers only sessions in the default directory, not those created with a path. |
| `rm [-a] [<session>]` | Remove a session and its log. Refuses if the session is currently running — use `kill` first. Works on stale (socket exists but process is dead) and exited (log only) sessions. With `-a`, sweeps all stale and exited sessions in the default directory at once; remove sessions created with a path one by one. |
| `rename [<session>] <name>` | Give a session a new name, whether it is running or not. Renames the current session if only the new name is given. |
| `current` | Print the current session name and exit 0 if inside a session; exit 1 silently if not. Relies on `ATCH_SESSION` (see [Session storage](#session-storage)). |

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

**Start a shell session named `work` and attach to it:**
```sh
atch work
```

**Start a specific command in a named session:**
```sh
atch new build -- make -j4
```

**Attach to an existing session, creating it if needed:**
```sh
atch work
```

**Strict attach — fail if the session is not running:**
```sh
atch attach work
```

**Detach** from a running session: press `^\` (Ctrl-\\). The session and its
program keep running.

**Re-attach** later:
```sh
atch work
```

**Run a command fully detached (no terminal needed):**
```sh
atch start daemon myserver
# atch: session 'daemon' started
```

Use `-q` to suppress confirmation messages in scripts:
```sh
atch start -q daemon myserver
```

**Send keystrokes to a running session:**
```sh
printf 'ls -la\n' | atch push work
```

**Use a custom detach character:**
```sh
atch -e '^A' attach work
```

**List all sessions:**
```sh
atch list
```

**List sessions including those that have exited but still have a log:**
```sh
atch list -a
```

**Inspect the last 20 lines of a session log:**
```sh
atch tail -n 20 work
```

**Read or search the whole log:**
```sh
atch log work | less -R
atch log work | grep -a error
```

**Attach, but replay only the last 100 lines:**
```sh
atch attach -n 100 work
```

**Rename a session:**
```sh
atch rename work project   # from anywhere
atch rename project        # from inside the session
```

**Keep a shell open after the command ends:**
```sh
atch new build -- sh -c 'make -j4; exec "$SHELL"'
```

**Follow a session's output without attaching:**
```sh
atch tail -f work
```

**Kill a session:**
```sh
atch kill work
```

**Remove a stale or exited session (socket + log):**
```sh
atch rm crashed-job
```

**Sweep all stale and exited sessions in one go:**
```sh
atch rm -a
```

## Session storage

By default, session sockets are stored in `~/.cache/atch/`. The directory is
created automatically, including `~/.cache` if it does not yet exist.

When `$HOME` is unset or empty, `atch` looks up the home directory from the
system user database (`/etc/passwd`). If that also yields nothing useful (or
points to `/`), sockets fall back to `/tmp/.atch-<uid>/`.

The session directory must be a real directory (not a symlink), owned by you,
with mode `0700`. `atch` creates it that way and refuses to use it otherwise.
If you see `refusing to use directory with mode ...`, fix it with:

```sh
chmod 700 ~/.cache/atch
```

Set `ATCH_SESSION_DIR` to keep the sessions somewhere else:

```sh
export ATCH_SESSION_DIR=/srv/me/atch
```

It must be an absolute path without colons, and the same rules for the owner and
mode apply. `atch` only sees the sessions in the directory that is currently set.

These permissions are the only access control: any process that runs as your user
can read, type into and stop your sessions, and other users cannot.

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

To change the compiled-in default, build with:

```sh
make clean
make CC="gcc -DLOG_MAX_SIZE=$((4*1024*1024))"
```

Setting it through `CC` keeps the makefile's own `CFLAGS`, which hold the
optimization level and the version number.

### In-memory ring buffer

While the session is running, `atch` maintains a 128 KB ring buffer of the most
recent output in the master process. It is replayed when there is no on-disk log
to read, for example when logging is disabled with `-C 0`, and when you resume
an attached client that you suspended with `^Z`.

The ring is lost when the master exits; the on-disk log covers that case.

To adjust the ring size, build with:

```sh
make clean
make CC="gcc -DSCROLLBACK_SIZE=$((256*1024))"
```

The value must be a power of two.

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
