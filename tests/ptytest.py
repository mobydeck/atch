"""Helpers for the Python tests.

The tests take the path to atch as their argument, and expect HOME to be a
scratch directory. They print one TAP line per test, without a plan.
"""
import os
import pty
import select
import signal
import subprocess
import sys
import termios
import time

signal.alarm(100)  # rather fail than hang
ATCH = sys.argv[1]
GROUP = os.path.basename(sys.argv[0])[len("test_"):-len(".py")]
HOME = os.environ["HOME"]
DIR = os.path.join(HOME, ".cache/atch")


def check(name, ok, got=b""):
    print("%s - %s: %s" % ("ok" if ok else "not ok", GROUP, name))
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


def wait_for(condition, timeout=5):
    end = time.time() + timeout
    while not condition() and time.time() < end:
        time.sleep(0.02)
    return condition()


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


def in_order(data, *parts):
    pos = 0
    for part in parts:
        pos = data.find(part, pos)
        if pos < 0:
            return False
        pos += len(part)
    return True
