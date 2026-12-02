#!/usr/bin/env python3
#
# frank-diablo — plays a harness script on the board over the USB CDC
# console (the host build reads the same scripts: host/run.sh).
#   tools/play.py SCRIPT [LOG]
# Lines are "MS COMMAND", MS from the start (or, with a "+", after the
# previous step). "shot FILE" fetches the exact 8-bit frame (FILE's .ppm
# becomes .png); "waitfor SECONDS REGEX" sends "where" every second until
# the answer matches (first visits fill the flash cache: loads take long);
# "record NAME SECONDS" starts an HDMI video (with sound) in the background,
# "snap NAME" takes an HDMI screenshot and the exact frame; both land in
# build/board/media/<script>-<time>/ ($DX_MEDIA overrides).
# "local CMD" runs CMD on this machine (e.g. tools/flicker.py while the game
# is paused) and logs its output; "quit" ends; everything else is sent as
# "~C COMMAND~". The board's output
# is printed (and logged).
#
# SPDX-License-Identifier: GPL-3.0-or-later
import os, re, sys, time

sys.path.insert(0, os.path.dirname(__file__))
import console  # noqa: E402

script, log = sys.argv[1], (sys.argv[2] if len(sys.argv) > 2 else None)
out = open(log, "w") if log else None
port = console.Port(wait=float(os.environ.get("DX_WAIT", "5")))


def show(text):
    sys.stdout.write(text)
    sys.stdout.flush()
    if out:
        out.write(text)
        out.flush()


seen = ""


def pump(until):
    global seen
    while time.time() < until:
        data = port.read()
        if data:
            text = data.decode("latin-1").replace("\r", "")
            seen = (seen + text)[-8192:]
            show(text)


def waitfor(secs, rx):
    global seen
    end = time.time() + secs
    while time.time() < end:
        seen = ""
        port.write(b"~C where~")
        pump(time.time() + 1.0)
        if re.search(rx, seen):
            return True
    show("TIMEOUT waiting for %s\n" % rx)
    return False


media = os.environ.get("DX_MEDIA") or os.path.join(
    "build/board/media", "%s-%s" % (os.path.splitext(os.path.basename(script))[0], time.strftime("%m%d-%H%M%S")))
os.makedirs(media, exist_ok=True)
os.environ["DX_MEDIA"] = media  # for "local" tools (flicker.py writes its frames there)

steps = []
for line in open(script):
    line = line.strip()
    if not line or line.startswith("#"):
        continue
    ms, _, cmd = line.partition(" ")
    steps.append((ms, cmd.strip()))

t0 = time.time()
last = t0
for ms, cmd in steps:
    at = (last + int(ms[1:]) / 1000.0) if ms.startswith("+") else t0 + int(ms) / 1000.0
    pump(at)
    last = time.time()
    show("[%7.2f] %s\n" % (time.time() - t0, cmd))
    if cmd == "quit":
        break
    m = re.match(r"record (\S+) (\d+)", cmd)
    if m:
        import subprocess
        r = subprocess.run(["tools/rec.sh", os.path.join(media, m.group(1) + ".mp4"), m.group(2), "--bg"],
                           capture_output=True, text=True)
        show(r.stdout + r.stderr)
        last = time.time()
        continue
    m = re.match(r"snap (\S+)", cmd)
    if m:
        import subprocess
        pump(time.time() + 1.5)  # the last command's answer, before the frame transfer reads the port
        base = os.path.join(media, m.group(1))
        r = subprocess.run(["tools/grab.sh", base + "_hdmi.png"], capture_output=True, text=True)
        show(r.stdout)
        console.shot(port, base + "_exact.png")
        last = time.time()
        continue
    if cmd.startswith("local "):
        import subprocess
        r = subprocess.run(cmd[6:], shell=True, capture_output=True, text=True)
        show(r.stdout + r.stderr)
        last = time.time()
        continue
    m = re.match(r"waitfor (\d+) (.*)", cmd)
    if m:
        waitfor(int(m.group(1)), m.group(2))
        last = time.time()
        continue
    m = re.match(r"shot (\S+)", cmd)
    if m:
        pump(time.time() + 1.5)
        f = m.group(1)
        if f.endswith(".ppm"):
            f = f[:-4] + ".png"
        f = f.replace("build/host/", "build/board/")
        os.makedirs(os.path.dirname(f) or ".", exist_ok=True)
        console.shot(port, f)
        continue
    port.write(("~C %s~" % cmd).encode())
pump(time.time() + 1.0)
show("media: %s\n" % media)
