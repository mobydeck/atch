#!/usr/bin/env python3
"""Record the demo in the README.

Usage: python3 scripts/record-demo.py <path-to-atch> docs/demo.gif

Types commands into a real shell in a pseudo-terminal, and renders the result
with agg (https://github.com/asciinema/agg).
"""
import fcntl
import json
import os
import pty
import select
import struct
import subprocess
import sys
import tempfile
import termios
import time

COLS, ROWS = 78, 18
atch, gif = os.path.abspath(sys.argv[1]), sys.argv[2]
home = tempfile.mkdtemp()
with open(home + "/deploy.sh", "w") as f:
    f.write(r"""i=0
for step in "fetch sources" "compile" "run tests" "build image" "push image" \
    "update staging" "check staging" "update production" "check production"; do
    i=$((i+1))
    sleep 1.8
    printf '\033[2m[%d/9]\033[0m %-18s \033[32mdone\033[0m\n' $i "$step"
done
printf '\033[1;32mDeployed.\033[0m\n'
""")
with open(home + "/.bashrc", "w") as f:
    f.write(r"""PS1='$(s=$(atch current) && printf "\[\e[35m\][$s]\[\e[0m\] ")\[\e[1;34m\]\$\[\e[0m\] '
HISTFILE=
""")

events, start, last = [], time.time(), 0.0
pid, fd = pty.fork()
if pid == 0:
    os.chdir(home)
    env = {"HOME": home, "TERM": "xterm-256color", "SHELL": "/bin/bash",
           "PATH": os.path.dirname(atch) + ":/usr/bin:/bin", "LANG": "en_US.UTF-8",
           "BASH_SILENCE_DEPRECATION_WARNING": "1"}
    os.execve("/bin/bash", ["bash"], env)
fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))


def wait(seconds):
    """Record output for some time."""
    end = time.time() + seconds
    while (left := end - time.time()) > 0:
        if select.select([fd], [], [], left)[0]:
            data = os.read(fd, 65536).decode("utf-8", "replace")
            events.append([round(time.time() - start, 3), "o", data])


def enter(line, seconds):
    for c in line:
        os.write(fd, c.encode())
        wait(0.05 if c != " " else 0.01)
    wait(0.35)
    os.write(fd, b"\r")
    wait(seconds)


wait(0.8)
enter("atch deploy                # open a session", 0.9)
enter("sh deploy.sh               # Ctrl-\\ detaches", 5.8)
os.write(fd, b"\x1c")
wait(1.6)
enter("atch list                  # it keeps running", 1.3)
enter("atch tail -n 3 deploy      # peek without attaching", 1.8)
enter("atch deploy                # come back, history included", 5.0)

subprocess.run([atch, "-q", "kill", "-f", "deploy"], env={"HOME": home})
cast = home + "/demo.cast"
with open(cast, "w") as f:
    f.write(json.dumps({"version": 2, "width": COLS, "height": ROWS}) + "\n")
    for event in events:
        f.write(json.dumps(event) + "\n")
subprocess.run(["agg", "--quiet", "--theme", "github-dark", "--font-size", "18", "--fps-cap", "15",
                "--last-frame-duration", "4", cast, gif], check=True)
subprocess.run(["rm", "-r", home], check=True)
