#!/usr/bin/env python3
#
# frank-diablo — console helper (from frank-quake2's uart.py).
#
#   tools/console.py cap SECONDS [OUT]       capture the log (default: stdout)
#   tools/console.py cmd "LINE" [SECONDS]    send a "~C LINE~" console command, capture
#   tools/console.py raw "TEXT" [SECONDS]    send TEXT as it is, capture
#   tools/console.py bootsel                 reboot into BOOTSEL (~BOOT~)
#   tools/console.py reset [SECONDS]         reboot (~RST~), capture the boot
#   tools/console.py script OUT STEP...      run steps, capturing all along:
#                                            "cmd LINE" sends a console command,
#                                            "wait SECONDS" captures meanwhile,
#                                            "until REGEX SECONDS" captures until
#                                            REGEX shows up (or the timeout)
#   tools/console.py get REMOTE LOCAL        copy a file from the SD card
#   tools/console.py put LOCAL REMOTE        copy a file to the SD card
#   tools/console.py shot OUT.png            the screen, exactly (the 8-bit frame)
#   tools/console.py ports                   list the consoles found
#
# Port: $DX_TTY, else the board's USB CDC console (USB_HID=OFF builds; the
# bench has no UART). The CDC port goes away on every reboot: capture reopens it.
#
# SPDX-License-Identifier: GPL-3.0-or-later
import os, re, sys, time

import serial
import serial.tools.list_ports

PROBE_PID = 0x000C  # Raspberry Pi Debug Probe


def find_ports():
    cdc, probe = [], []
    for p in serial.tools.list_ports.comports():
        if p.vid != 0x2E8A:
            continue
        (probe if p.pid == PROBE_PID else cdc).append(p.device)
    return cdc, probe


def pick_port(wait=0.0):
    if os.environ.get("DX_TTY"):
        return os.environ["DX_TTY"]
    end = time.time() + wait
    while True:
        cdc, probe = find_ports()
        if cdc:
            return cdc[0]
        if time.time() >= end:
            break
        time.sleep(0.25)
    sys.exit("no USB CDC console (is a USB_HID=OFF build running?)")


class Port:
    """A console that survives the board rebooting (the CDC port vanishes)."""

    def __init__(self, wait=0.0):
        self.dev = pick_port(wait)
        self.s = None
        self.open()

    def open(self):
        try:
            self.s = serial.Serial(self.dev, 115200, timeout=0.1)
        except (serial.SerialException, OSError):
            self.s = None

    def read(self):
        if self.s is None:
            time.sleep(0.2)
            if not os.environ.get("DX_TTY"):
                cdc, _ = find_ports()
                if cdc:
                    self.dev = cdc[0]
            self.open()
            return b""
        try:
            return self.s.read(65536)
        except (serial.SerialException, OSError):
            self.s = None
            return b""

    def write(self, data):
        for _ in range(20):
            if self.s is not None:
                try:
                    self.s.write(data)
                    self.s.flush()
                    return
                except (serial.SerialException, OSError):
                    self.s = None
            self.read()
        sys.exit("cannot write to " + self.dev)


since_cmd = ""
t0 = time.time()


class Stamped:
    """Writes each line prefixed with the seconds since the start."""

    def __init__(self, f):
        self.f, self.bol = f, True

    def write(self, text):
        for part in text.splitlines(True):
            if self.bol:
                self.f.write("%7.2f " % (time.time() - t0))
            self.f.write(part)
            self.bol = part.endswith("\n")

    def flush(self):
        self.f.flush()


def capture(port, seconds, out, until=None):
    global since_cmd
    end = time.time() + seconds
    while True:
        if until and until.search(since_cmd):
            return True
        if time.time() >= end:
            return False
        data = port.read()
        if data:
            text = data.decode("latin-1").replace("\r", "")
            out.write(text)
            out.flush()
            since_cmd = (since_cmd + text)[-65536:]


def crc32(data, crc=0):
    import zlib
    return zlib.crc32(data, crc)


def read_line(port, timeout=10):
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        c = port.s.read(1) if port.s else b""
        if not c:
            continue
        if c == b"\n":
            return buf.decode("latin-1").strip()
        buf += c
    return None


def get_file(port, remote, local):
    port.s.reset_input_buffer()
    port.write(("~C xget %s~" % remote).encode())
    while True:
        line = read_line(port)
        if line is None:
            print("no answer", file=sys.stderr)
            return 1
        if line.startswith("ERR"):
            print(line, file=sys.stderr)
            return 1
        if line.startswith("FILE "):
            size = int(line.split()[1])
            break
    t = time.time()
    crc = 0
    got = 0
    with open(local, "wb") as f:
        last = time.time()
        while got < size:
            data = port.s.read(min(65536, size - got))
            if not data:
                if time.time() - last > 10:
                    print("stalled at %d/%d" % (got, size), file=sys.stderr)
                    return 1
                continue
            last = time.time()
            f.write(data)
            crc = crc32(data, crc)
            got += len(data)
            if got % (8 << 20) < len(data):
                print("  %d/%d MB, %.0f KB/s" % (got >> 20, size >> 20, got / 1024 / (time.time() - t)),
                      file=sys.stderr)
    line = read_line(port)
    ok = line == "END %08x" % crc
    print("%s: %d bytes in %.1f s, %s" % (local, size, time.time() - t, "crc ok" if ok else "BAD: %r" % line))
    return 0 if ok else 1


def put_file(port, local, remote):
    data = open(local, "rb").read()
    port.s.reset_input_buffer()
    port.write(("~C xput %s %d~" % (remote, len(data))).encode())
    line = read_line(port)
    while line is not None and line != "READY" and not line.startswith("ERR"):
        line = read_line(port)
    if line != "READY":
        print("no READY: %r" % line, file=sys.stderr)
        return 1
    for i in range(0, len(data), 4096):
        port.s.write(data[i:i + 4096])
    port.s.flush()
    line = read_line(port, 60)
    ok = line == "OK %08x" % crc32(data)
    print("%s -> %s: %d bytes, %s" % (local, remote, len(data), "ok" if ok else "BAD: %r" % line))
    return 0 if ok else 1


def shot(port, out):
    port.s.reset_input_buffer()
    port.write(b"~C shot -~")
    deadline = time.time() + 30  # other output lines must not keep it waiting forever
    while True:
        line = read_line(port)
        if line is None or time.time() > deadline:
            print("no answer", file=sys.stderr)
            return 1
        if line.startswith("FRAME "):
            w, h = map(int, line.split()[1:3])
            break
    need = 768 + w * h
    data = b""
    end = time.time() + 20
    while len(data) < need and time.time() < end:
        data += port.s.read(need - len(data))
    line = read_line(port)
    if len(data) < need or line != "END %08x" % crc32(data):
        print("bad frame (%d/%d bytes, %r)" % (len(data), need, line), file=sys.stderr)
        return 1
    pal, px = data[:768], data[768:]
    lut = [pal[3 * i:3 * i + 3] for i in range(256)]
    rgb = b"".join(lut[b] for b in px)
    ppm = out if out.endswith(".ppm") else out + ".ppm"
    with open(ppm, "wb") as f:
        f.write(b"P6\n%d %d\n255\n" % (w, h) + rgb)
    if ppm != out:
        import subprocess
        subprocess.run(["sips", "-s", "format", "png", ppm, "--out", out], capture_output=True)
        os.remove(ppm)
    print(out)
    return 0


def main():
    global since_cmd
    if len(sys.argv) < 2:
        sys.exit(__doc__ or "usage: console.py cap|cmd|raw|bootsel|reset|script|ports")
    op = sys.argv[1]
    if op == "ports":
        cdc, probe = find_ports()
        print("cdc:", " ".join(cdc) or "-")
        return
    port = Port(wait=float(os.environ.get("DX_WAIT", "0")))
    if op == "cap":
        out = open(sys.argv[3], "w") if len(sys.argv) > 3 else sys.stdout
        capture(port, float(sys.argv[2]), out)
    elif op == "cmd":
        port.write(("~C " + sys.argv[2] + "~").encode())
        capture(port, float(sys.argv[3]) if len(sys.argv) > 3 else 2, sys.stdout)
    elif op == "raw":
        port.write(sys.argv[2].encode())
        capture(port, float(sys.argv[3]) if len(sys.argv) > 3 else 2, sys.stdout)
    elif op == "get":
        sys.exit(get_file(port, sys.argv[2], sys.argv[3]))
    elif op == "put":
        sys.exit(put_file(port, sys.argv[2], sys.argv[3]))
    elif op == "shot":
        sys.exit(shot(port, sys.argv[2]))
    elif op == "bootsel":
        port.write(b"~BOOT~")
        capture(port, 1, sys.stdout)
    elif op == "reset":
        port.write(b"~RST~")
        capture(port, float(sys.argv[2]) if len(sys.argv) > 2 else 10, sys.stdout)
    elif op == "script":
        out = Stamped(open(sys.argv[2], "w"))
        for step in sys.argv[3:]:
            kind, _, arg = step.partition(" ")
            if kind == "cmd":
                since_cmd = ""
                out.write("\n>>> %s\n" % arg)
                port.write(("~C " + arg + "~").encode())
                capture(port, 0.3, out)
            elif kind == "wait":
                capture(port, float(arg), out)
            elif kind == "until":
                rx, _, secs = arg.rpartition(" ")
                if not capture(port, float(secs), out, re.compile(rx)):
                    print("timeout waiting for %s (ends %r)" % (rx, since_cmd[-80:]), file=sys.stderr)
                    sys.exit(2)
            else:
                sys.exit("unknown step " + step)
    else:
        sys.exit("unknown command " + op)


if __name__ == "__main__":
    main()
