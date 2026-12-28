"""Tests of session names, the session directory, and reading the history.

Usage: python3 test_sessions.py <path-to-atch> (see ptytest.py)
"""
import os
import subprocess
import sys
import time

from ptytest import ATCH, DIR, Client, atch, check, in_order, log, start

HOME = os.environ["HOME"]


def files(name, directory=DIR):
    return sorted(f for f in os.listdir(directory) if f.split(".")[0] == name)


def wait_for(condition, timeout=3):
    end = time.time() + timeout
    while not condition() and time.time() < end:
        time.sleep(0.02)
    return condition()


# log and tail
start("hist", "i=0; while [ $i -lt 30 ]; do i=$((i+1)); echo \"line $i\"; done; sleep 0.8; echo later; sleep 99")
wait_for(lambda: b"line 30" in log("hist"))
every = b"".join(b"line %d\r\n" % i for i in range(1, 31))
last = b"line 28\r\nline 29\r\nline 30\r\n"
check("log prints everything", atch("log", "hist") == every, atch("log", "hist"))
check("log -n prints the last lines", atch("log", "-n", "3", "hist") == last)
check("options may follow the session", atch("log", "hist", "-n3") == last)
check("tail prints 10 lines", atch("tail", "hist") == every[-90:], atch("tail", "hist"))
check("tail -n 0 prints nothing", atch("tail", "-n", "0", "hist") == b"")
p = subprocess.Popen([ATCH, "log", "-f", "hist"], stdout=subprocess.PIPE)
time.sleep(1.2)
p.kill()
out = p.communicate()[0]
check("log -f prints everything and follows", out == every + b"later\r\n", out)
for bad in "abc", "-1", "5x", "99999999999":
    out = atch("log", "-n", bad, "hist")
    check("log -n %s is rejected" % bad, b"Invalid number of lines" in out, out)
check("log -n without a number is rejected", b"requires an argument" in atch("log", "-n"))
check("log of an unknown session", b"no log for session" in atch("log", "nope"))
atch("kill", "-f", "hist")
check("log works for an exited session", atch("log", "hist").startswith(every))

# attach -n
SCRIPT = "printf '\\033[?1002h\\033[?2004h'; i=0; while [ $i -lt 50 ]; do i=$((i+1)); echo \"line $i\"; done; printf 'prompt '; sleep 99"
for how, options in ("log", ()), ("memory", ("-C", "0")):
    name = "lines-" + how
    start(name, SCRIPT, *options)
    time.sleep(0.3)
    for args in ("attach", "-n", "2", name), ("attach", name, "-n2"), (name, "-n", "2"), ("-a", name, "-n", "2"):
        c = Client(*args)
        out = c.ready(b"prompt")
        check("%s (%s)" % (" ".join(args), how),
              b"line 48" not in out and b"line 49\r\nline 50\r\nprompt " in out.replace(b"\r\r", b"\r") and
              out.find(b"\033[?1002h") < out.find(b"line 49"), out)
        c.close()
    c = Client("attach", "-n", "0", name)
    out = c.ready(b"prompt")
    check("attach -n 0 shows only the current line (%s)" % how,
          b"line" not in out and b"prompt " in out and b"\033[?2004h" in out, out)
    c.close()
    c = Client("attach", "-n", "1000", name)
    out = c.ready(b"prompt")
    check("attach -n with more than there is (%s)" % how, b"line 1\r" in out, out)
    c.close()
    atch("kill", "-f", name)
c = Client("lines-log", "-n", "3", "sh", "-c", "echo fresh; sleep 99")
out = c.read(b"fresh")
check("-n applies to the history of an ended session",
      in_order(out, b"ended after", b"created", b"fresh") and b"line 49" not in out, out)
c.close()
atch("kill", "-f", "lines-log")
out = atch("start", "-n", "3", "x", "true")
check("start does not accept -n", b"Invalid option" in out, out)

# rename
start("old", "stty -echo; echo ready; echo hello; while read cmd; do eval \"$cmd\"; done")
out = atch("rename", "old", "new")
check("rename says so", b"session 'old' renamed to 'new'" in out, out)
check("rename moves every file", files("old") == [] and files("new") == ["new", "new.log", "new.ppid"], files("new"))
check("list shows the new name", b"new " in atch("list") and b"old" not in atch("list"), atch("list"))


count = 0


def inside(name, command):
    """Run a command in the session and return its output."""
    global count
    count += 1
    end = b"<%d>" % count
    size = len(log(name))
    subprocess.run([ATCH, "push", name], input=command.encode() + b"; echo '%s'\n" % end)
    wait_for(lambda: end in log(name), 10)
    out = log(name)
    return out[size if len(out) > size else 0:].split(end)[0]


out = inside("new", "'%s' current" % ATCH)
check("current shows the new name", out.startswith(b"new\r\n"), out)
c = Client("attach", "new")
out = c.ready(b"hello")
subprocess.run([ATCH, "push", "new"], input=("'%s' rename again\n" % ATCH).encode())
renamed = wait_for(lambda: "again.log" in files("again") and b"renamed to 'again'" in log("again"))
check("a session can rename itself", renamed and files("new") == [], files("again") + files("new"))
out = c.detach()
check("detaching shows the latest name", b"session 'again' detached" in out, out)
c.close()
check("the socket is no longer marked as attached", b"[attached]" not in atch("list"), atch("list"))
out = inside("again", "'%s' attach again" % ATCH)
check("a renamed session cannot attach to itself", b"from within itself" in out, out)
inside("again", "'%s' clear" % ATCH)
check("clear works in a renamed session", b"hello" not in log("again"), log("again"))

# The old name is free again, and its new user is a different session.
start("old", "stty -echo; echo ready; while read cmd; do eval \"$cmd\"; done")
out = inside("again", "'%s' current" % ATCH)
check("a session taking the old name does not confuse the renamed one", out.startswith(b"again\r\n"), out)
out = inside("old", "'%s' current" % ATCH)
check("nor the other way around", out.startswith(b"old\r\n"), out)

# again -> inner -> again would loop, whatever again was called at first.
inside("again", "'%s' start inner sh -c 'stty -echo; echo ready; while read cmd; do eval \"\\$cmd\"; done'" % ATCH)
time.sleep(0.2)
out = inside("inner", "'%s' current" % ATCH)
check("nested sessions show the new name", out.startswith(b"again > inner\r\n") or out.startswith(b"old > inner\r\n"), out)
out = inside("inner", "'%s' attach again" % ATCH)
check("a renamed outer session cannot be attached to", b"from within itself" in out, out)
atch("kill", "-f", "inner")

out = atch("rename", "again", "old")
check("a name in use is refused", b"'old' already exists" in out and "again" in files("again"), out)
out = atch("rename", "again", "hist")
check("so is one that has a log", b"'hist' already exists" in out, out)
check("unknown sessions", b"does not exist" in atch("rename", "nope", "x"))
for bad in "", "a/b", "a:b", "x" * 201:
    out = atch("rename", "again", bad)
    check("new name %r is refused" % bad[:9], b"Invalid session name" in out, out)
long_name = "n" * 100
atch("rename", "again", long_name)
check("long names work", long_name in files(long_name) and atch("-q", "kill", "-f", long_name) == b"", files(long_name))
check("a renamed session cleans up after itself", files(long_name) == [long_name + ".log"], files(long_name))
atch("rename", long_name, "archived")
check("an exited session can be renamed", files("archived") == ["archived.log"], files("archived"))
atch("kill", "-f", "old")

# ATCH_SESSION_DIR
where = os.path.join(HOME, "a/b/sessions")
os.environ["ATCH_SESSION_DIR"] = where + "/"
start("elsewhere", "echo hi; sleep 99")
time.sleep(0.2)
check("ATCH_SESSION_DIR is created and used", files("elsewhere", where) == ["elsewhere", "elsewhere.log", "elsewhere.ppid"])
check("it is private", os.stat(where).st_mode & 0o777 == 0o700)
check("list looks there", b"elsewhere" in atch("list") and b"hist" not in atch("list", "-a"), atch("list", "-a"))
atch("kill", "-f", "elsewhere")
for bad in "relative/dir", "/", "/tmp/with:colon", "/" + "x" * 600:
    os.environ["ATCH_SESSION_DIR"] = bad
    out = atch("start", "x", "true")
    check("ATCH_SESSION_DIR=%s is refused" % bad[:16], b"must be an absolute path" in out, out)
os.mkdir(os.path.join(HOME, "open"), 0o755)
os.environ["ATCH_SESSION_DIR"] = os.path.join(HOME, "open")
out = atch("start", "x", "true")
check("a directory open to others is refused", b"must be 0700" in out, out)
