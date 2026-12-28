"""Tests of the master's handling of clients that are slow, stuck or many.

Usage: python3 test_clients.py <path-to-atch> (see ptytest.py)
"""
import os
import re
import socket
import struct
import subprocess
import time

from ptytest import ATCH, DIR, Client, atch, check, log, start

PUSH, ATTACH = 0, 1


def packet(kind, data=b"", length=None):
    return struct.pack("BB8s", kind, len(data) if length is None else length, data)


def connect(name):
    s = socket.socket(socket.AF_UNIX)
    s.connect(os.path.join(DIR, name))
    s.settimeout(3)
    return s


def attach(name, replay=False):
    s = connect(name)
    s.sendall(packet(ATTACH, length=0 if replay else 1))
    return s


def receive(s, until=None):
    out = b""
    try:
        while not (until and until in out):
            data = s.recv(65536)
            if not data:
                break
            out += data
    except OSError:
        pass
    return out


COUNT = "read x; i=0; while [ $i -lt %d ]; do i=$((i+1)); echo \"line $i\"; done; echo END; sleep 99"


def lines(data):
    return [int(n) for n in re.findall(rb"line (\d+)\r", data)]


# A client that pauses gets everything, although another one keeps up.
start("slow", COUNT % 20000)
fast, slow = attach("slow"), attach("slow")
time.sleep(0.1)
fast.sendall(packet(PUSH, b"\n"))
out = receive(fast, b"END")
check("a fast client gets all output", lines(out) == list(range(1, 20001)), out[-80:])
out = receive(slow, b"END")
check("a slow client gets all output", lines(out) == list(range(1, 20001)), out[-80:])
atch("kill", "-f", "slow")

# One that never catches up skips ahead, to the latest output.
start("behind", "read x; yes 'filler, to get through a lot of output quickly' | head -c 6000000; echo; echo END; sleep 99")
fast, slow = attach("behind"), attach("behind")
time.sleep(0.1)
fast.sendall(packet(PUSH, b"\n"))
size = len(receive(fast, b"END"))
out = receive(slow, b"END")
check("a client far behind continues with the latest output",
      size > 6000000 and len(out) < 3000000 and out.rstrip().endswith(b"END"), (size, len(out), out[-80:]))
atch("kill", "-f", "behind")

# Output that arrives during a replay follows it.
start("during", "yes 'recorded output, a line of it' | head -c 120000; echo; " + COUNT % 2000, "-C", "0")
time.sleep(0.3)
slow, fast = attach("during", replay=True), attach("during", replay=True)
fast.sendall(packet(PUSH, b"\n"))
receive(fast, b"END")
out = receive(slow, b"END")
check("output during a replay is not lost", lines(out) == list(range(1, 2001)), out[-80:])
atch("kill", "-f", "during")

# The last output arrives, although the program has already exited.
start("last", "read x; yes 'the last output of a program' | head -c 50000; echo; echo END")
slow = attach("last")
time.sleep(0.1)
slow.sendall(packet(PUSH, b"\n"))
time.sleep(0.5)
out = receive(slow)
check("a slow client gets the output of a program that has exited", out.rstrip().endswith(b"END"), out[-80:])

# A program that is not reading does not block the session.
start("stuck", "stty raw -echo; echo ready; exec sleep 99")
time.sleep(0.3)
push = subprocess.Popen([ATCH, "push", "stuck"], stdin=subprocess.PIPE)
os.set_blocking(push.stdin.fileno(), False)
for _ in range(30):
    try:
        os.write(push.stdin.fileno(), b"x" * 8192)
    except BlockingIOError:
        time.sleep(0.01)
c = Client("attach", "stuck")
out = c.ready(b"ready")
check("attaching works while input is stuck", b"ready" in out, out)
out = c.detach()
check("detaching works while input is stuck", b"detached after" in out, out)
c.close()
out = atch("kill", "-f", "stuck")
check("killing works while input is stuck", b"killed" in out, out)
push.kill()
push.wait()

start("lone", "yes")
s = attach("lone")
time.sleep(0.3)
out = atch("kill", "-f", "lone")
check("killing works while the only client is stuck", b"killed" in out, out)
s.close()

start("pieces", "stty raw -echo; echo ready; exec dd bs=1 count=5 2>/dev/null")
s = attach("pieces")
receive(s, b"ready")
data = packet(PUSH, b"HELLO")
s.sendall(data[:4])
time.sleep(0.1)
s.sendall(data[4:])
out = receive(s, b"HELLO")
check("a packet can arrive in pieces", b"HELLO" in out, out)

# Without a log of its own, a session does not pass off an older one as its.
start("nolog", "echo older")
time.sleep(0.3)
start("nolog", "echo current; sleep 99", "-C", "0")
time.sleep(0.2)
c = Client("attach", "nolog")
out = c.read(b"current", 2)
check("-C 0 shows current output after an older log", b"current" in out, out)
c.close()
atch("kill", "-f", "nolog")

start("fds", "for fd in 3 4 5 6 7 8 9; do (echo leak >&$fd) 2>/dev/null; done; echo done; sleep 99")
time.sleep(0.3)
check("the program cannot write to the log directly", b"leak" not in log("fds"), log("fds"))
atch("kill", "-f", "fds")
