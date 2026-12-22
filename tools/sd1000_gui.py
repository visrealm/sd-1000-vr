#!/usr/bin/env python3
"""SD-1000-VR control panel - a window onto the cart's USB commands.

  python sd1000_gui.py [--port COMx]

Run a ROM from the PC (and run it again each time it is rebuilt), browse,
upload, start and delete the ROMs stored on the cart, reset the console.
Needs pyserial; everything else is Python's standard library.
"""
import os
import queue
import sys
import threading
import time
import tkinter as tk
import zlib
from tkinter import filedialog, messagebox, ttk

import sd1000 as picoleco
from sd1000 import Cart, MAPPERS

ROM_TYPES = [("SG-1000 / SC-3000 ROMs", "*.sg *.sc *.rom *.bin"), ("All files", "*.*")]

try:
    from tkinterdnd2 import DND_FILES, TkinterDnD      # optional: pip install tkinterdnd2
except ImportError:
    DND_FILES = None


class CartError(Exception):
    pass


def find_port(port):
    if port:
        return port
    ports = [p.device for p in picoleco.serial.tools.list_ports.comports()
             if p.vid == picoleco.VID and p.pid == picoleco.PID]
    if not ports:
        raise CartError("not connected")
    if len(ports) > 1:
        raise CartError("more than one cart found (%s): use --port" % ", ".join(ports))
    return ports[0]


def find_drive():
    """The cart's USB drive ("G:\\"), if Windows has it mounted."""
    if os.name != "nt":
        return None
    import ctypes
    k = ctypes.windll.kernel32
    mask, label = k.GetLogicalDrives(), ctypes.create_unicode_buffer(64)
    for i in range(26):
        root = "%c:\\" % (65 + i)
        if mask >> i & 1 and k.GetDriveTypeW(root) == 2:        # removable
            if k.GetVolumeInformationW(root, label, 64, None, None, None, None, 0) and label.value.upper() in ("SD-1000-VR", "SD-1000"):   # (older firmware: SD-1000)
                return root
    return None


def drive_store(drive, name, data, progress):
    """Write a file through the drive, and see it onto the cart before returning."""
    path = os.path.join(drive, *name.split("/"))
    try:
        with open(path, "wb") as f:
            for i in range(0, len(data), 16384):
                f.write(data[i:i + 16384])
                progress(min(i + 16384, len(data)), len(data))
            f.flush()
            os.fsync(f.fileno())
    except OSError as e:
        raise CartError("%s: %s" % (path, e.strerror or e))
    return "drive " + drive[:2]


def cart_do(port, cmd, payload=None, timeout=15, progress=None):
    """One command on a freshly opened port, so the command line tool can be used alongside."""
    try:
        cart = Cart(find_port(port))
    except picoleco.serial.SerialException:
        raise CartError("port busy or not ready")
    try:
        lines, ok = cart.command(cmd, payload, timeout=timeout, progress=progress)
    except SystemExit as e:              # the cart answered ERR
        raise CartError(str(e.code))
    except (TimeoutError, picoleco.serial.SerialException) as e:
        raise CartError(str(e) or "connection lost")
    finally:
        cart.s.close()
    if payload is not None:
        crc = [l for l in lines if l.startswith("crc=")]
        if not crc or int(crc[0][4:], 16) != (zlib.crc32(payload) & 0xFFFFFFFF):
            raise CartError("the upload was corrupted (CRC mismatch)")
    return lines, ok


class App:
    def __init__(self, root, port):
        self.root, self.port = root, port
        self.jobs, self.results = queue.Queue(), queue.Queue()
        self.busy = False
        self.dir = ""                    # folder shown, "" = root
        self.state = None
        self.dev_file, self.dev_stamp = None, None
        root.title("SD-1000-VR")
        root.minsize(700, 660)

        top = ttk.Frame(root, padding=8)
        top.pack(fill="x")
        self.status = ttk.Label(top, text="Looking for the cart...", font=("Segoe UI", 11, "bold"))
        self.status.pack(side="left")
        self.detail = ttk.Label(top, text="", foreground="#666")
        self.detail.pack(side="right")

        hw = ttk.LabelFrame(root, text="Hardware", padding=8)
        hw.pack(fill="x", padx=8, pady=(0, 8))
        self.hw = {}
        for i, (key, title) in enumerate((("console", "Console"), ("video", "Video"),
                                          ("cart", "Cart"), ("storage", "Storage"))):
            ttk.Label(hw, text=title + ":", foreground="#666").grid(row=i // 2, column=(i % 2) * 2, sticky="w", padx=(0, 6))
            self.hw[key] = ttk.Label(hw, text="-", width=40)
            self.hw[key].grid(row=i // 2, column=(i % 2) * 2 + 1, sticky="w", padx=(0, 12))

        con = ttk.LabelFrame(root, text="Console", padding=8)
        con.pack(fill="x", padx=8)
        for text, cmd in (("Reset", "reset"), ("Back to menu", "menu")):
            ttk.Button(con, text=text, command=lambda c=cmd: self.simple(c)).pack(side="left", padx=(0, 6))
        ttk.Button(con, text="UF2 bootloader", command=self.bootsel).pack(side="right")
        ttk.Button(con, text="Reboot cart", command=lambda: self.simple("reboot")).pack(side="right", padx=6)

        # menu settings: each box is one line of SD1000.CFG on the cart
        self.OPTS = (("columns", "40", 1, "40 columns"), ("rows", "24", 2, "24 rows"), ("title", "off", 4, "No title screen"),
                     ("extensions", "off", 16, "Hide extensions"), ("big_roms", "off", 32, "No ROMs over 192K"))
        self.optvar = {}
        self.opts_seen = None
        mset = ttk.LabelFrame(root, text="Menu settings (SD1000.CFG)", padding=8)
        mset.pack(fill="x", padx=8, pady=(8, 0))
        for key, _, _, label in self.OPTS:
            self.optvar[key] = tk.BooleanVar()
            ttk.Checkbutton(mset, text=label, variable=self.optvar[key], command=self.set_opts).pack(side="left", padx=(0, 10))

        dev = ttk.LabelFrame(root, text="Run from PC (into the cart's RAM, nothing stored)", padding=8)
        dev.pack(fill="x", padx=8, pady=8)
        row = ttk.Frame(dev)
        row.pack(fill="x")
        self.dev_name = ttk.Label(row, text="No ROM chosen", width=44)
        self.dev_name.pack(side="left")
        ttk.Button(row, text="Choose...", command=self.dev_choose).pack(side="left", padx=6)
        self.dev_run = ttk.Button(row, text="Run", command=self.dev_start, state="disabled")
        self.dev_run.pack(side="left")
        row = ttk.Frame(dev)
        row.pack(fill="x", pady=(6, 0))
        self.watch = tk.BooleanVar(value=True)
        ttk.Checkbutton(row, text="Run again whenever the file changes", variable=self.watch).pack(side="left")
        ttk.Label(row, text="Mapper").pack(side="left", padx=(16, 4))
        self.mapper = ttk.Combobox(row, values=list(MAPPERS), state="readonly", width=9)
        self.mapper.set("auto")
        self.mapper.pack(side="left")

        lib = ttk.LabelFrame(root, text="On the cart", padding=8)
        lib.pack(fill="both", expand=True, padx=8)
        bar = ttk.Frame(lib)
        bar.pack(fill="x")
        self.path = ttk.Label(bar, text="/")
        self.path.pack(side="left")
        ttk.Button(bar, text="Refresh", command=self.refresh).pack(side="right")
        ttk.Button(bar, text="Delete", command=self.delete).pack(side="right", padx=6)
        ttk.Button(bar, text="Upload here...", command=self.upload).pack(side="right")
        ttk.Button(bar, text="Start", command=self.open_selected).pack(side="right", padx=6)
        self.run_after = tk.BooleanVar(value=True)
        ttk.Checkbutton(bar, text="Start it after upload", variable=self.run_after).pack(side="right", padx=6)
        frame = ttk.Frame(lib)
        frame.pack(fill="both", expand=True, pady=(6, 0))
        self.tree = ttk.Treeview(frame, columns=("size",), selectmode="browse")
        self.tree.heading("#0", text="Name", anchor="w")
        self.tree.heading("size", text="Size", anchor="e")
        self.tree.column("size", width=90, anchor="e", stretch=False)
        sb = ttk.Scrollbar(frame, command=self.tree.yview)
        self.tree.configure(yscrollcommand=sb.set)
        sb.pack(side="right", fill="y")
        self.tree.pack(fill="both", expand=True)
        self.tree.bind("<Double-1>", lambda e: self.open_selected())
        self.tree.bind("<Return>", lambda e: self.open_selected())
        self.tree.bind("<Delete>", lambda e: self.delete())

        self.progress = ttk.Progressbar(root, maximum=100)
        self.progress.pack(fill="x", padx=8, pady=(8, 0))
        self.log = tk.Text(root, height=6, state="disabled", wrap="word", font=("Consolas", 9))
        self.log.pack(fill="x", padx=8, pady=8)

        # the whole window takes files: on the run box they run, anywhere else they are stored
        self.dev_box = dev
        if DND_FILES:
            root.drop_target_register(DND_FILES)
            root.dnd_bind("<<Drop>>", self.dropped)
            dev["text"] += ": drop a ROM here"
            lib["text"] += ": drop files anywhere else to store them"

        threading.Thread(target=self.worker, daemon=True).start()
        self.refresh()
        self.tick()
        self.pump()

    # ---- worker thread: the only place the serial port is used ----
    def worker(self):
        while True:
            label, fn, after = self.jobs.get()
            try:
                self.results.put((label, after, fn(), None))
            except CartError as e:
                self.results.put((label, after, None, str(e)))

    def submit(self, label, fn, after=None):
        self.busy = True
        self.jobs.put((label, fn, after))

    def pump(self):
        try:
            while True:
                label, after, value, err = self.results.get_nowait()
                self.busy = not self.jobs.empty()
                self.progress["value"] = 0
                if err:
                    if label:
                        self.say("%s: %s" % (label, err))
                    elif err == "not connected":
                        self.show_state(None)
                elif after:
                    after(value)
        except queue.Empty:
            pass
        self.root.after(50, self.pump)

    def say(self, text):
        self.log["state"] = "normal"
        self.log.insert("end", time.strftime("%H:%M:%S  ") + text + "\n")
        self.log.see("end")
        self.log["state"] = "disabled"

    def set_progress(self, done, total):
        self.root.after(0, lambda: self.progress.configure(value=done * 100 // total))

    # ---- status ----
    def tick(self):
        if not self.busy:
            self.submit(None, lambda: cart_do(self.port, "info", timeout=3)[0], self.got_info)
            if self.dev_file and self.watch.get():
                try:
                    stamp = (os.path.getmtime(self.dev_file), os.path.getsize(self.dev_file))
                except OSError:
                    stamp = None
                if stamp and stamp != self.dev_stamp:
                    if stamp == getattr(self, "dev_seen", None):     # unchanged for one tick: the build is done
                        self.dev_start()
                    self.dev_seen = stamp
        self.root.after(700, self.tick)

    def got_info(self, lines):
        info = dict(l.split("=", 1) for l in lines if "=" in l)
        self.show_state(info.get("state", "?"), info)

    def show_state(self, state, info=None):
        text = {None: "Cart not connected", "menu": "Menu showing", "game": "Game running",
                "noconsole": "No console (cart is not in a powered SG-1000 / SC-3000)"}.get(state, "State: %s" % state)
        self.status["text"] = text
        self.show_hw(info or {})
        if state != self.state:
            was, self.state = self.state, state
            if state is not None and was is None:
                self.refresh()

    def show_hw(self, i):
        """What the cart and its menu program found. The menu only reports when it runs,
        so the video chip is unknown from a cold start straight into a game."""
        n = lambda k: int(i.get(k, 0) or 0)
        gone = not i
        seen = n("vdp") > 0
        ver = n("vdp_version")
        mode = "40 column" if n("menu_opts") & 1 or n("vdp") == 1 else "80x48" if n("menu_rows") > 30 else "80x24"
        video = {1: "TMS9928A", 2: "F18A", 3: "PICO9918" + (" v%d.%d" % (ver >> 4, ver & 15) if ver else "")}.get(n("vdp"))
        video = "%s (%s menu)" % (video, mode) if video else "not reported yet"
        t = {
            "console": "-" if gone else "SG-1000 / SC-3000, powered" if n("console") else "none (cart is on USB power only)",
            "video": "-" if gone else video,
            "cart": "-" if gone else "firmware %s, %d bytes RAM spare" % (i.get("version", "?"), n("ram_free")),
            "storage": "-" if gone else "DAMAGED, left as it is (sd1000.py format)" if i.get("storage") == "damaged" else "blank (new cart)" if i.get("storage") == "blank" else "%.1f MB free of 15 MB" % (n("free_kb") / 1024) if n("free_kb") else "ready" if n("filesystem") else "not mounted",
        }
        for k, v in t.items():
            self.hw[k]["text"] = v
        if not gone and n("menu_opts") != self.opts_seen and not self.busy:     # follow the cart's file
            self.opts_seen = n("menu_opts")
            for key, _, bit, _ in self.OPTS:
                self.optvar[key].set(bool(self.opts_seen & bit))

    def set_opts(self):
        """Rewrite the ticked settings in SD1000.CFG, keeping every other line (key
        mappings, comments), then restart the menu so that it takes effect."""
        want = {k: self.optvar[k].get() for k, _, _, _ in self.OPTS}
        value = {k: v for k, v, _, _ in self.OPTS}
        self.opts_seen = None

        def go():
            try:
                lines = cart_do(self.port, "get SD1000.CFG")[0]
                old = b"".join(bytes.fromhex(l[4:]) for l in lines if l.startswith("hex=")).decode("latin-1")
            except CartError as e:
                if "no such file" not in str(e):
                    raise
                old = "# SD-1000 menu settings\r\n"
            keep = [l for l in old.splitlines() if l.partition("=")[0].strip().lower() not in want]
            keep += ["%s=%s" % (k, value[k]) for k in want if want[k]]
            data = ("\r\n".join(keep) + "\r\n").encode("latin-1")
            cart_do(self.port, "put %d SD1000.CFG" % len(data), data, timeout=30)
            return cart_do(self.port, "menu")[1]
        self.submit("menu settings", go, lambda ok: self.say("menu settings saved to SD1000.CFG; menu restarted"))

    # ---- console ----
    def simple(self, cmd):
        self.submit(cmd, lambda: cart_do(self.port, cmd)[1], lambda ok: self.say(cmd + ": done" + ok[2:]))

    def bootsel(self):
        if messagebox.askokcancel("UF2 bootloader", "Restart the cart's Pico into its UF2 bootloader?\n"
                                  "The console loses the cart until new firmware is copied or it is power cycled."):
            self.simple("bootsel")

    # ---- run from PC ----
    # files dragged onto the window (needs tkinterdnd2)
    def dropped(self, e):
        files = [f for f in self.root.tk.splitlist(e.data) if os.path.isfile(f)]
        b = self.dev_box
        x, y = e.x_root - b.winfo_rootx(), e.y_root - b.winfo_rooty()
        if not files:
            return
        if 0 <= x < b.winfo_width() and 0 <= y < b.winfo_height():
            self.dev_choose(files[0])
        else:
            self.upload(files)

    def dev_choose(self, f=None):
        f = f or filedialog.askopenfilename(filetypes=ROM_TYPES)
        if f:
            self.dev_file, self.dev_stamp = f, None
            self.dev_name["text"] = os.path.basename(f)
            self.dev_run["state"] = "normal"
            self.dev_start()

    def dev_start(self):
        f = self.dev_file
        try:
            data = open(f, "rb").read()
            self.dev_stamp = self.dev_seen = (os.path.getmtime(f), os.path.getsize(f))
        except OSError as e:
            return self.say("run: %s" % e)
        if not 2 <= len(data) <= 196608:
            return self.say("run: a ROM must be at most 192K")
        cmd = "run %d %d" % (len(data), MAPPERS[self.mapper.get()])
        t = time.monotonic()
        self.submit("run", lambda: cart_do(self.port, cmd, data, progress=self.set_progress)[1],
                    lambda ok: self.say("%s: %d bytes running (%.1fs)%s" % (
                        os.path.basename(f), len(data), time.monotonic() - t, ok[2:])))

    # ---- files on the cart ----
    def refresh(self):
        d = self.dir
        self.submit(None, lambda: cart_do(self.port, ("ls " + d).strip())[0], lambda lines: self.got_list(d, lines))

    def got_list(self, d, lines):
        self.path["text"] = "/" + d
        self.tree.delete(*self.tree.get_children())
        rows = []
        for l in lines:
            kind, _, name = l.partition(" ")
            if name and name != "System Volume Information":
                rows.append((kind != "<dir>", name.lower(), kind, name))
        if d:
            self.tree.insert("", "end", iid="..", text="..", values=("",))
        for _, _, kind, name in sorted(rows):
            isdir = kind == "<dir>"
            size = "" if isdir else ("%dK" % ((int(kind) + 1023) // 1024) if kind.isdigit() else kind)
            self.tree.insert("", "end", iid=("D" if isdir else "F") + name,
                             text=("[%s]" % name) if isdir else name, values=(size,))

    def selected(self):
        s = self.tree.selection()
        return s[0] if s else None

    def open_selected(self):
        s = self.selected()
        if not s:
            return
        if s == "..":
            self.dir = self.dir.rpartition("/")[0]
            self.refresh()
        elif s[0] == "D":
            self.dir = (self.dir + "/" + s[1:]).lstrip("/")
            self.refresh()
        else:
            p = (self.dir + "/" + s[1:]).lstrip("/")
            self.submit("start", lambda: cart_do(self.port, "launch " + p)[1],
                        lambda ok: self.say("started %s%s" % (p, ok[2:])))

    def upload(self, files=None):
        files = files or filedialog.askopenfilenames(filetypes=ROM_TYPES)
        for f in files:
            try:
                data = open(f, "rb").read()
            except OSError as e:
                self.say("upload: %s" % e)
                continue
            name = (self.dir + "/" + os.path.basename(f)).lstrip("/")
            run = self.run_after.get() and len(files) == 1 and f.lower().endswith((".sg", ".sc", ".rom", ".bin"))
            self.submit("upload", lambda n=name, b=data, r=run: self.store(n, b, r),
                        lambda how, n=name, b=data: self.say("stored %s (%d bytes, %s)" % (n, len(b), how)))
        if files:
            self.refresh()

    def store(self, name, data, run):
        # through the drive when it is mounted (quicker), else over the serial port
        drive = find_drive()
        if drive:
            how = drive_store(drive, name, data, self.set_progress)
        else:
            cart_do(self.port, "put %d %s" % (len(data), name), data, timeout=60, progress=self.set_progress)
            how = "serial"
        if run:
            for attempt in range(8):        # a file written through the drive takes a moment to arrive
                try:
                    ok = cart_do(self.port, "launch " + name)[1]
                    return how + ", started" + ok[2:]
                except CartError as e:
                    err = str(e)
                    time.sleep(0.5)
            raise CartError("stored, but not started: " + err)
        return how

    def delete(self):
        s = self.selected()
        if not s or s == "..":
            return
        p = (self.dir + "/" + s[1:]).lstrip("/")
        if messagebox.askokcancel("Delete", "Delete %s from the cart?" % p):
            self.submit("delete", lambda: cart_do(self.port, "rm " + p)[1], lambda ok: self.say("deleted " + p))
            self.refresh()


def main():
    port = None
    if "--port" in sys.argv:
        port = sys.argv[sys.argv.index("--port") + 1]
    root = TkinterDnD.Tk() if DND_FILES else tk.Tk()
    App(root, port)
    root.mainloop()


if __name__ == "__main__":
    main()
