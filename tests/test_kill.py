"""Tests of ending sessions, whatever runs in them.

Usage: python3 test_kill.py <path-to-atch> (see ptytest.py)

"atch kill" says "stopped" if the session ended within the grace period of 5
seconds, and "killed" if it had to use SIGKILL.
"""
import os
import shutil
import signal
import subprocess
import time

from ptytest import ATCH, HOME, atch, check, in_order, log, wait_for


def session(name, *command):
    atch("-q", "start", name, *command)


def push(name, text):
    subprocess.run([ATCH, "push", name], input=text.encode())


def shell(name, line, until, program=("bash", "--norc", "-i")):
    """Start an interactive shell and type a line."""
    query = b"\033[0c"
    session(name, *program)
    push(name, line + "\n")
    wait_for(lambda: until in log(name) or query in log(name))
    if query in log(name):      # fish waits for an answer from the terminal
        push(name, "\033[?62c")
        wait_for(lambda: until in log(name))


def running(pid):
    """Whether a process exists, and is not just waiting to be reaped."""
    if os.path.exists("/proc/self/stat"):
        try:
            return open("/proc/%d/stat" % pid).read().rsplit(")", 1)[1].split()[0] != "Z"
        except OSError:
            return False
    out = subprocess.run(["ps", "-o", "stat=", "-p", str(pid)], stdout=subprocess.PIPE).stdout
    return out.strip() != b"" and not out.strip().startswith(b"Z")


def job(name):
    """The PID a shell has written to a file."""
    wait_for(lambda: os.path.exists(HOME + "/" + name) and open(HOME + "/" + name).read().endswith("\n"))
    return int(open(HOME + "/" + name).read())


def listed(name):
    return any(line.split()[:1] == [name.encode()] for line in atch("list").splitlines())


# Interactive shells ignore SIGTERM.
for program in (("bash", "--norc", "-i"), ("zsh", "-f", "-i"), ("dash", "-i"), ("fish", "--no-config"), ("sh", "-i")):
    if shutil.which(program[0]):
        name = "idle-" + program[0]
        shell(name, "echo re''ady", b"ready", program)
        out = atch("kill", name)
        check("%s at its prompt ends without SIGKILL" % program[0], b"stopped" in out and not listed(name), out)

if shutil.which("bash"):
    shell("bg", "sleep 97 & echo $! > ~/bg; echo re''ady", b"ready")
    out = atch("kill", "bg")
    check("a shell with a background job ends", b"stopped" in out and not listed("bg"), out)
    pid = job("bg")
    check("and so does the job", wait_for(lambda: not running(pid)))

    shell("nohup", "(trap '' HUP; exec sleep 97) & echo $! > ~/nohup; echo re''ady", b"ready")
    out = atch("kill", "nohup")
    check("a job that ignores SIGHUP does not hold up the end", b"stopped" in out and not listed("nohup"), out)
    pid = job("nohup")
    check("and keeps running", running(pid))
    os.kill(pid, signal.SIGKILL)

    shell("force", "sleep 97 & echo $! > ~/force; echo re''ady", b"ready")
    out = atch("kill", "-f", "force")
    check("kill -f ends a shell with a background job", b"killed" in out and not listed("force"), out)
    pid = job("force")
    if running(pid):
        os.kill(pid, signal.SIGKILL)

    shell("inside", "'%s' kill inside" % ATCH, b"kill inside")
    wait_for(lambda: b"ended after" in log("inside"), 3)
    check("a shell can end its own session", b"ended after" in log("inside") and not listed("inside"), log("inside"))

# No SIGHUP for those that clean up, it would interrupt them.
CLEAN = "trap 'echo cleaning; sleep 1; echo cleaned; exit' TERM; echo ready; while :; do sleep 0.1; done"
session("clean", "sh", "-c", CLEAN)
wait_for(lambda: b"ready" in log("clean"))
out = atch("kill", "clean")
check("a program can take its time to clean up",
      b"stopped" in out and in_order(log("clean"), b"cleaning", b"cleaned", b"ended after"), (out, log("clean")))
if shutil.which("bash"):
    with open(HOME + "/clean.sh", "w") as f:
        f.write(CLEAN)
    shell("cleanjob", "sh ~/clean.sh", b"ready")
    out = atch("kill", "cleanjob")
    check("so can the foreground job of a shell",
          b"stopped" in out and in_order(log("cleanjob"), b"cleaning", b"cleaned", b"ended after"), (out, log("cleanjob")))

# bash can miss a SIGHUP while it prepares to show its prompt.
session("missed", "sh", "-c", "trap '' TERM; trap 'n=x$n; echo hup; [ $n = xx ] && exit' HUP; "
                              "echo ready; while :; do sleep 0.1; done")
wait_for(lambda: b"ready" in log("missed"))
out = atch("kill", "missed")
check("a shell that misses SIGHUP gets another", b"stopped" in out and log("missed").count(b"hup") == 2, (out, log("missed")))

# The program has ended, its background job has the terminal.
session("left", "sh", "-c", "trap '' HUP; sleep 97 & echo $! > ~/left; echo bye")
pid = job("left")
wait_for(lambda: b"bye" in log("left"))
if listed("left"):      # not on macOS
    out = atch("kill", "left")
    check("a session with only a background job ends", b"stopped" in out and not listed("left"), out)
if running(pid):
    os.kill(pid, signal.SIGKILL)

# A program that does not use the terminal is still a session.
# (By its name: /dev/tty is gone for good on FreeBSD.)
CLOSED = "tty=$(tty); exec </dev/null >/dev/null 2>&1; "
session("closed", "sh", "-c", CLOSED + "sleep 0.7; echo again >$tty; exec sleep 97")
time.sleep(0.4)
check("a program can close the terminal", listed("closed"))
wait_for(lambda: b"again" in log("closed"))
check("and open it again", b"again" in log("closed"), log("closed"))
out = atch("kill", "closed")
check("and be stopped", b"stopped" in out and not listed("closed"), out)
session("closedf", "sh", "-c", CLOSED + "exec sleep 97")
time.sleep(0.3)
out = atch("kill", "-f", "closedf")
check("or killed", b"killed" in out and not listed("closedf"), out)
session("closedx", "sh", "-c", CLOSED + "sleep 0.5")
check("its session ends with it", wait_for(lambda: not listed("closedx")))

# Suspending the program is not the end of it.
session("paused", "sh", "-c", "echo $$ > ~/paused; exec sleep 97")
os.kill(job("paused"), signal.SIGSTOP)
time.sleep(0.3)
check("a suspended program is still running", listed("paused"))
out = atch("kill", "-f", "paused")
check("a suspended program can be killed", b"killed" in out and not listed("paused"), out)
