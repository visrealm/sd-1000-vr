#!/usr/bin/env python3
"""SD-1000-VR USB tool - talk to the cart over its USB serial port.

  sd1000.py run game.sg            upload a ROM into the cart's RAM and start it
  sd1000.py reset                   restart the running game (or the menu)
  sd1000.py menu                    back to the menu
  sd1000.py put game.sg [NAME]     store a ROM on the cart (menu must be showing)
  sd1000.py launch NAME             start a ROM stored on the cart
  sd1000.py ls [DIR] / rm NAME      list / delete files on the cart
  sd1000.py get NAME                print a small text file from the cart (SD1000.CFG)
  sd1000.py format                  erase the cart's storage (asks first)
  sd1000.py info                    what the cart is doing
  sd1000.py bootsel | reboot        restart the Pico (bootsel = UF2 bootloader)

Needs pyserial (pip install pyserial). The port is found automatically; use
--port COMx if you have more than one cart connected.
"""
import argparse
import os
import sys
import time
import zlib

try:
    import serial
    import serial.tools.list_ports
except ImportError:
    sys.exit("pyserial is required: pip install pyserial")

VID, PID = 0xCAFE, 0x4003
MAPPERS = {"auto": 0, "sms": 1}


def find_port():
    ports = [p.device for p in serial.tools.list_ports.comports() if p.vid == VID and p.pid == PID]
    if not ports:
        sys.exit("SD-1000-VR not found - is the USB cable connected? (or use --port)")
    if len(ports) > 1:
        sys.exit("more than one SD-1000 found (%s) - use --port" % ", ".join(ports))
    return ports[0]


class Cart:
    def __init__(self, port):
        self.s = serial.Serial(port, 115200, timeout=0.2, write_timeout=5)
        self.s.reset_input_buffer()

    def _line(self, timeout):
        end = time.monotonic() + timeout
        buf = b""
        while time.monotonic() < end:
            c = self.s.read(1)
            if not c:
                continue
            if c == b"\n":
                return buf.decode("latin-1").strip()
            buf += c
        raise TimeoutError("no answer from the cart")

    def command(self, cmd, payload=None, timeout=15, progress=None):
        """Send one command; returns (output lines, final OK line). Exits on ERR."""
        self.s.write(cmd.encode("latin-1") + b"\n")
        lines = []
        while True:
            l = self._line(timeout)
            if l == "READY" and payload is not None:
                for o in range(0, len(payload), 4096):
                    self.s.write(payload[o:o + 4096])
                    if progress:
                        progress(min(o + 4096, len(payload)), len(payload))
                payload = None
            elif l.startswith("OK"):
                return lines, l
            elif l.startswith("ERR"):
                sys.exit("cart says: " + l[4:])
            elif l:
                lines.append(l)


def progress(done, total):
    sys.stderr.write("\r  %3d%%" % (done * 100 // total))
    if done == total:
        sys.stderr.write("\r      \r")
    sys.stderr.flush()


def check_crc(lines, data):
    for l in lines:
        if l.startswith("crc="):
            if int(l[4:], 16) != (zlib.crc32(data) & 0xFFFFFFFF):
                sys.exit("CRC mismatch - the upload was corrupted")
            return
    sys.exit("no CRC from the cart")


def report(ok_line):
    if len(ok_line) > 2:
        print("warning:" + ok_line[2:])


def main():
    ap = argparse.ArgumentParser(description="SD-1000-VR USB tool", epilog=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="serial port (default: find the cart)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("run", help="upload a ROM to RAM and start it")
    p.add_argument("file")
    p.add_argument("--mapper", choices=MAPPERS, default="auto",
                   help="auto: up to 64k plain, bigger with the Sega mapper (as the menu does). sms: with the SMS's RAM and V counter, up to 176k")
    sub.add_parser("reset", help="restart the running game (or the menu)")
    sub.add_parser("menu", help="back to the menu")
    p = sub.add_parser("put", help="store a file on the cart")
    p.add_argument("file")
    p.add_argument("name", nargs="?", help="name on the cart (default: same name, in the root)")
    p.add_argument("--menu", action="store_true", help="go back to the menu first if a game is running")
    p = sub.add_parser("launch", help="start a ROM stored on the cart")
    p.add_argument("name")
    p = sub.add_parser("ls", help="list files on the cart")
    p.add_argument("dir", nargs="?", default="")
    p = sub.add_parser("get", help="print a small text file from the cart (such as SD1000.CFG)")
    p.add_argument("name")
    p = sub.add_parser("format", help="erase the cart's storage and make a new, empty filesystem")
    p.add_argument("--yes", action="store_true", help="do not ask first")
    p = sub.add_parser("rm", help="delete a file on the cart")
    p.add_argument("name")
    sub.add_parser("info", help="show what the cart is doing")
    sub.add_parser("bootsel", help="reboot the Pico into its UF2 bootloader")
    sub.add_parser("reboot", help="reboot the Pico")
    a = ap.parse_args()

    cart = Cart(a.port or find_port())

    if a.cmd == "run":
        data = open(a.file, "rb").read()
        if not 2 <= len(data) <= 196608:
            sys.exit("ROM must be at most 192k")
        t = time.monotonic()
        lines, ok = cart.command("run %d %d" % (len(data), MAPPERS[a.mapper]), data, progress=progress)
        check_crc(lines, data)
        print("%s: %d bytes running (%.1fs)" % (os.path.basename(a.file), len(data), time.monotonic() - t))
        report(ok)
    elif a.cmd == "put":
        data = open(a.file, "rb").read()
        name = a.name or os.path.basename(a.file)
        if a.menu:
            info = dict(l.split("=", 1) for l in cart.command("info")[0] if "=" in l)
            if info.get("state") == "game":
                report(cart.command("menu")[1])
        lines, ok = cart.command("put %d %s" % (len(data), name), data, timeout=60, progress=progress)
        check_crc(lines, data)
        print("%s: %d bytes stored as %s" % (os.path.basename(a.file), len(data), name))
    elif a.cmd in ("reset", "menu"):
        report(cart.command(a.cmd)[1])
    elif a.cmd == "launch":
        report(cart.command("launch " + a.name)[1])
    elif a.cmd == "ls":
        print("\n".join(cart.command(("ls " + a.dir).strip())[0]))
    elif a.cmd == "get":
        lines = cart.command("get " + a.name)[0]
        sys.stdout.write(b"".join(bytes.fromhex(l[4:]) for l in lines if l.startswith("hex=")).decode("latin-1"))
    elif a.cmd == "format":
        if not a.yes and input("Erase EVERY file on the cart? Type yes to go on: ").strip().lower() != "yes":
            sys.exit("nothing was changed")
        cart.command("format yes", timeout=60)
        print("formatted: the cart is empty")
    elif a.cmd == "rm":
        cart.command("rm " + a.name)
    elif a.cmd == "info":
        print("\n".join(cart.command("info")[0]))
    else:
        cart.command(a.cmd)


if __name__ == "__main__":
    main()
