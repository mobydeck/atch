#!/bin/sh
# Integration tests for atch.
# Usage: sh tests/test.sh <path-to-atch-binary>
# Runs entirely in /tmp so it never touches real session state.

ATCH="${1:-./atch}"

# ── test framework ──────────────────────────────────────────────────────────

PASS=0
FAIL=0
T=0

ok() {
    T=$((T + 1)); PASS=$((PASS + 1))
    printf "ok %d - %s\n" "$T" "$1"
}

fail() {
    T=$((T + 1)); FAIL=$((FAIL + 1))
    printf "not ok %d - %s\n" "$T" "$1"
    [ -n "$2" ] && printf "  # expected : %s\n  # got      : %s\n" "$2" "$3"
}

assert_eq() {
    if [ "$2" = "$3" ]; then ok "$1"; else fail "$1" "$2" "$3"; fi
}

assert_contains() {
    case "$3" in *"$2"*) ok "$1" ;; *) fail "$1" "(contains '$2')" "$3" ;; esac
}

assert_not_contains() {
    case "$3" in *"$2"*) fail "$1" "(not contain '$2')" "$3" ;; *) ok "$1" ;; esac
}

assert_exit() {
    if [ "$2" = "$3" ]; then ok "$1"; else fail "$1" "exit $2" "exit $3"; fi
}

run() { out=$("$@" 2>&1); rc=$?; }

# ── isolation ────────────────────────────────────────────────────────────────

TESTDIR=$(mktemp -d)
export HOME="$TESTDIR"
trap 'rm -rf "$TESTDIR"' EXIT

printf "TAP version 13\n"

# ── helpers ──────────────────────────────────────────────────────────────────

# Wait until the session socket appears (up to 1 s).
wait_socket() {
    local i=0
    while [ $i -lt 20 ]; do
        [ -S "$HOME/.cache/atch/$1" ] && return 0
        sleep 0.05
        i=$((i + 1))
    done
    return 1
}

# Add TAP lines printed by another test program to our own.
# Usage: fold_tap <prefix> <output>
fold_tap() {
    local line
    printf "%s\n" "$2" > "$TESTDIR/fold_tap"
    while IFS= read -r line; do
        case "$line" in
            ok\ *)     ok "$1$(printf "%s\n" "$line" | sed 's/^ok [0-9 ]*- //')" ;;
            not\ ok\ *) fail "$1$(printf "%s\n" "$line" | sed 's/^not ok [0-9 ]*- //')" ;;
            "#"*)      printf "%s\n" "$line" ;;
        esac
    done < "$TESTDIR/fold_tap"
}

# Kill a named session and wait for its socket to vanish.
tidy() { "$ATCH" kill "$1" >/dev/null 2>&1; sleep 0.05; }

# ── slow tests ───────────────────────────────────────────────────────────────
# These mostly wait and do not depend on anything else, so start them now, each
# with a home directory of its own. Their results are reported further down.

TESTS_DIR=$(CDPATH= cd -- "$(dirname "$0")" && pwd)

# Usage: background <name> <command...>
background() {
    local name="$1"
    shift
    mkdir "$TESTDIR/$name"
    (
        export HOME="$TESTDIR/$name"
        "$@" > "$TESTDIR/$name.out" 2>&1
        echo "$?" > "$TESTDIR/$name.rc"
    ) &
    eval "pid_$(echo "$name" | tr - _)=$!"
}

# Sets rc to the exit status of a command started with background.
wait_for_background() {
    eval "wait \"\$pid_$(echo "$1" | tr - _)\""
    rc=$(cat "$TESTDIR/$1.rc")
}

fd_leak() (
    ulimit -n 64 2>/dev/null || true
    LEAK_FAIL=0
    i=0
    while [ $i -lt 50 ]; do
        out=$("$ATCH" start "leak-$i" sleep 999 2>&1)
        lrc=$?
        if [ "$lrc" -ne 0 ]; then
            LEAK_FAIL=1
            break
        fi
        "$ATCH" kill "leak-$i" >/dev/null 2>&1
        sleep 0.02
        i=$((i + 1))
    done
    i=0; while [ $i -lt 50 ]; do "$ATCH" kill "leak-$i" >/dev/null 2>&1; i=$((i + 1)); done
    exit $LEAK_FAIL
)

background fd-leak fd_leak
if command -v python3 >/dev/null 2>&1; then
    export PYTHONDONTWRITEBYTECODE=1
    for name in replay clients sessions kill; do
        background "$name" python3 "$TESTS_DIR/test_$name.py" "$ATCH"
    done
fi

# ── 1. help / version ────────────────────────────────────────────────────────

run "$ATCH" --help
assert_exit   "help: --help exits 0"      0 "$rc"
assert_contains "help: --help shows usage"  "Usage:" "$out"

run "$ATCH" -h
assert_exit   "help: -h exits 0"          0 "$rc"
assert_contains "help: -h shows usage"    "Usage:" "$out"

run "$ATCH" "?"
assert_exit   "help: ? exits 0"           0 "$rc"
assert_contains "help: ? shows usage"     "Usage:" "$out"

run "$ATCH" --version
assert_exit     "version: exits 0"        0 "$rc"
assert_contains "version: shows version"  "version" "$out"

# ── 2. start command ─────────────────────────────────────────────────────────

run "$ATCH" start
assert_exit     "start: no session → exit 1"        1 "$rc"
assert_contains "start: no session → message"       "No session was specified" "$out"

run "$ATCH" start s-basic sleep 999
assert_exit     "start: exits 0"                    0 "$rc"
assert_contains "start: prints confirmation"        "session 's-basic' started" "$out"
tidy s-basic

# quiet flag after session name
run "$ATCH" start s-quiet -q sleep 999
assert_exit     "start -q: exits 0"                 0 "$rc"
assert_eq       "start -q: no output"               "" "$out"
tidy s-quiet

# quiet flag before session name (new-style option position)
run "$ATCH" start -q s-qpre sleep 999
assert_exit     "start -q (pre-session): exits 0"   0 "$rc"
assert_eq       "start -q (pre-session): no output" "" "$out"
tidy s-qpre

# already running
run "$ATCH" start s-dup sleep 999
run "$ATCH" start s-dup sleep 999
assert_exit     "start: already running → exit 1"   1 "$rc"
assert_contains "start: already running message"    "already running" "$out"
tidy s-dup

# bad command
run "$ATCH" start s-badcmd __atch_no_such_cmd__
assert_exit     "start: bad command → exit 1"       1 "$rc"
assert_contains "start: bad command message"        "could not execute" "$out"

# short alias 's'
run "$ATCH" s s-alias sleep 999
assert_exit     "start alias 's': exits 0"          0 "$rc"
assert_contains "start alias 's': confirmation"     "session 's-alias' started" "$out"
tidy s-alias

# legacy -n
run "$ATCH" -n s-legacy sleep 999
assert_exit     "legacy -n: exits 0"                0 "$rc"
tidy s-legacy

# ── 3. list command ───────────────────────────────────────────────────────────

run "$ATCH" list
assert_exit  "list: empty → exits 0"                0 "$rc"
assert_eq    "list: empty → (no sessions)"          "(no sessions)" "$out"

# quiet suppresses the empty message
run "$ATCH" -q list
assert_exit  "list -q: empty → exits 0"             0 "$rc"
assert_eq    "list -q: empty → no output"           "" "$out"

# with a running session
"$ATCH" start s-list sleep 999
run "$ATCH" list
assert_exit     "list: shows running session → exits 0"    0 "$rc"
assert_contains "list: shows session name"                 "s-list" "$out"
assert_not_contains "list: no [stale] for live session"    "[stale]" "$out"

# quiet still shows session data (only suppresses meta-messages)
run "$ATCH" -q list
assert_contains "list -q: still shows session data"        "s-list" "$out"

# short aliases
run "$ATCH" l
assert_contains "list alias 'l': works"   "s-list" "$out"
run "$ATCH" ls
assert_contains "list alias 'ls': works"  "s-list" "$out"

# legacy -l
run "$ATCH" -l
assert_contains "legacy -l: works"        "s-list" "$out"

tidy s-list

run "$ATCH" list
assert_eq "list: back to empty after kill" "(no sessions)" "$out"

# list -a: exited sessions (log without socket) appear with [exited]
# Clear any logs left over from earlier tidy'd sessions so they don't pollute.
rm -f "$HOME/.cache/atch"/*.log 2>/dev/null || true
# Simulate an exited session by planting an orphaned log file (no socket).
mkdir -p "$HOME/.cache/atch"
printf "some output\n" > "$HOME/.cache/atch/s-exited.log"
run "$ATCH" list
assert_not_contains "list: exited session absent without -a" "s-exited" "$out"
run "$ATCH" list -a
assert_exit     "list -a: exits 0"                    0 "$rc"
assert_contains "list -a: shows exited session"       "s-exited" "$out"
assert_contains "list -a: marks as [exited]"          "[exited]" "$out"

# clean up the exited log before the next checks so it doesn't pollute [exited]
rm -f "$HOME/.cache/atch/s-exited.log"

# running session is NOT shown as [exited] under -a
"$ATCH" start s-listrun sleep 999
run "$ATCH" list -a
assert_contains     "list -a: running session still listed"  "s-listrun" "$out"
assert_not_contains "list -a: running session not [exited]"  "[exited]" "$out"
tidy s-listrun
rm -f "$HOME/.cache/atch/s-listrun.log"

# list -a with no sessions and no logs → (no sessions)
run "$ATCH" list -a
assert_exit "list -a: empty → exits 0"           0 "$rc"
assert_eq   "list -a: empty → (no sessions)"     "(no sessions)" "$out"

# ── 4. stale session ─────────────────────────────────────────────────────────
# Use 'run' (dontfork master stays in foreground) so we get the master PID
# directly via $!.  kill -9 leaves the socket file on disk but removes the
# listener → ECONNREFUSED → list shows [stale].

"$ATCH" run s-stale sleep 99999 &
STALE_MASTER_PID=$!
wait_socket s-stale
kill -9 "$STALE_MASTER_PID" 2>/dev/null
sleep 0.1

run "$ATCH" list
assert_contains "list: stale session shows [stale]" "[stale]" "$out"

# clean up orphaned child and leftover socket
for p in $(ls /proc | grep -E '^[0-9]+$'); do
    [ -f "/proc/$p/cmdline" ] || continue
    cmd=$(tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null)
    case "$cmd" in *"sleep 99999"*) kill "$p" 2>/dev/null ;; esac
done
rm -f "$HOME/.cache/atch/s-stale"

# ── 5. kill command ───────────────────────────────────────────────────────────

run "$ATCH" kill
assert_exit     "kill: no session → exit 1"          1 "$rc"
assert_contains "kill: no session → message"         "No session was specified" "$out"

run "$ATCH" kill s-noexist
assert_exit     "kill: nonexistent → exit 1"         1 "$rc"
assert_contains "kill: nonexistent → message"        "does not exist" "$out"

"$ATCH" start s-kill sleep 999
run "$ATCH" kill s-kill
assert_exit     "kill: running → exit 0"             0 "$rc"
assert_contains "kill: prints stopped"               "stopped" "$out"

run "$ATCH" kill s-kill
assert_exit     "kill: already gone → exit 1"        1 "$rc"
assert_contains "kill: already gone → message"       "does not exist" "$out"

# legacy -k
"$ATCH" start s-legkill sleep 999
run "$ATCH" -k s-legkill
assert_exit     "legacy -k: exits 0"                 0 "$rc"
assert_contains "legacy -k: prints stopped"          "stopped" "$out"

# short alias 'k'
"$ATCH" start s-kalias sleep 999
run "$ATCH" k s-kalias
assert_exit     "kill alias 'k': exits 0"            0 "$rc"
assert_contains "kill alias 'k': prints stopped"     "stopped" "$out"

# extra args rejected
"$ATCH" start s-killextra sleep 999
run "$ATCH" kill s-killextra extra
assert_exit     "kill: extra arg → exit 1"           1 "$rc"
assert_contains "kill: extra arg → message"          "Invalid number of arguments" "$out"
tidy s-killextra

# kill -f / --force (skip SIGTERM grace period, send SIGKILL directly)
"$ATCH" start s-killf sleep 999
run "$ATCH" kill -f s-killf
assert_exit     "kill -f: exits 0"                   0 "$rc"
assert_contains "kill -f: prints killed"             "killed" "$out"

"$ATCH" start s-killf2 sleep 999
run "$ATCH" kill --force s-killf2
assert_exit     "kill --force: exits 0"              0 "$rc"
assert_contains "kill --force: prints killed"        "killed" "$out"

# -f after session name
"$ATCH" start s-killf3 sleep 999
run "$ATCH" kill s-killf3 -f
assert_exit     "kill -f (after session): exits 0"   0 "$rc"
assert_contains "kill -f (after session): killed"    "killed" "$out"

# -f on nonexistent session still reports the error
run "$ATCH" kill -f s-noexist-force
assert_exit     "kill -f: nonexistent → exit 1"      1 "$rc"
assert_contains "kill -f: nonexistent → message"     "does not exist" "$out"

# ── 6. clear command ─────────────────────────────────────────────────────────

run "$ATCH" clear
assert_exit     "clear: no session, no env → exit 1"         1 "$rc"
assert_contains "clear: no session, no env → message"        "No session was specified" "$out"

# clear a nonexistent log is silent success
run "$ATCH" clear s-noexist-clear
assert_exit "clear: no log → exits 0"                0 "$rc"
assert_eq   "clear: no log → no output"              "" "$out"

# start a session (creates the log)
"$ATCH" start s-clear sleep 999

run "$ATCH" clear s-clear
assert_exit     "clear: exits 0"                     0 "$rc"
assert_contains "clear: confirmation message"        "log cleared" "$out"

# quiet suppresses confirmation
"$ATCH" start s-clearq sleep 999
run "$ATCH" -q clear s-clearq
assert_exit "clear -q: exits 0"                      0 "$rc"
assert_eq   "clear -q: no output"                    "" "$out"

tidy s-clear
tidy s-clearq

# extra args rejected
run "$ATCH" clear s-noexist-clear extra
assert_exit     "clear: extra arg → exit 1"          1 "$rc"
assert_contains "clear: extra arg → message"         "Invalid number of arguments" "$out"

# atch clear with ATCH_SESSION set uses current session
"$ATCH" start s-clear-cur sleep 999
wait_socket s-clear-cur
run env ATCH_SESSION="$HOME/.cache/atch/s-clear-cur" "$ATCH" clear
assert_exit     "clear: current session → exit 0"    0 "$rc"
assert_contains "clear: current session → message"   "log cleared" "$out"

# atch clear with no arg uses innermost session from nested chain
"$ATCH" start s-clear-inner sleep 999
wait_socket s-clear-inner
run env ATCH_SESSION="$HOME/.cache/atch/s-clear-cur:$HOME/.cache/atch/s-clear-inner" \
        "$ATCH" clear
assert_exit     "clear: nested env no arg → exit 0"  0 "$rc"
assert_contains "clear: nested env no arg → message" "s-clear-inner" "$out"

tidy s-clear-cur
tidy s-clear-inner

# ── 7. current command ───────────────────────────────────────────────────────

run "$ATCH" current
assert_exit "current: outside session → exit 1"      1 "$rc"
assert_eq   "current: outside session → no output"   "" "$out"

# ATCH_SESSION holds the chain; a single session has no colon
run env ATCH_SESSION="$HOME/.cache/atch/mywork" "$ATCH" current
assert_exit     "current: single session → exit 0"         0 "$rc"
assert_eq       "current: single session → basename"       "mywork" "$out"

# deep path
run env ATCH_SESSION="/tmp/deep/path/proj" "$ATCH" current
assert_exit     "current: deep path → exit 0"        0 "$rc"
assert_eq       "current: deep path basename"        "proj" "$out"

# two levels of nesting: ATCH_SESSION = outer:inner
run env ATCH_SESSION="$HOME/.cache/atch/outer:$HOME/.cache/atch/inner" \
        "$ATCH" current
assert_exit     "current: nested 2 levels → exit 0"  0 "$rc"
assert_eq       "current: nested 2 levels → chain"   "outer > inner" "$out"

# three levels of nesting
run env ATCH_SESSION="/s/a:/s/b:/s/c" "$ATCH" current
assert_exit     "current: nested 3 levels → exit 0"  0 "$rc"
assert_eq       "current: nested 3 levels → chain"   "a > b > c" "$out"

# legacy -i
run "$ATCH" -i
assert_exit "legacy -i: outside session → exit 1"    1 "$rc"

# verify that ATCH_SESSION is set in the child and contains the socket path
"$ATCH" start envname-test sh -c \
    'printf "%s\n" "$ATCH_SESSION" > /tmp/atch-envname.txt'
sleep 0.1
run grep -q "envname-test" /tmp/atch-envname.txt
assert_exit "current: ATCH_SESSION set in child and contains socket path" 0 "$rc"
rm -f /tmp/atch-envname.txt

# verify that dashes (and other non-alphanumeric chars) in the binary name
# are replaced with underscores in the env var name:
# binary 'ssh2incus-atch' → env var 'SSH2INCUS_ATCH_SESSION'
DASH_ATCH="$TESTDIR/bin/ssh2incus-atch"
mkdir -p "$TESTDIR/bin"
ln -s "$ATCH" "$DASH_ATCH" 2>/dev/null || cp "$ATCH" "$DASH_ATCH"
"$DASH_ATCH" start envdash-test sh -c \
    'printf "%s\n" "$SSH2INCUS_ATCH_SESSION" > /tmp/atch-envdash.txt'
sleep 0.1
run grep -q "envdash-test" /tmp/atch-envdash.txt
assert_exit "current: dash in binary name → underscore in env var name" 0 "$rc"
"$DASH_ATCH" kill envdash-test >/dev/null 2>&1
rm -f /tmp/atch-envdash.txt

# ── 8. push command ───────────────────────────────────────────────────────────

run "$ATCH" push
assert_exit     "push: no session → exit 1"          1 "$rc"
assert_contains "push: no session → message"         "No session was specified" "$out"

run "$ATCH" push s-noexist-push
assert_exit     "push: nonexistent session → exit 1" 1 "$rc"

# push to a running session (cat echoes input back to pty → appears in log)
"$ATCH" start s-push cat
sleep 0.05
printf 'atch-push-marker\n' | "$ATCH" push s-push
sleep 0.1
run grep -q "atch-push-marker" "$HOME/.cache/atch/s-push.log"
assert_exit "push: data appears in session log"       0 "$rc"
tidy s-push

# extra args rejected
run "$ATCH" push s-noexist extra
assert_exit     "push: extra arg → exit 1"           1 "$rc"
assert_contains "push: extra arg → message"          "Invalid number of arguments" "$out"

# legacy -p (nonexistent session)
run "$ATCH" -p s-noexist-push
assert_exit "legacy -p: nonexistent → exit 1"        1 "$rc"

# ── 9. attach / new / open — TTY requirement ─────────────────────────────────
# All three require a TTY. Running in a non-TTY environment they must fail
# with a clear message (not a crash or silent hang).

run "$ATCH" attach s-notty
assert_exit     "attach: no tty → exit 1"            1 "$rc"
assert_contains "attach: no tty → message"           "requires a terminal" "$out"

run "$ATCH" a s-notty
assert_exit     "attach alias 'a': no tty → exit 1"  1 "$rc"
assert_contains "attach alias 'a': message"          "requires a terminal" "$out"

run "$ATCH" new s-notty
assert_exit     "new: no tty → exit 1"               1 "$rc"
assert_contains "new: no tty → message"              "requires a terminal" "$out"

run "$ATCH" n s-notty
assert_exit     "new alias 'n': no tty → exit 1"     1 "$rc"
assert_contains "new alias 'n': message"             "requires a terminal" "$out"

# default open (atch <session>) with no tty
run "$ATCH" s-notty-open
assert_exit     "open: no tty → exit 1"              1 "$rc"
assert_contains "open: no tty → message"             "requires a terminal" "$out"

# strict attach to nonexistent session still reports tty requirement first
run "$ATCH" attach s-noexist-notty
assert_exit     "attach: nonexistent + no tty → exit 1"     1 "$rc"
assert_contains "attach: nonexistent + no tty → message"    "requires a terminal" "$out"

# legacy -a
run "$ATCH" -a s-notty
assert_exit     "legacy -a: no tty → exit 1"         1 "$rc"
assert_contains "legacy -a: no tty → message"        "requires a terminal" "$out"

# legacy -A
run "$ATCH" -A s-notty
assert_exit     "legacy -A: no tty → exit 1"         1 "$rc"
assert_contains "legacy -A: message"                 "requires a terminal" "$out"

# legacy -c
run "$ATCH" -c s-notty
assert_exit     "legacy -c: no tty → exit 1"         1 "$rc"
assert_contains "legacy -c: message"                 "requires a terminal" "$out"

# ── 10. -q global option (before subcommand) ────────────────────────────────

"$ATCH" start gq-s sleep 999

run "$ATCH" -q list
assert_exit     "-q before list: exits 0"            0 "$rc"
assert_contains "-q before list: still shows data"   "gq-s" "$out"

"$ATCH" kill gq-s > /dev/null
run "$ATCH" -q list
assert_exit     "-q before list: empty → exits 0"    0 "$rc"
assert_eq       "-q before list: empty → no output"  "" "$out"

run "$ATCH" -q start gq-s2 sleep 999
assert_exit     "-q before start: exits 0"           0 "$rc"
assert_eq       "-q before start: no output"         "" "$out"
tidy gq-s2

run "$ATCH" -q clear gq-noexist
assert_exit     "-q before clear: exits 0"           0 "$rc"
assert_eq       "-q before clear: no output"         "" "$out"

# ── 11. -e / -E flag ─────────────────────────────────────────────────────────

# -e with ^X notation
run "$ATCH" start -e "^A" e-test sleep 999
assert_exit     "-e ^A: exits 0"                     0 "$rc"
assert_contains "-e ^A: confirmation"                "started" "$out"
tidy e-test

# -e with literal char
run "$ATCH" start -e "~" e-test2 sleep 999
assert_exit     "-e ~: exits 0"                      0 "$rc"
tidy e-test2

# -e with ^? (DEL)
run "$ATCH" start -e "^?" e-test3 sleep 999
assert_exit     "-e ^?: exits 0"                     0 "$rc"
tidy e-test3

# -e missing argument
run "$ATCH" start -e
assert_exit     "-e missing arg: exit 1"             1 "$rc"
assert_contains "-e missing arg: message"            "No escape character" "$out"

# -E disables detach char
run "$ATCH" start -E e-nodetach sleep 999
assert_exit     "-E: exits 0"                        0 "$rc"
assert_contains "-E: confirmation"                   "started" "$out"
tidy e-nodetach

# ── 12. -r / -R flag ─────────────────────────────────────────────────────────

for method in none ctrl_l winch; do
    run "$ATCH" start -r "$method" r-test sleep 999
    assert_exit     "-r $method: exits 0"            0 "$rc"
    tidy r-test
done

run "$ATCH" start -r badmethod r-test sleep 999
assert_exit     "-r badmethod: exit 1"               1 "$rc"
assert_contains "-r badmethod: message"              "Invalid redraw method" "$out"

run "$ATCH" start -r
assert_exit     "-r missing arg: exit 1"             1 "$rc"
assert_contains "-r missing arg: message"            "No redraw method" "$out"

for method in none move; do
    run "$ATCH" start -R "$method" R-test sleep 999
    assert_exit     "-R $method: exits 0"            0 "$rc"
    tidy R-test
done

run "$ATCH" start -R badmethod R-test sleep 999
assert_exit     "-R badmethod: exit 1"               1 "$rc"
assert_contains "-R badmethod: message"              "Invalid clear method" "$out"

run "$ATCH" start -R
assert_exit     "-R missing arg: exit 1"             1 "$rc"
assert_contains "-R missing arg: message"            "No clear method" "$out"

# ── 13. -z / -t flags ────────────────────────────────────────────────────────

run "$ATCH" start -z z-test sleep 999
assert_exit     "-z: exits 0"                        0 "$rc"
assert_contains "-z: confirmation"                   "started" "$out"
tidy z-test

run "$ATCH" start -t t-test sleep 999
assert_exit     "-t: exits 0"                        0 "$rc"
assert_contains "-t: confirmation"                   "started" "$out"
tidy t-test

# ── 14. combined / stacked flags ─────────────────────────────────────────────

# -qEzt combined in one flag
run "$ATCH" start -qEzt combo-test sleep 999
assert_exit     "combined -qEzt: exits 0"            0 "$rc"
assert_eq       "combined -qEzt: no output"          "" "$out"
tidy combo-test

# multiple separate flags before session
run "$ATCH" start -q -E -z -t combo2 sleep 999
assert_exit     "separate -q -E -z -t: exits 0"     0 "$rc"
assert_eq       "separate -q -E -z -t: no output"   "" "$out"
tidy combo2

# -e and -r together (e before r)
run "$ATCH" start -e "^B" -r none combo3 sleep 999
assert_exit     "-e + -r together: exits 0"          0 "$rc"
tidy combo3

# ── 15. -- separator ─────────────────────────────────────────────────────────

# A command that starts with - must be separated with --
run "$ATCH" start sep-test -- sleep 999
assert_exit     "-- separator: exits 0"              0 "$rc"
assert_contains "-- separator: confirmation"         "started" "$out"
tidy sep-test

# ── 16. invalid option ───────────────────────────────────────────────────────

run "$ATCH" start -x s-badopt sleep 999
assert_exit     "invalid option -x: exit 1"          1 "$rc"
assert_contains "invalid option -x: message"         "Invalid option" "$out"

# ── 17. custom socket path (name with /) ─────────────────────────────────────

CUSTOM_SOCK="$TESTDIR/custom-session"
run "$ATCH" start "$CUSTOM_SOCK" sleep 999
assert_exit     "custom path: exits 0"               0 "$rc"
assert_contains "custom path: confirmation"          "started" "$out"
[ -S "$CUSTOM_SOCK" ] && ok "custom path: socket created at given path" \
                        || fail "custom path: socket created at given path" "socket file" "not found"

run "$ATCH" list
assert_not_contains "custom path: not in default list" "custom-session" "$out"

run "$ATCH" kill "$CUSTOM_SOCK"
assert_exit     "custom path kill: exits 0"          0 "$rc"
assert_contains "custom path kill: stopped"          "stopped" "$out"

# ── 18. ATCH_SESSION env in child process ────────────────────────────────────

"$ATCH" start env-test sh -c 'echo "SESSION=$ATCH_SESSION" > /tmp/atch-env-test.txt'
sleep 0.1
run grep -q "SESSION=" /tmp/atch-env-test.txt
assert_exit "ATCH_SESSION set in child process"      0 "$rc"
rm -f /tmp/atch-env-test.txt

# ── 19. session log written on start ─────────────────────────────────────────

"$ATCH" start log-test sh -c 'printf "hello-log-test\n"; sleep 999'
sleep 0.1
run grep -q "hello-log-test" "$HOME/.cache/atch/log-test.log"
assert_exit "session output written to log"          0 "$rc"
tidy log-test

# ── 20. -C log cap flag ──────────────────────────────────────────────────────

# valid sizes: 0 (disable), k/K suffix, m/M suffix, bare bytes
run "$ATCH" start -C 0 C-test0 sleep 999
assert_exit     "-C 0: exits 0"                      0 "$rc"
assert_contains "-C 0: confirmation"                 "started" "$out"
# log file must NOT exist when logging is disabled
if [ -e "$HOME/.cache/atch/C-test0.log" ]; then
    fail "-C 0: no log file created" "no file" "file exists"
else
    ok "-C 0: no log file created"
fi
tidy C-test0

# -C before the subcommand (global pre-pass position)
run "$ATCH" -C 0 start C-global sleep 999
assert_exit     "-C 0 (global position): exits 0"    0 "$rc"
if [ -e "$HOME/.cache/atch/C-global.log" ]; then
    fail "-C 0 (global position): no log file" "no file" "file exists"
else
    ok "-C 0 (global position): no log file"
fi
tidy C-global

run "$ATCH" start -C 128k C-128k sleep 999
assert_exit     "-C 128k: exits 0"                   0 "$rc"
assert_contains "-C 128k: confirmation"              "started" "$out"
tidy C-128k

run "$ATCH" start -C 4m C-4m sleep 999
assert_exit     "-C 4m: exits 0"                     0 "$rc"
assert_contains "-C 4m: confirmation"                "started" "$out"
tidy C-4m

run "$ATCH" start -C 65536 C-bytes sleep 999
assert_exit     "-C <bytes>: exits 0"                0 "$rc"
tidy C-bytes

# missing argument
run "$ATCH" start -C
assert_exit     "-C missing arg: exit 1"             1 "$rc"
assert_contains "-C missing arg: message"            "No log size" "$out"

# invalid value
run "$ATCH" start -C foo C-bad sleep 999
assert_exit     "-C invalid: exit 1"                 1 "$rc"
assert_contains "-C invalid: message"                "Invalid log size" "$out"
run "$ATCH" start -C 99999999999999999m C-bad sleep 999
assert_contains "-C too large: message"              "Invalid log size" "$out"

# ── 21. tail command ─────────────────────────────────────────────────────────

# tail with no session
run "$ATCH" tail
assert_exit     "tail: no session → exit 1"          1 "$rc"
assert_contains "tail: no session → message"         "No session was specified" "$out"

# tail on nonexistent session (no log file)
run "$ATCH" tail s-noexist-tail
assert_exit     "tail: no log → exit 1"              1 "$rc"
assert_contains "tail: no log → message"             "no log" "$out"

# tail basic: start session that writes 20 numbered lines then sleeps
# Use zero-padded numbers so e.g. "line01" is not a substring of "line11"
"$ATCH" start s-tail sh -c \
    'i=1; while [ $i -le 20 ]; do printf "line%02d\n" $i; i=$((i+1)); done; sleep 999'
sleep 0.2
# default 10 lines: should see line11..line20 but not line01
run "$ATCH" tail s-tail
assert_exit         "tail: exits 0"                       0 "$rc"
assert_contains     "tail: shows recent line"             "line20" "$out"
assert_not_contains "tail: omits early lines"             "line01" "$out"

# -n 5: should see line16..line20
run "$ATCH" tail -n 5 s-tail
assert_exit         "tail -n 5: exits 0"                  0 "$rc"
assert_contains     "tail -n 5: shows line in range"      "line20" "$out"
assert_not_contains "tail -n 5: omits earlier lines"      "line10" "$out"

# -n with combined flag style (-n5)
run "$ATCH" tail -n5 s-tail
assert_exit         "tail -n5 (compact): exits 0"         0 "$rc"
assert_contains     "tail -n5 (compact): shows line20"    "line20" "$out"

# extra args rejected
run "$ATCH" tail s-tail extra
assert_exit     "tail: extra arg → exit 1"           1 "$rc"
assert_contains "tail: extra arg → message"          "Invalid number of arguments" "$out"

# invalid option
run "$ATCH" tail -x s-tail
assert_exit     "tail: invalid option → exit 1"      1 "$rc"
assert_contains "tail: invalid option → message"     "Invalid option" "$out"

# -n missing argument
run "$ATCH" tail -n
assert_exit     "tail -n missing arg: exit 1"        1 "$rc"
assert_contains "tail -n missing arg: message"       "-n requires an argument" "$out"

tidy s-tail

# ── 22. rm command ───────────────────────────────────────────────────────────

# rm with no session and no -a
run "$ATCH" rm
assert_exit     "rm: no session → exit 1"            1 "$rc"
assert_contains "rm: no session → message"           "No session was specified" "$out"

# rm nonexistent session (no socket, no log)
run "$ATCH" rm s-noexist-rm
assert_exit     "rm: nonexistent → exit 1"           1 "$rc"
assert_contains "rm: nonexistent → message"          "does not exist" "$out"

# rm a running session must be refused
"$ATCH" start s-rm-live sleep 999
run "$ATCH" rm s-rm-live
assert_exit     "rm: running session → exit 1"       1 "$rc"
assert_contains "rm: running session → message"      "is running" "$out"
tidy s-rm-live
rm -f "$HOME/.cache/atch/s-rm-live.log"

# rm a stale session: simulate stale via run+kill-9
"$ATCH" run s-rm-stale sleep 99999 &
RM_STALE_PID=$!
wait_socket s-rm-stale
kill -9 "$RM_STALE_PID" 2>/dev/null
sleep 0.1
printf "stale-output\n" > "$HOME/.cache/atch/s-rm-stale.log"

run "$ATCH" rm s-rm-stale
assert_exit     "rm: stale → exit 0"                 0 "$rc"
assert_contains "rm: stale → message"                "removed" "$out"
# socket and log must be gone
if [ -e "$HOME/.cache/atch/s-rm-stale" ]; then
    fail "rm: stale socket removed"   "gone" "still exists"
else
    ok   "rm: stale socket removed"
fi
if [ -e "$HOME/.cache/atch/s-rm-stale.log" ]; then
    fail "rm: stale log removed"      "gone" "still exists"
else
    ok   "rm: stale log removed"
fi

# rm an exited session (log only, no socket)
printf "exited-output\n" > "$HOME/.cache/atch/s-rm-exited.log"
run "$ATCH" rm s-rm-exited
assert_exit     "rm: exited → exit 0"                0 "$rc"
assert_contains "rm: exited → message"               "removed" "$out"
if [ -e "$HOME/.cache/atch/s-rm-exited.log" ]; then
    fail "rm: exited log removed"     "gone" "still exists"
else
    ok   "rm: exited log removed"
fi

# rm: extra arg rejected
run "$ATCH" rm s-noexist-rm extra
assert_exit     "rm: extra arg → exit 1"             1 "$rc"
assert_contains "rm: extra arg → message"            "Invalid number of arguments" "$out"

# rm -a: nothing to remove (clean state)
rm -f "$HOME/.cache/atch"/*.log 2>/dev/null || true
run "$ATCH" rm -a
assert_exit     "rm -a: nothing → exit 0"            0 "$rc"
assert_contains "rm -a: nothing → message"           "nothing to remove" "$out"

# rm -a: removes stale and exited sessions, leaves live ones alone
"$ATCH" run s-rma-stale sleep 99999 &
RMA_STALE_PID=$!
wait_socket s-rma-stale
kill -9 "$RMA_STALE_PID" 2>/dev/null
sleep 0.1
printf "stale\n" > "$HOME/.cache/atch/s-rma-stale.log"
printf "exited\n" > "$HOME/.cache/atch/s-rma-exited.log"
"$ATCH" start s-rma-live sleep 999

run "$ATCH" rm -a
assert_exit     "rm -a: exits 0"                     0 "$rc"
assert_contains "rm -a: reports removed sessions"    "removed" "$out"
assert_contains "rm -a: removes stale"               "s-rma-stale" "$out"
assert_contains "rm -a: removes exited"              "s-rma-exited" "$out"
assert_not_contains "rm -a: skips live session"      "s-rma-live" "$out"

# live session still present after rm -a
run "$ATCH" list
assert_contains "rm -a: live session still listed"   "s-rma-live" "$out"

tidy s-rma-live
rm -f "$HOME/.cache/atch/s-rma-live.log"

# rm -a with extra arg rejected
run "$ATCH" rm -a extra
assert_exit     "rm -a: extra arg → exit 1"          1 "$rc"
assert_contains "rm -a: extra arg → message"         "Invalid number of arguments" "$out"

# ── 23. no-args → usage ──────────────────────────────────────────────────────

# Invoking with zero arguments calls usage() (exits 0, prints help).
# We already consumed the binary name in main, so argc < 1 → usage().
run "$ATCH"
assert_exit     "no args: exits 0 (usage)"           0 "$rc"
assert_contains "no args: shows Usage:"              "Usage:" "$out"

# tail and rm commands appear in help
run "$ATCH" --help
assert_contains "help: shows tail command"           "tail" "$out"
assert_contains "help: shows rm command"             "rm" "$out"

# ── 23. cwd preserved after socket failure ─────────────────────────────────
# socket_with_chdir must restore cwd even when the socket operation fails.
# We create the parent dir so chdir succeeds, but the session path is bogus.

ORIG_PWD=$(pwd)
mkdir -p "$TESTDIR/sockdir"
"$ATCH" kill "$TESTDIR/sockdir/bogus" >/dev/null 2>&1
AFTER_PWD=$(pwd)
if [ "$ORIG_PWD" = "$AFTER_PWD" ]; then
    ok "cwd: preserved after failed socket operation"
else
    fail "cwd: preserved after failed socket operation" "$ORIG_PWD" "$AFTER_PWD"
    cd "$ORIG_PWD"
fi

# ── 23. fd leak: rapid session cycling under low fd limit ──────────────────
# openpty fallback leaks fds on error paths. Under a tight fd limit,
# leaked fds accumulate and eventually prevent new sessions from starting.

wait_for_background fd-leak
if [ "$rc" -eq 0 ]; then
    ok "fd-leak: 50 create/destroy cycles under ulimit -n 64"
else
    fail "fd-leak: session failed under low fd limit (possible fd leak)" "50 cycles" "failed early"
fi

# ── 23. fault injection: short socket writes are retried ───────────────────
# Force the first packet write to a socket to complete with 1 byte.
# Verifies write_all() retries correctly instead of treating short writes
# as fatal.

TESTS_DIR=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
OS_NAME=$(uname -s)

FAULT_LIB=
build_short_write_injector() {
    [ -n "$FAULT_LIB" ] && return 0
    case "$OS_NAME" in
        Darwin)
            FAULT_LIB="$TESTDIR/libshortwrite.dylib"
            cc -dynamiclib -O2 -Wall -o "$FAULT_LIB" \
                "$TESTS_DIR/preload_short_write.c" >/dev/null 2>&1 ;;
        *)
            FAULT_LIB="$TESTDIR/libshortwrite.so"
            cc -shared -fPIC -O2 -Wall -o "$FAULT_LIB" \
                "$TESTS_DIR/preload_short_write.c" -ldl >/dev/null 2>&1 ;;
    esac
}

with_short_socket_write() {
    build_short_write_injector || return 1
    case "$OS_NAME" in
        Darwin)
            env DYLD_INSERT_LIBRARIES="$FAULT_LIB" \
                DYLD_FORCE_FLAT_NAMESPACE=1 \
                ATCH_FAULT_SHORT_WRITE_ONCE=1 "$@" ;;
        *)
            env LD_PRELOAD="$FAULT_LIB" \
                ATCH_FAULT_SHORT_WRITE_ONCE=1 "$@" ;;
    esac
}

"$ATCH" start short-push sh -c 'cat'
wait_socket short-push
out=$(printf 'short-write-marker\n' | with_short_socket_write \
    "$ATCH" push short-push 2>&1)
prc=$?
assert_exit "fault: push retries short socket write" 0 "$prc"
sleep 0.2
assert_contains "fault: push data reaches session after short write" \
    "short-write-marker" "$(cat "$HOME/.cache/atch/short-push.log" 2>/dev/null)"
tidy short-push

"$ATCH" start short-kill sleep 999
wait_socket short-kill
out=$(with_short_socket_write "$ATCH" kill short-kill 2>&1)
krc=$?
assert_exit "fault: kill retries short socket write" 0 "$krc"
run "$ATCH" list
assert_not_contains "fault: session is gone after short-write kill" \
    "short-kill" "$out"
"$ATCH" kill -f short-kill >/dev/null 2>&1 || true

# ── 24. signal safety (forkpty harness) ────────────────────────────────────
# Builds and runs a C test binary that uses forkpty() to send signals
# to the exact atch attach PID. Skips gracefully if cc is unavailable.

TESTS_DIR=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
SIGNAL_HARNESS="$TESTDIR/test_signal"

if cc -o "$SIGNAL_HARNESS" "$TESTS_DIR/test_signal.c" -lutil 2>/dev/null; then
    "$ATCH" start sig-harness sleep 9999
    wait_socket sig-harness

    sig_out=$("$SIGNAL_HARNESS" "$ATCH" sig-harness 2>&1)

    fold_tap "signal: " "$sig_out"

    tidy sig-harness
else
    ok "signal: SKIP — cc not available, cannot build forkpty harness"
fi

# ── 22. start-inside-session: no [attached] when started from inside a session ──
#
# Regression test for: a session created with `atch start` from within an
# attached session must never appear as [attached] in `atch list`.
#
# Root cause: create_socket restored the original umask BEFORE calling bind(2).
# With a typical shell umask of 022, bind created the socket file with mode
# 0755 (S_IXUSR set).  chmod(0600) was called immediately after, but the
# tiny window between bind and chmod was enough for a concurrent `atch list`
# (or an immediate stat after start) to see the stale execute bit and report
# the session as [attached].
#
# Fix: use umask(0177) before bind so the socket is created directly as 0600
# (no execute bit ever present during creation).
#
# Test strategy:
#   A. Start outer-session so there is an [attached] session in the directory.
#   B. Simulate being inside outer-session by setting ATCH_SESSION.
#   C. Run `atch start inner-session` — no client must ever attach.
#   D. Check socket mode immediately: S_IXUSR must NOT be set.
#   E. Check `atch list`: inner-session must NOT show [attached].

"$ATCH" start sis-outer sleep 999
wait_socket sis-outer
SIS_OUTER_SOCK="$HOME/.cache/atch/sis-outer"

# Attach to outer via python so it shows [attached] — this mirrors the real
# scenario where the user is inside the outer session.
if command -v python3 >/dev/null 2>&1; then
    python3 - "$SIS_OUTER_SOCK" << 'PYEOF' &
import socket, struct, sys, time
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(sys.argv[1])
s.sendall(struct.pack('BB8s', 1, 0, b'\x00' * 8))  # MSG_ATTACH
time.sleep(15)
s.close()
PYEOF
    SIS_ATTACH_PID=$!
    sleep 0.1

    # Start inner-session as if we are inside outer-session (ATCH_SESSION set)
    ATCH_SESSION="$SIS_OUTER_SOCK" "$ATCH" start sis-inner sleep 999
    wait_socket sis-inner
    SIS_INNER_SOCK="$HOME/.cache/atch/sis-inner"

    # Check socket mode immediately after start: no S_IXUSR allowed.
    # The owner execute bit (S_IXUSR) is the bit 0 of the hundreds digit
    # in the 3-digit octal representation (i.e., digit is 1, 3, 5, or 7).
    # We extract the hundreds digit and test whether it is odd.
    SOCK_MODE=$(stat -c "%a" "$SIS_INNER_SOCK" 2>/dev/null || \
                stat -f "%Lp" "$SIS_INNER_SOCK" 2>/dev/null || echo "unknown")
    # Hundreds digit: remove last two chars → first char of 3-digit mode
    OWNER_DIGIT="${SOCK_MODE%??}"
    case "$OWNER_DIGIT" in
        1|3|5|7)
            fail "start-inside: socket mode must not have S_IXUSR" \
                 "owner digit 0,2,4 or 6 (no execute)" "$OWNER_DIGIT (mode $SOCK_MODE)" ;;
        *)
            ok "start-inside: socket created without S_IXUSR (mode $SOCK_MODE)" ;;
    esac

    # Check list: inner-session must NOT appear as [attached]
    run "$ATCH" list
    assert_not_contains \
        "start-inside: inner session not shown as [attached] in list" \
        "[attached]" \
        "$(echo "$out" | grep sis-inner)"

    kill $SIS_ATTACH_PID 2>/dev/null
    wait $SIS_ATTACH_PID 2>/dev/null

    tidy sis-outer
    tidy sis-inner
else
    ok "start-inside: skip (python3 not available)"
    ok "start-inside: skip (python3 not available)"
fi

# ── 23. detach-status: S_IXUSR cleared immediately after MSG_DETACH ──────────
#
# Regression test for: when the client detaches (Ctrl+\), it must send
# MSG_DETACH to the master BEFORE calling exit(0).  This ensures the master
# clears the S_IXUSR bit on the socket synchronously (within one select cycle)
# so that `atch list` never races with a stale "[attached]" status.
#
# Without the fix, the client exits without MSG_DETACH; the master only learns
# about the detach when it receives EOF on the closed fd, which can arrive after
# a `list` reads the stale S_IXUSR bit — especially on loaded systems.
#
# Strategy: use Python to simulate the two scenarios:
#   A. MSG_DETACH sent before close  → socket must lose S_IXUSR immediately
#   B. Close without MSG_DETACH      → socket loses S_IXUSR after one master
#                                       select cycle (tolerated, but slower)
#
# The critical invariant tested here is scenario A: after MSG_DETACH is sent
# and acknowledged, `list` must NOT show "[attached]".  This is the exact
# behavior enforced by the fix in process_kbd.

if command -v python3 >/dev/null 2>&1; then

    # Helper: send MSG_ATTACH, optionally MSG_DETACH, then close.
    # Usage: attach_and_detach <sock_path> <send_detach: 0|1>
    attach_and_detach() {
        python3 - "$1" "$2" << 'PYEOF'
import socket, struct, sys, time

sock_path = sys.argv[1]
send_detach = sys.argv[2] == '1'

MSG_ATTACH = 1
MSG_DETACH = 2

def pkt(msg_type):
    return struct.pack('BB8s', msg_type, 0, b'\x00' * 8)

s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(sock_path)
s.sendall(pkt(MSG_ATTACH))
time.sleep(0.05)   # let master process MSG_ATTACH and set S_IXUSR
if send_detach:
    s.sendall(pkt(MSG_DETACH))
    time.sleep(0.05)  # let master process MSG_DETACH and clear S_IXUSR
s.close()
PYEOF
    }

    # --- single session: proper MSG_DETACH flow (scenario A) ---
    "$ATCH" start det-s1 sleep 999
    wait_socket det-s1
    SOCK1="$HOME/.cache/atch/det-s1"

    attach_and_detach "$SOCK1" 1   # send MSG_DETACH before close
    sleep 0.05                     # minimal delay after close

    run "$ATCH" list
    assert_not_contains \
        "detach-status: session not shown as attached after MSG_DETACH" \
        "[attached]" "$out"

    tidy det-s1

    # --- two sessions: reproduce the multi-session attach/detach cycle ---
    # Steps mirror the exact reproduction sequence from the bug report:
    #   create s1, detach, create s2, detach,
    #   attach s1, detach, attach s2, detach → none should show [attached]
    "$ATCH" start det-a sleep 999
    "$ATCH" start det-b sleep 999
    wait_socket det-a
    wait_socket det-b
    SOCKA="$HOME/.cache/atch/det-a"
    SOCKB="$HOME/.cache/atch/det-b"

    attach_and_detach "$SOCKA" 1
    sleep 0.05
    attach_and_detach "$SOCKB" 1
    sleep 0.05
    attach_and_detach "$SOCKA" 1
    sleep 0.05

    run "$ATCH" list
    assert_not_contains \
        "detach-status: det-a not [attached] after second detach cycle" \
        "[attached]" "$out"

    attach_and_detach "$SOCKB" 1
    sleep 0.05

    run "$ATCH" list
    assert_not_contains \
        "detach-status: det-b not [attached] after detach cycle" \
        "[attached]" "$out"

    tidy det-a
    tidy det-b

else
    ok "detach-status: skip (python3 not available)"
    ok "detach-status: skip (python3 not available)"
    ok "detach-status: skip (python3 not available)"
fi

# ── 21. ATCH_SESSION ancestry protection ─────────────────────────────────────
#
# Regression test for the ATCH_SESSION stale-ancestry bug.
#
# The anti-recursion guard in attach_main must only fire when the current
# process is genuinely a descendant of the target session.  It must NOT fire
# when ATCH_SESSION merely contains the session path but the process is not
# actually running inside that session (stale env var).
#
# Because attach_main is only reached after require_tty() in the normal
# command path, we probe the guard by simulating the session's .ppid file:
#
#   • No .ppid file (or PID 0) → guard is bypassed → "does not exist" / "requires a terminal"
#   • .ppid file with a PID that IS an ancestor of the current shell → guard fires
#   • .ppid file with a PID that is NOT an ancestor (e.g. already-dead PID) → guard bypassed
#
# A session's .ppid file is written by the master and contains the PID of the
# shell process running inside the pty (the_pty.pid).

mkdir -p "$HOME/.cache/atch"

# Case A: ATCH_SESSION holds a session path, NO .ppid file exists → no block
GHOST_SOCK="$HOME/.cache/atch/ghost-session"
# No socket, no .ppid — completely absent session
run env ATCH_SESSION="$GHOST_SOCK" "$ATCH" attach ghost-session 2>&1
assert_exit "ppid-guard: no ppid file → exit 1 (not self-attach)"  1 "$rc"
assert_not_contains "ppid-guard: no ppid file → no self-attach msg" \
    "from within itself" "$out"

# Case B: .ppid file contains a dead / non-ancestor PID → guard must NOT fire
"$ATCH" start ppid-live sleep 9999
wait_socket ppid-live
PPID_SOCK="$HOME/.cache/atch/ppid-live"
# Write a PID that is definitely not an ancestor (PID 1 is init/launchd,
# which is NOT a direct ancestor of our test shell in a normal session).
# Using a large unlikely-to-exist PID is fragile; using PID 1 is safe because
# PID 1 is the root, not our direct ancestor in the process hierarchy
# (our shell's ppid is the test runner, not init).
# Actually we need a PID that is NOT in our ancestry. PID of a sleep process works.
DEAD_PID_PROC=$(sh -c 'sleep 60 >/dev/null 2>&1 & echo $!')
sleep 0.05
kill "$DEAD_PID_PROC" 2>/dev/null
wait "$DEAD_PID_PROC" 2>/dev/null
# DEAD_PID_PROC is now dead — write it as ppid
printf "%d\n" "$DEAD_PID_PROC" > "${PPID_SOCK}.ppid"
run env ATCH_SESSION="$PPID_SOCK" "$ATCH" attach ppid-live 2>&1
assert_exit "ppid-guard: dead ppid → exit 1 (not self-attach)" 1 "$rc"
assert_not_contains "ppid-guard: dead ppid → no self-attach msg" \
    "from within itself" "$out"
tidy ppid-live

# Case C: .ppid file contains the PID of our current shell → guard MUST fire
"$ATCH" start self-session sleep 9999
wait_socket self-session
SELF_SOCK="$HOME/.cache/atch/self-session"
# Write the PID of the current shell ($$) as if this process IS the shell
# running inside the session.  From atch's perspective, our process IS a
# descendant of "$$" (itself) — so the guard should trigger.
printf "%d\n" "$$" > "${SELF_SOCK}.ppid"
run env ATCH_SESSION="$SELF_SOCK" "$ATCH" attach self-session 2>&1
assert_exit "ppid-guard: self as ppid → blocked exit 1" 1 "$rc"
assert_contains "ppid-guard: self as ppid → self-attach msg" \
    "from within itself" "$out"
tidy self-session







# ── 24. strict attach does not replay log for dead sessions ────────────────
# atch attach <session> must not dump the log when the session has exited.
# Use 'atch tail' to view logs explicitly.

rm -f "$HOME/.cache/atch"/*.log 2>/dev/null || true
"$ATCH" start ghost sh -c 'printf "ghost-marker\n"; exit 0'
sleep 0.3

run "$ATCH" attach ghost
assert_exit "ghost: strict attach to exited session → exit 1" 1 "$rc"
assert_not_contains "ghost: attach does not replay log" "ghost-marker" "$out"
rm -f "$HOME/.cache/atch/ghost.log"

# ── session lifecycle regressions ────────────────────────────────────────────

wait_gone() {
    local i=0
    while [ $i -lt 40 ]; do
        [ ! -e "$HOME/.cache/atch/$1" ] && return 0
        sleep 0.05
        i=$((i + 1))
    done
    return 1
}

# A command that cannot be executed must not leave a socket behind, whichever
# of the master's own exit and its parent's SIGTERM comes first.
i=0
while [ $i -lt 40 ]; do
    "$ATCH" start "badcmd-$i" /no/such/command >/dev/null 2>&1
    i=$((i + 1))
done
sleep 0.3
assert_eq "start: failed commands leave no stale sessions" "0" \
    "$("$ATCH" list | grep -c badcmd)"

# A job in its own process group must not shield the session from kill -f.
"$ATCH" start kill-job sh -c 'set -m; sleep 999; sleep 999'
sleep 0.2
run "$ATCH" kill -f kill-job
assert_exit "kill -f: session with a foreground job → exit 0" 0 "$rc"
wait_gone kill-job
assert_exit "kill -f: session with a foreground job is gone" 0 "$?"

# Killing a session from inside it must take the session down, not just atch.
"$ATCH" start kill-self sh -c "set -m; sleep 0.2; '$ATCH' kill -f kill-self; sleep 999"
sleep 0.2
wait_gone kill-self
assert_exit "kill -f: from inside the session, session is gone" 0 "$?"

# A -> B -> A: inside B (innermost), A must stay blocked although only B's
# shell can be verified by PID.
"$ATCH" start chain-a sleep 999
"$ATCH" start chain-b sleep 999
wait_socket chain-a
wait_socket chain-b
CHAIN="$HOME/.cache/atch/chain-a:$HOME/.cache/atch/chain-b"
printf "%d\n" "$$" > "$HOME/.cache/atch/chain-b.ppid"
run env ATCH_SESSION="$CHAIN" "$ATCH" attach chain-a
assert_contains "ancestry: outer session blocked from nested one" "from within itself" "$out"
printf "999999\n" > "$HOME/.cache/atch/chain-b.ppid"
run env ATCH_SESSION="$CHAIN" "$ATCH" attach chain-a
assert_not_contains "ancestry: leaked chain does not block" "from within itself" "$out"
tidy chain-a
tidy chain-b

# rm cleans up everything a crashed master leaves behind.
"$ATCH" run rm-ppid sleep 999 >/dev/null 2>&1 &
RM_PID=$!
wait_socket rm-ppid
sleep 0.1
kill -9 "$RM_PID" 2>/dev/null
wait "$RM_PID" 2>/dev/null
"$ATCH" rm rm-ppid >/dev/null 2>&1
assert_eq "rm: stale session leaves no files" "" "$(ls "$HOME/.cache/atch" | grep rm-ppid)"

# clear on a running session: later output starts at the top of the file.
"$ATCH" start clear-live sh -c 'echo before; sleep 0.6; echo after; sleep 999'
sleep 0.2
"$ATCH" clear clear-live >/dev/null
sleep 0.8
assert_eq "clear: running session's log holds only later output" "after" \
    "$(tr -d '\r\n' < "$HOME/.cache/atch/clear-live.log" | tr '\000' '@')"
tidy clear-live

# tail -f follows the log across rotations: no gap, no repeat.
"$ATCH" -C 8k start tail-rot sh -c \
    'i=0; while [ $i -lt 1500 ]; do i=$((i+1)); echo "n $i"; [ $((i % 50)) = 0 ] && sleep 0.05; done; sleep 999'
"$ATCH" tail -n 100000 -f tail-rot > "$TESTDIR/tail-rot" &
TAIL_PID=$!
i=0
while [ $i -lt 100 ] && ! grep -q '^n 1500' "$TESTDIR/tail-rot"; do sleep 0.1; i=$((i + 1)); done
kill "$TAIL_PID" 2>/dev/null
wait "$TAIL_PID" 2>/dev/null
tidy tail-rot
assert_eq "tail -f: every line exactly once across rotations" "ok" "$(tr -d '\r' < "$TESTDIR/tail-rot" |
    awk '$1 == "n" { if (seen && $2 != prev + 1) bad = 1; prev = $2; seen = 1 }
         END { print (!bad && prev == 1500) ? "ok" : "last=" prev " bad=" bad }')"

# tail -f ends once its reader has gone away.
"$ATCH" start tail-pipe sh -c 'while :; do echo x; sleep 0.05; done'
sleep 0.2
mkfifo "$TESTDIR/tail.fifo"
"$ATCH" tail -f tail-pipe > "$TESTDIR/tail.fifo" 2>/dev/null &
TAIL_PID=$!
head -n 1 < "$TESTDIR/tail.fifo" >/dev/null
sleep 0.8
kill -9 "$TAIL_PID" 2>/dev/null
assert_exit "tail -f: exits when the pipe closes" 1 "$?"
wait "$TAIL_PID" 2>/dev/null
tidy tail-pipe

if command -v python3 >/dev/null 2>&1; then
    # The [attached] mark is already clear when the detaching client exits.
    "$ATCH" start detach-sync cat
    wait_socket detach-sync
    out=$(python3 - "$ATCH" "$HOME/.cache/atch/detach-sync" << 'PYEOF'
import os, pty, select, sys, time
atch, sock = sys.argv[1:]
stale = 0
for _ in range(15):
    pid, fd = pty.fork()
    if pid == 0:
        os.execv(atch, [atch, "attach", "detach-sync"])
    end = time.time() + 2
    while not os.stat(sock).st_mode & 0o100 and time.time() < end:
        if select.select([fd], [], [], 0.005)[0]:
            os.read(fd, 4096)
    os.write(fd, b"\x1c")
    try:
        while os.read(fd, 4096):
            pass
    except OSError:
        pass
    os.waitpid(pid, 0)
    stale += bool(os.stat(sock).st_mode & 0o100)
    os.close(fd)
print(stale)
PYEOF
)
    assert_eq "detach: never [attached] once the client has exited" 0 "$out"
    tidy detach-sync

    # More clients than select() can track must not take the session down.
    if (ulimit -n 3000) 2>/dev/null; then
        (ulimit -n 3000; "$ATCH" start many-clients sleep 999)
        wait_socket many-clients
        out=$(ulimit -n 3000; python3 - "$HOME/.cache/atch/many-clients" << 'PYEOF'
import socket, sys, time
conns = []
for i in range(1200):
    s = socket.socket(socket.AF_UNIX)
    for _ in range(100):
        try:
            s.connect(sys.argv[1])
            break
        except (BlockingIOError, ConnectionRefusedError):
            time.sleep(0.01)
    else:
        sys.exit("refused after %d" % i)
    conns.append(s)
print("ok")
PYEOF
)
        assert_eq "clients: 1200 connections accepted or dropped" "ok" "$out"
        sleep 0.2
        run "$ATCH" list
        assert_contains "clients: session survives" "many-clients" "$out"
        tidy many-clients
    fi
fi

# ── terminal replay ──────────────────────────────────────────────────────────

if cc -I"$TESTS_DIR/.." -o "$TESTDIR/test_term" "$TESTS_DIR/test_term.c" 2>/dev/null; then
    out=$("$TESTDIR/test_term" 2>&1)
    assert_exit "term: unit tests finished" 0 "$?"
    fold_tap "" "$out"
else
    ok "term: SKIP — cc not available"
fi

if command -v python3 >/dev/null 2>&1; then
    for name in replay clients sessions kill; do
        wait_for_background "$name"
        fold_tap "" "$(cat "$TESTDIR/$name.out")"
        assert_exit "$name: tests finished" 0 "$rc"
    done
else
    ok "replay: SKIP — python3 not available"
fi

# ── options after a legacy mode letter ───────────────────────────────────────

run "$ATCH" -nqC 4k legacy-opts sleep 999
assert_exit "legacy: -nqC 4k → exit 0" 0 "$rc"
run "$ATCH" list
assert_contains "legacy: -nqC 4k starts the session" "legacy-opts" "$out"
run "$ATCH" -kq legacy-opts
assert_exit "legacy: -kq → exit 0" 0 "$rc"
assert_eq "legacy: -kq is quiet" "" "$out"
run "$ATCH" -nx legacy-opts true
assert_exit "legacy: -nx → exit 1" 1 "$rc"
assert_contains "legacy: -nx names the option" "Invalid option '-x'" "$out"
run "$ATCH" -aq
assert_contains "legacy: -aq without a session" "No session was specified" "$out"

# ── bash completion ──────────────────────────────────────────────────────────

if command -v bash >/dev/null 2>&1; then
    background completion bash "$TESTS_DIR/test_completion.bash" "$ATCH"
    wait_for_background completion
    fold_tap "" "$(cat "$TESTDIR/completion.out")"
    assert_exit "completion: tests finished" 0 "$rc"
else
    ok "completion: SKIP — bash not available"
fi

# ── summary ──────────────────────────────────────────────────────────────────

printf "\n1..%d\n" "$T"
printf "# %d passed, %d failed\n" "$PASS" "$FAIL"

[ "$FAIL" -eq 0 ]
