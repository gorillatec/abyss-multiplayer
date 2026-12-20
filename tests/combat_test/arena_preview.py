"""Optional read-only view of the two private combat processes."""
import ctypes
import os
import re
import struct
import sys
from pathlib import Path


ROLES = ("host", "client")
FRAME = re.compile(r"v_([0-9]{6})\.png")
HEADER = b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR" + struct.pack(">II", 800, 450)
END = b"\x00\x00\x00\x00IEND\xae\x42\x60\x82"
LIMIT = 2 * 1024 * 1024


def _directory(path):
    return (path.is_dir() and not path.is_symlink()
            and not getattr(path, "is_junction", lambda: False)())


def _current(clients, keys):
    """The driver creates each frame directory when it begins that case."""
    roots = {c.role: Path(c.evidence) for c in clients if c.role in ROLES}
    keys = [k for k in keys if re.fullmatch(r"[A-Za-z0-9_-]{1,78}", k)]
    for key in reversed(keys):
        folders = {}
        for role, root in roots.items():
            folder = root / key / "frames"
            if _directory(root) and _directory(root / key) and _directory(folder):
                folders[role] = folder
        if folders:
            return key, folders
    return (keys[0] if keys else None), {}


def _newest(folder, after):
    """Read a complete frame once. The newest file can still be open for writing."""
    try:
        with os.scandir(folder) as files:
            candidates = [(int(m[1]), entry.path) for entry in files
                          if (m := FRAME.fullmatch(entry.name)) and int(m[1]) > after
                          and entry.is_file(follow_symlinks=False)]
    except OSError:
        return None
    for stamp, path in sorted(candidates, reverse=True):
        try:
            with open(path, "rb") as source:
                info = os.fstat(source.fileno())
                if info.st_nlink != 1 or not 45 <= info.st_size <= LIMIT:
                    continue
                if source.read(len(HEADER)) != HEADER:
                    continue
                source.seek(-len(END), os.SEEK_END)
                if source.read() != END:
                    continue
                source.seek(0)
                data = source.read(info.st_size)
                if len(data) == info.st_size and data.endswith(END):
                    return stamp, data
        except OSError:
            continue
    return None


def _show(root):
    if os.name != "nt":
        root.deiconify()
        return
    # A disabled HWND cannot take initial focus. Apply WS_EX_NOACTIVATE to
    # Tk's outer window before enabling the title-bar close button.
    from ctypes import wintypes as wt
    user = ctypes.WinDLL("user32", use_last_error=True)
    user.GetAncestor.argtypes = (wt.HWND, wt.UINT)
    user.GetAncestor.restype = wt.HWND
    user.GetWindowLongPtrW.argtypes = (wt.HWND, ctypes.c_int)
    user.GetWindowLongPtrW.restype = ctypes.c_ssize_t
    user.SetWindowLongPtrW.argtypes = (wt.HWND, ctypes.c_int, ctypes.c_ssize_t)
    user.SetWindowLongPtrW.restype = ctypes.c_ssize_t
    root.attributes("-disabled", True)
    root.deiconify()
    root.update_idletasks()
    hwnd = user.GetAncestor(root.winfo_id(), 2)  # GA_ROOT
    if not hwnd:
        raise ctypes.WinError(ctypes.get_last_error())
    style, no_activate = -20, 0x08000000
    user.SetWindowLongPtrW(hwnd, style, user.GetWindowLongPtrW(hwnd, style) | no_activate)
    if not user.GetWindowLongPtrW(hwnd, style) & no_activate:
        raise RuntimeError("Could not prevent preview activation")
    root.attributes("-disabled", False)
    if not user.GetWindowLongPtrW(hwnd, style) & no_activate:
        raise RuntimeError("Preview window style changed")


class Preview:
    """Call tick on the runner's main thread. Closing is final for this run."""

    def __init__(self, rows):
        self.titles = {r["key"]: f'{r["mob"]}  {r["name"]}     /     {r["mode"]}' for r in rows}
        self.root = None
        self.closed = False
        self.panels = {}
        self.last = {}
        self.current = None

    def _open(self):
        import tkinter as tk
        self.tk = tk
        root = self.root = tk.Tk()
        root.withdraw()
        root.title("Combat preview")
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.resizable(False, False)
        bg = "#14212b"
        root.configure(bg=bg)
        self.scale = 1 if root.winfo_screenwidth() >= 1656 and root.winfo_screenheight() >= 580 else 2
        self.header = tk.Label(root, bg=bg, fg="white", anchor="w", font=("Segoe UI", 12, "bold"))
        self.header.grid(row=0, column=0, columnspan=2, sticky="ew", padx=10, pady=(7, 0))
        for column, role in enumerate(ROLES):
            caption = tk.Label(root, bg=bg, fg="#8cdace" if not column else "#ffce90", anchor="w")
            caption.grid(row=1, column=column, sticky="ew", padx=10, pady=4)
            box = tk.Frame(root, width=800 // self.scale, height=450 // self.scale)
            box.grid(row=2, column=column, padx=6, pady=(0, 7))
            box.pack_propagate(False)
            panel = tk.Label(box, bg="#0a1118", fg="#bbcedf", borderwidth=0)
            panel.pack(fill="both", expand=True)
            self.panels[role] = caption, panel
        _show(root)

    def _draw(self, clients, keys):
        key, folders = _current(clients, keys)
        context = key, tuple((c.role, c.evidence) for c in clients)
        if context != self.current:
            self.current = context
            self.header.configure(text=self.titles.get(key, key or "Preparing encounter"))
            for role, (caption, panel) in self.panels.items():
                caption.configure(text="Host" if role == "host" else "Guest")
                panel.configure(image="", text="Waiting for a frame")
                panel.image = None
                self.last[role] = -1
        for role, folder in folders.items():
            frame = _newest(folder, self.last[role])
            if frame is None:
                continue
            stamp, data = frame
            try:
                image = self.tk.PhotoImage(master=self.root, data=data, format="png")
                if self.scale > 1:
                    image = image.subsample(self.scale)
            except self.tk.TclError:
                continue
            caption, panel = self.panels[role]
            panel.configure(image=image, text="")
            panel.image = image
            caption.configure(text=f'{"Host" if role == "host" else "Guest"}   {stamp / 1000:.2f} s')
            self.last[role] = stamp

    def tick(self, clients, keys):
        if self.closed:
            return
        try:
            if self.root is None:
                self._open()
            self.root.update()
            if not self.closed:
                self._draw(clients, keys)
        except Exception as exc:
            self.close()
            print(f"Combat preview disabled. Tests will continue. {exc}", file=sys.stderr, flush=True)

    def close(self):
        self.closed = True
        self.pause()

    def pause(self):
        """Release the window while shutdown, encoding and the next preflight run."""
        if self.root is not None:
            try:
                self.root.destroy()
            except Exception:
                pass
            self.root = None
            self.panels.clear()
            self.current = None
