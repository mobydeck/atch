"""End-to-end tests of attach, replay and detach, through a real pty.

Usage: python3 test_replay.py <path-to-atch> (HOME must be a scratch directory)
Prints one TAP line per test, without a plan.
"""
import os
import pty
import re
import select
import signal
import subprocess
import sys
import termios
import time

signal.alarm(100)  # rather fail than hang
ATCH = sys.argv[1]
DIR = os.path.join(os.environ["HOME"], ".cache/atch")
QUERIES = r"\033[c\033[6n\033]11;?\a\033[?u\033P+q544e\033\\"
RAW_QUERIES = QUERIES.encode().decode("unicode_escape").encode()
TUI = r"\033[?1049h\033[?1000;1002;1006h\033[?2004h\033[>1u"
TUI_ON = b"\033[?1049h", b"\033[?1002h", b"\033[?1006h", b"\033[?2004h", b"\033[>1u"
TUI_OFF = b"\033[<1u", b"\033[?1049l", b"\033[?1002l", b"\033[?1006l", b"\033[?2004l"


def check(name, ok, got=b""):
    print("%s - replay: %s" % ("ok" if ok else "not ok", name))
    if not ok:
        print("# got: %r" % (got,))
    sys.stdout.flush()


def atch(*args):
    return subprocess.run([ATCH, *args], stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL).stdout


def start(name, script, *options):
    atch("-q", *options, "start", name, "sh", "-c", script)


def log(name):
    with open(os.path.join(DIR, name + ".log"), "rb") as f:
        return f.read()


class Client:
    def __init__(self, *args, program=ATCH):
        self.out = b""
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.execvp(program, [program, *args])

    def read(self, until=None, timeout=5.0):
        """Read until the output contains something, or nothing more comes."""
        end = time.time() + timeout
        while time.time() < end and not (until and until in self.out):
            if not select.select([self.fd], [], [], 0.3 if until is None else 0.05)[0]:
                if until is None:
                    break
                continue
            try:
                data = os.read(self.fd, 65536)
            except OSError:
                break
            if not data:
                break
            self.out += data
        return self.out

    def send(self, data):
        os.write(self.fd, data)

    def ready(self, until):
        """Read until the output contains something and keys are passed on."""
        self.read(until)
        end = time.time() + 5
        while termios.tcgetattr(self.fd)[3] & termios.ICANON and time.time() < end:
            time.sleep(0.005)
        return self.out

    def detach(self, key=b"\x1c"):
        self.out = b""
        self.send(key)
        return self.read(b"detached after")

    def close(self):
        self.read()
        os.close(self.fd)
        try:
            os.kill(self.pid, signal.SIGKILL)
        except OSError:
            pass
        os.waitpid(self.pid, 0)


def suspending_shell(*args):
    """Run atch in the foreground like a shell does. Once it is suspended, wait
    for a line of input, then resume it."""
    signal.signal(signal.SIGTTOU, signal.SIG_IGN)
    pid = os.fork()
    if pid == 0:
        os.setpgid(0, 0)
        os.tcsetpgrp(0, os.getpid())
        signal.signal(signal.SIGTTOU, signal.SIG_DFL)
        signal.signal(signal.SIGTSTP, signal.SIG_DFL)
        os.execv(ATCH, [ATCH, *args])
    _, status = os.waitpid(pid, os.WUNTRACED)
    os.tcsetpgrp(0, os.getpid())
    os.write(1, b"STOPPED" if os.WIFSTOPPED(status) else b"ENDED")
    os.read(0, 100)
    os.tcsetpgrp(0, pid)
    os.kill(pid, signal.SIGCONT)
    os.waitpid(pid, 0)


if sys.argv[2:3] == ["suspend"]:
    suspending_shell(*sys.argv[3:])
    sys.exit()


def in_order(data, *parts):
    pos = 0
    for part in parts:
        pos = data.find(part, pos)
        if pos < 0:
            return False
        pos += len(part)
    return True


# Queries are not replayed, neither from the log nor from memory, but they do
# reach the terminal while attached.
for how, options in ("log", ()), ("memory", ("-C", "0")):
    name = "query-" + how
    start(name, "printf 'one%stwo'; read x; printf 'three%sfour'; sleep 99"
          % (QUERIES, QUERIES), *options)
    time.sleep(0.2)
    c = Client("attach", name)
    out = c.ready(b"two")
    check("queries are left out (%s)" % how, b"onetwo" in out, out)
    c.send(b"\r")
    out = c.read(b"four")
    check("live queries reach the terminal (%s)" % how,
          b"three" + RAW_QUERIES + b"four" in out, out)
    c.close()
    atch("kill", "-f", name)

start("tail", "printf 'one%stwo\\n'; sleep 99" % QUERIES)
time.sleep(0.2)
c = Client("tail", "tail")
out = c.read()
check("tail on a terminal leaves out queries", b"onetwo" in out, out)
c.close()
out = atch("tail", "tail")
check("tail to a pipe is unchanged", RAW_QUERIES in out, out)
atch("kill", "-f", "tail")

# Modes set long ago still apply after attaching, however the history is kept,
# and detaching undoes them before the message is shown.
FILL = "i=0; while [ $i -lt 3000 ]; do i=$((i+1)); echo \"line $i of the program's output, long enough to matter\"; done"
for how, options in ("log", ("-C", "16k")), ("memory", ("-C", "0")):
    name = "modes-" + how
    start(name, "printf '%s'; %s; echo ready; sleep 99" % (TUI, FILL), *options)
    time.sleep(1)
    c = Client("attach", name)
    out = c.ready(b"ready")
    check("modes are restored on attach (%s)" % how,
          b"line 1 of" not in out and
          all(0 <= out.find(m) < out.find(b"line") for m in TUI_ON), out[:300])
    out = c.detach()
    check("modes are undone on detach (%s)" % how,
          in_order(out, TUI_OFF[0], TUI_OFF[1], b"detached after") and
          all(0 <= out.find(m) < out.find(b"detached after") for m in TUI_OFF), out)
    c.close()
    atch("kill", "-f", name)

start("cleared", "printf '%s'; echo old; sleep 99" % TUI)
time.sleep(0.2)
atch("clear", "cleared")
c = Client("attach", "cleared")
out = c.read(TUI_ON[-1])
check("modes survive clearing the log", all(m in out for m in TUI_ON) and b"old" not in out, out)
c.close()
atch("kill", "-f", "cleared")

# A program that dies without cleaning up does not affect what follows.
start("crash", "printf '%s'; echo crashed" % TUI)
time.sleep(0.3)
data = log("crash")
check("the log of an ended session undoes its modes",
      in_order(data, b"crashed", b"\033[?1049l", b"ended after"), data)
c = Client("crash", "sh", "-c", "echo again; sleep 99")
out = c.read(b"again")
check("a new session starts with the usual modes",
      in_order(out, b"crashed", b"\033[?1049l", b"created", b"again"), out)
c.close()
atch("kill", "-f", "crash")

c = Client("new", "exits", "sh", "-c", "printf '%s'; sleep 0.3" % TUI)
out = c.read(b"exited after")
check("modes are undone when the program exits",
      in_order(out, TUI_ON[0], TUI_OFF[1], b"exited after"), out)
c.close()

# The detach key, as sent by terminals with an extended keyboard protocol.
ECHO = r"""
import os
os.write(1, b"ready")
while True:
    os.write(1, os.read(0, 99).replace(b"\033", b"^["))
"""
start("keys", "stty raw -echo; exec '%s' -c '%s'" % (sys.executable, ECHO.replace("'", '"')))
time.sleep(0.3)
for name, key in (
        ("kitty", b"\033[92;5u"), ("kitty, num lock on", b"\033[92;133u"),
        ("kitty, with event type", b"\033[92;5:1u"),
        ("kitty, alternate key", b"\033[92:124;5u"),
        ("xterm modifyOtherKeys", b"\033[27;5;92~")):
    c = Client("attach", "keys")
    c.ready(b"ready")
    out = c.detach(key)
    check("detaches with Ctrl-\\ (%s)" % name, b"detached after" in out, out)
    c.close()

c = Client("attach", "keys")
c.ready(b"ready")
c.out = b""
c.send(b"\033[27;5")
time.sleep(0.02)
c.send(b";92~")
out = c.read(b"detached after")
check("detaches when the key arrives in pieces", b"detached after" in out, out)
c.close()

c = Client("-e", "^A", "attach", "keys")
c.ready(b"ready")
out = c.detach(b"\033[97;5u")
check("detaches with another key from -e", b"detached after" in out, out)
c.close()

c = Client("attach", "keys")
c.ready(b"ready")
c.out = b""
for key, seen in ((b"\033[92u", b"^[[92u"), (b"\033[92;5:3u", b"^[[92;5:3u"),
                  (b"\033[92;7u", b"^[[92;7u"), (b"\033[A", b"^[[A"),
                  (b"\033[1;5A", b"^[[1;5A"), (b"\033", b"^[")):
    c.out = b""
    c.send(key)
    out = c.read(seen, 1)
    check("other keys reach the program (%s)" % seen.decode(), out == seen, out)
c.close()

c = Client("-E", "attach", "keys")
c.ready(b"ready")
c.out = b""
c.send(b"\033[92;5u")
out = c.read(b"92;5u", 1)
check("-E passes the detach key on", out == b"^[[92;5u", out)
c.close()
atch("kill", "-f", "keys")

# A large paste arrives complete and in order.
start("paste", "stty raw -echo; echo ready; dd bs=1 count=60000 2>/dev/null | cksum; sleep 99")
time.sleep(0.2)
c = Client("attach", "paste")
c.ready(b"ready")
c.out = b""
data = b"".join(b"%07d\n" % i for i in range(7500))
for i in range(0, len(data), 1000):
    c.send(data[i:i + 1000])
out = c.read(b"60000", 10)
want = subprocess.run(["cksum"], input=data, stdout=subprocess.PIPE).stdout.split()
check("pasted text arrives complete", out.split()[:2] == want[:2], out)
c.close()
atch("kill", "-f", "paste")

# Suspending hands the terminal back too, and resuming restores the modes.
start("suspend", "stty raw -echo; printf '%s'; echo ready; sleep 99" % TUI)
time.sleep(0.2)
c = Client(__file__, ATCH, "suspend", "attach", "suspend", program=sys.executable)
c.ready(b"ready")
c.out = b""
c.send(b"\033[122;5u")
out = c.read(b"STOPPED")
check("modes are undone on suspend",
      b"STOPPED" in out and all(m in out[:out.find(b"STOPPED")] for m in TUI_OFF), out)
c.out = b""
c.send(b"\n")
out = c.read(b"ready")
check("modes are restored on resume", b"\033[?1049h" in out and b"\033[>1u" in out, out)
c.close()
atch("kill", "-f", "suspend")

# -R clears before the history is shown, not after.
start("wipe", "echo history; sleep 99")
time.sleep(0.2)
for method, seq in ("move", b"\033c"), ("scrollback", b"\033c\033[3J"):
    c = Client("-R", method, "attach", "wipe")
    out = c.read(b"history")
    check("-R %s keeps the history" % method, out.startswith(seq + b"history"), out)
    c.close()
c = Client("attach", "wipe")
out = c.read(b"history")
check("nothing is cleared by default", b"\033c" not in out and b"\033[3J" not in out, out)
c.close()
atch("kill", "-f", "wipe")
start("wipe", "echo history")
time.sleep(0.3)
c = Client("wipe", "-R", "move", "sh", "-c", "echo fresh; sleep 99")
out = c.read(b"fresh")
check("-R move keeps the history of an ended session",
      in_order(out, b"\033c", b"history", b"created", b"fresh") and out.count(b"\033c") == 1, out)
c.close()
atch("kill", "-f", "wipe")

# The log stays within its cap and still ends with the latest output.
start("cap", "echo go; %s; sleep 99" % FILL, "-C", "32k")
largest = 0
end = time.time() + 1
while time.time() < end:
    try:
        largest = max(largest, os.stat(os.path.join(DIR, "cap.log")).st_size)
    except OSError:
        pass
    time.sleep(0.002)
data = log("cap")
check("the log stays within its cap", 24 * 1024 < largest <= 32 * 1024 + 4096, largest)
numbers = [int(n) for n in re.findall(rb"line (\d+) of the program's output, long enough to matter\r\n", data)]
check("the log ends with the latest output",
      numbers == list(range(numbers[0], 3001)) and 20 * 1024 < len(data) <= 32 * 1024, numbers[:3] + numbers[-3:])

out = atch("-q", "kill", "cap")
check("-q silences kill", out == b"", out)
