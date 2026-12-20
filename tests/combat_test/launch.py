"""Guarded local combat sessions for Windows 11 x64, using disposable game copies.

Only the two stock content archives are hard linked. The runner never attaches
to an existing process, switches desktops or sends input to either game.
"""

import ctypes as ct
import ctypes.wintypes as wt
import datetime as dt
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import uuid
from contextlib import contextmanager
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJECT = "MadeInAbyss-BSFD"
BIN = Path(PROJECT) / "Binaries/Win64"
PAKS = Path(PROJECT) / "Content/Paks"
SHIPPING = "MadeInAbyss-Win64-Shipping.exe"
SEED = "AbyssMP_123456_654321_112233.sav"
STOCK = {
    SHIPPING: "5277edfdeaf579c14355074f6d5e2e54ca14810df1ca32899a7d7f3b4f7f1a80",
    "OpenAL32.dll": "14256d3228dfa3af57011c723da1768575e013d126c5ef5c428ecaee1079e836",
    "dwmapi.dll": "21fafb3e49958e2b16721d57d5c1af3efcaaae6d91a430bb6124a67e80f5fb42",
    "UE4SS.dll": "3843d81a8280096b0de3c750eebf15507e374c250dc551cbf07e7be7acc1e2ba",
    "UE4SS-settings.ini": "e19a1281d546410297efb9b94e5ce36a4fcf4cb68a1aeddce50803d71082c721",
}
ARCHIVES = {
    f"{PROJECT}-WindowsNoEditor.pak": 20654694024,
    f"{PROJECT}-WindowsNoEditor_0_P.pak": 9620906778,
}
LAYOUT = HERE.parents[1] / "extras/MemberVariableLayout.ini"
LAYOUT_HASH = "2615586edc47c9f6d805fd5fd106e9bb8c18bbe37c720559b1c583ea9d00864f"
PACING_HASH = "ef95faee0dbdaf2ae0ae4f0c6713bf2342d1a75628019639540d92a9da8e1565"
DLL_PATHS = ("Steamworks/Steamv147/Win64", "Ogg/Win64/VS2015", "Vorbis/Win64/VS2015",
             "PhysX3/Win64/VS2015", "NVIDIA/NVaftermath/Win64", "Windows/XAudio2_9/x64", "DbgHelp")


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def digest(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def state(directory):
    return {p.name: digest(p) for p in sorted(directory.iterdir()) if p.is_file()}


def regular(path):
    return not path.is_symlink() and not path.is_junction()


def checked_file(path, expected):
    require(path.is_file() and regular(path) and digest(path) == expected.lower(),
            f"Unexpected input or hash mismatch for {path}")


def save(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def cases(plan):
    keys = [line.split("\t", 1)[0] for line in plan.read_text(encoding="utf-8").splitlines()]
    require(1 <= len(keys) <= 256 and all(re.fullmatch("[A-Za-z0-9_-]{1,78}", k) and not Path(k).is_reserved()
                         and k.lower() not in {"_batches", "_scratch"} for k in keys),
            "Unsafe or empty combat case key")
    require(len(set(k.lower() for k in keys)) == len(keys), "Duplicate case keys in plan")
    return keys


# Win32 APIs are bound only on Windows, so a non-Windows report reader can import the runner.
P = ct.c_void_p
U = wt.DWORD


class Startup(ct.Structure):
    _fields_ = [("cb", U), ("reserved", wt.LPWSTR), ("desktop", wt.LPWSTR), ("title", wt.LPWSTR),
                *[(k, U) for k in ("x", "y", "cx", "cy", "xc", "yc", "fill", "flags")],
                ("show", wt.WORD), ("cb2", wt.WORD), ("res", P), ("input", P), ("output", P), ("error", P)]


class Process(ct.Structure):
    _fields_ = [("ph", P), ("th", P), ("pid", U), ("tid", U)]


class ProcessEntry(ct.Structure):
    _fields_ = [("size", U), ("cnt", U), ("pid", U), ("heap", ct.c_size_t), ("module", U),
                ("threads", U), ("parent", U), ("base", wt.LONG), ("flags", U), ("exe", wt.WCHAR * 260)]


def bind(lib, name, result, *types):
    f = getattr(lib, name)
    f.restype = result
    f.argtypes = types
    return f


if os.name == "nt":
    kernel = ct.WinDLL("kernel32", use_last_error=True)
    user = ct.WinDLL("user32", use_last_error=True)
    get_name = bind(user, "GetUserObjectInformationW", wt.BOOL, P, ct.c_int, P, U, ct.POINTER(U))
    station = bind(user, "GetProcessWindowStation", P)
    thread_desk = bind(user, "GetThreadDesktop", P, U)
    thread_id = bind(kernel, "GetCurrentThreadId", U)
    open_input = bind(user, "OpenInputDesktop", P, U, wt.BOOL, U)
    create_desk = bind(user, "CreateDesktopW", P, wt.LPCWSTR, wt.LPCWSTR, P, U, U, P)
    close_desk = bind(user, "CloseDesktop", wt.BOOL, P)
    close = bind(kernel, "CloseHandle", wt.BOOL, P)
    create = bind(kernel, "CreateProcessW", wt.BOOL, wt.LPCWSTR, wt.LPWSTR, P, P, wt.BOOL, U,
                  P, wt.LPCWSTR, ct.POINTER(Startup), ct.POINTER(Process))
    resume = bind(kernel, "ResumeThread", U, P)
    wait = bind(kernel, "WaitForSingleObject", U, P, U)
    exit_code = bind(kernel, "GetExitCodeProcess", wt.BOOL, P, ct.POINTER(U))
    terminate = bind(kernel, "TerminateProcess", wt.BOOL, P, U)
    window_pid = bind(user, "GetWindowThreadProcessId", U, P, ct.POINTER(U))
    foreground = bind(user, "GetForegroundWindow", P)
    clip_rect = bind(user, "GetClipCursor", wt.BOOL, ct.POINTER(wt.RECT))
    metrics = bind(user, "GetSystemMetrics", ct.c_int, ct.c_int)
    get_class = bind(user, "GetClassNameW", ct.c_int, P, wt.LPWSTR, ct.c_int)
    enum_proc = ct.WINFUNCTYPE(wt.BOOL, P, wt.LPARAM)
    list_windows = bind(user, "EnumDesktopWindows", wt.BOOL, P, enum_proc, wt.LPARAM)
    post = bind(user, "PostMessageW", wt.BOOL, P, U, wt.WPARAM, wt.LPARAM)
    snapshot = bind(kernel, "CreateToolhelp32Snapshot", P, U, U)
    first = bind(kernel, "Process32FirstW", wt.BOOL, P, ct.POINTER(ProcessEntry))
    next_process = bind(kernel, "Process32NextW", wt.BOOL, P, ct.POINTER(ProcessEntry))
    create_job = bind(kernel, "CreateJobObjectW", P, P, wt.LPCWSTR)
    set_job = bind(kernel, "SetInformationJobObject", wt.BOOL, P, ct.c_int, P, U)
    assign = bind(kernel, "AssignProcessToJobObject", wt.BOOL, P, P)


def check(value):
    if not value:
        raise ct.WinError(ct.get_last_error())
    return value


def name(handle):
    buffer = ct.create_unicode_buffer(512)
    check(get_name(handle, 2, buffer, ct.sizeof(buffer), None))
    return buffer.value


def input_name():
    handle = check(open_input(0, False, 1))
    try:
        return name(handle)
    finally:
        close_desk(handle)


def foreground_pid():
    pid = U()
    window_pid(foreground(), ct.byref(pid))
    return pid.value


def clipping():
    rect = wt.RECT()
    check(clip_rect(ct.byref(rect)))
    return rect.left, rect.top, rect.right, rect.bottom


def active():
    result = set()
    record = ProcessEntry()
    record.size = ct.sizeof(record)
    handle = snapshot(2, 0)
    if handle == P(-1).value:
        raise ct.WinError(ct.get_last_error())
    try:
        check(first(handle, ct.byref(record)))
        while True:
            if record.exe.lower() in {SHIPPING.lower(), "madeinabyss.exe"}:
                result.add(record.pid)
            if not next_process(handle, ct.byref(record)):
                if ct.get_last_error() != 18:  # ERROR_NO_MORE_FILES
                    raise ct.WinError(ct.get_last_error())
                break
    finally:
        close(handle)
    return result


def windows(desktop, pid):
    result = []

    @enum_proc
    def visit(hwnd, _):
        owner = U()
        window_pid(hwnd, ct.byref(owner))
        if owner.value == pid:
            kind = ct.create_unicode_buffer(256)
            get_class(hwnd, kind, len(kind))
            result.append((hwnd, kind.value))
        return True

    ct.set_last_error(0)
    if not list_windows(desktop, visit, 0) and ct.get_last_error():
        raise ct.WinError(ct.get_last_error())
    return result


def own_lock(path, nonce):
    try:
        data = json.loads(path.read_text(encoding="utf-8-sig"))
        return data.get("nonce") == nonce and data.get("acquirer_pid") == os.getpid()
    except (OSError, ValueError):
        return False


@contextmanager
def claim(path, nonce):
    require(not active() and not path.exists(), "Another game or playtest is active")
    payload = {"acquirer_pid": os.getpid(), "nonce": nonce, "owner": "AbyssMultiplayer",
               "purpose": "Isolated combat comparison", "started_utc": dt.datetime.now(dt.UTC).isoformat()}
    with path.open("x", encoding="utf-8") as file:
        json.dump(payload, file)
    try:
        require(not active() and own_lock(path, nonce), "Game-test lock changed during acquisition")
        yield
    finally:
        if own_lock(path, nonce):
            path.unlink()


class PrivateDesktop:
    """One owned job and non-input desktop. A child verifies the desktop before any game starts."""

    def __init__(self, nonce, batch, report):
        self.nonce = nonce
        self.label = "AbyssMP_" + nonce
        self.batch = batch
        self.stats = report
        self.processes = []
        self.base = input_name()
        x, y, width, height = (metrics(i) for i in (76, 77, 78, 79))
        self.boundary = x, y, x + width, y + height
        require(self.base == "Default" and self.boundary == clipping(), "Input desktop unavailable or cursor clipped")
        self.desktop = None
        self.job = check(create_job(None, None))
        try:
            # x64 JOBOBJECT_EXTENDED_LIMIT_INFORMATION, JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE.
            limits = (U * 36)()
            limits[4] = 0x2000
            check(set_job(self.job, 9, limits, ct.sizeof(limits)))
            self.desktop = check(create_desk(self.label, None, None, 0, 0x1ff, None))
            self.path = name(station()) + "\\" + self.label
            require(name(self.desktop) == self.label and self.label != name(thread_desk(thread_id())),
                    "Private desktop creation failed")
            self.stats["desktop"] = self.path
        except BaseException:
            self.close()
            raise

    def guard(self):
        self.stats["focus_checks"] += 1
        current = foreground_pid()
        if input_name() != self.base or any(p.pid == current for p in self.processes):
            self.stats["focus_violations"] += 1
            raise RuntimeError("Input isolation changed, halting test")
        if clipping() != self.boundary:
            self.stats["clip_changes"] += 1
            raise RuntimeError("Cursor boundary changed, halting test")

    def start(self, command, cwd, env):
        self.guard()
        exe = Path(command[0])
        require(exe.is_absolute() and exe.is_file(), "Process path must be absolute")
        info = Startup()
        info.cb, info.desktop, info.flags, info.show = ct.sizeof(info), self.path, 1, 4
        proc = Process()
        args = ct.create_unicode_buffer(subprocess.list2cmdline(list(map(str, command))))
        pairs = sorted(env.items(), key=lambda item: item[0].upper())
        block = ct.create_unicode_buffer("\0".join(f"{k}={v}" for k, v in pairs) + "\0\0")
        # CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | CREATE_SUSPENDED
        check(create(str(exe), args, None, None, False, 0x08000404, block, str(cwd), ct.byref(info), ct.byref(proc)))
        self.processes.append(proc)
        try:
            check(assign(self.job, proc.ph))
            if resume(proc.th) == 0xffffffff:
                raise ct.WinError(ct.get_last_error())
        finally:
            close(proc.th)
        return proc

    def verify(self):
        for _ in range(18):
            self.guard()
            time.sleep(.06)
        proof = self.batch / "desktop.json"
        proc = self.start([sys.executable, "-I", "-B", Path(__file__).resolve(), "--child", proof],
                          self.batch, os.environ.copy())
        require(wait(proc.ph, 12000) == 0 and proof.exists(), "Private desktop preflight failed")
        data = json.loads(proof.read_text(encoding="utf-8"))
        require(data["pid"] == proc.pid and data["desktop"] == self.path and not data["active"]
                and data["foreground"] != proc.pid, "Desktop preflight did not isolate child")
        self.guard()

    def warm(self, client, audio):
        # Establish the app path's playback policy in a silent, separate disposable profile.
        folder = client.profile.parent / "AudioSetup"
        folder.mkdir()
        cmd = [client.exe, "-NoSteam", "-nosound", "-unattended", "-NoSplash", "-windowed",
               "-SaveToUserDir", "-UserDir=" + folder.as_posix() + "/"]
        process = self.start(cmd, client.exe.parent, client.environment(folder))
        try:
            deadline = time.monotonic() + 44
            while time.monotonic() < deadline:
                self.guard()
                require(wait(process.ph, 0) != 0, "Silent game initialization ended early")
                try:
                    audio.route(process, client.exe)
                    client.prepared = True
                    return
                except OSError as error:
                    if "0x80070057" not in str(error):
                        raise
                time.sleep(.15)
            raise RuntimeError("Audio application identity unavailable")
        finally:
            if wait(process.ph, 0) != 0:
                check(terminate(process.ph, 0))
                require(wait(process.ph, 6000) == 0, "Silent initialization process did not close")

    def close(self):
        for process in self.processes:
            if wait(process.ph, 0) != 0:
                terminate(process.ph, 154)
                wait(process.ph, 5000)
            close(process.ph)
        close(self.job)
        if self.desktop:
            close_desk(self.desktop)


def copy_file(source, target, expected=None):
    require(source.is_file() and regular(source), f"Unsafe fixture file {source}")
    target.parent.mkdir(parents=True, exist_ok=True)
    with source.open("rb") as source_fd, target.open("xb") as target_fd:
        shutil.copyfileobj(source_fd, target_fd, 1024 * 1024)
    require(target.stat().st_nlink == 1, f"Unexpected link in disposable copy {target}")
    checked_file(target, expected or digest(source))


class Client:
    def __init__(self, root, role, config, plan, keys, dll, report):
        self.role = role
        guest = role == "client"
        base = root / ("guest" if guest else "desktop")
        self.profile = base / ("GuestProfile" if guest else "Profile")
        self.game = base / "Game"
        self.exe = self.game / BIN / SHIPPING
        self.probe = self.exe.parent / "Mods/AbyssTitleProbe"
        self.log = self.probe / "probe.log"
        self.prepared = False
        self.proc = None
        self.log_position = 0
        self.unfinished = b""
        self.detail = {"role": role, "done": False}
        self.on_case = config.get("on_case") if role=="host" else None
        self.preview = config.get("preview")
        self.keys = keys
        report["results"].append(self.detail)
        installed = Path(config["game"]).resolve()
        seeds = Path(config["fixtures"]).resolve() / ("GuestSaveGames" if guest else "SaveGames")
        require(not base.exists(), "Disposable copy already exists")
        require(all(len(str(self.profile / "evidence" / key / "frames/frame_000001.png")) < 255 for key in keys),
                "Frame filename too long, choose a shorter scratch path")
        hashes = STOCK.copy()
        if config.get("settings_sha256"):
            hashes["UE4SS-settings.ini"] = config["settings_sha256"].lower()
        for item, expected in hashes.items():
            copy_file(installed / BIN / item, self.exe.parent / item, expected)
        copy_file(LAYOUT, self.exe.parent / LAYOUT.name, LAYOUT_HASH)
        (self.exe.parent / "steam_appid.txt").write_text("1324340", encoding="ascii")
        for file in (installed / "Engine").rglob("*"):
            require(regular(file), f"Unexpected link in stock Engine folder {file}")
            if file.is_file():
                copy_file(file, self.game / file.relative_to(installed))
        (self.game / PAKS).mkdir(parents=True)
        for item, size in ARCHIVES.items():
            source = installed / PAKS / item
            require(source.is_file() and regular(source) and source.stat().st_size == size,
                    f"Stock content changed {item}")
            os.link(source, self.game / PAKS / item)
        if config.get("arena_pak"):
            # Only the explicitly selected content archive goes into these two disposable copies.
            pak = Path(config["arena_pak"])
            require(pak.suffix.lower() == ".pak" and regular(pak) and pak.name not in ARCHIVES,
                    "Expected one additional regular content PAK")
            copy_file(pak, self.game / PAKS / pak.name, config["arena_pak_sha256"])
            self.detail["arena_pak_sha256"] = config["arena_pak_sha256"]
        self.probe.parent.mkdir()
        (self.probe.parent / "mods.txt").write_text("\n", encoding="ascii")
        self.saves = self.profile / "Saved/SaveGames"
        self.seeds = seeds
        self.detail["seed_sha256"] = {}
        for item in ("Slot00.sav", "Slot04.sav", "System.sav", SEED):
            expected = digest(seeds / item)
            self.detail["seed_sha256"][item] = expected
            copy_file(seeds / item, self.saves / item, expected)
        settings = self.profile / "Saved/Config/WindowsNoEditor"
        settings.mkdir(parents=True)
        (settings / "Engine.ini").write_text("[Audio]\nUnfocusedVolumeMultiplier=1.0\n", encoding="utf-8-sig")
        copy_file(plan, self.profile / "plan.tsv", report["plan_sha256"])
        self.evidence = self.profile / "evidence"
        self.evidence.mkdir()
        self.dll = dll
        self.sha = report["sha256"]
        self.pacing = config.get("pacing_dll")
        self.detail["loader_files"] = hashes

    def environment(self, profile):
        env = os.environ.copy()
        for key, directory in {"LOCALAPPDATA": "AppData/Local", "APPDATA": "AppData/Roaming",
                               "TEMP": "Temp", "UE-LocalDataCachePath": "Cache"}.items():
            target = profile / directory
            target.mkdir(parents=True)
            env[key] = str(target)
        env.update(TMP=env["TEMP"], SteamAppId="1324340", SteamGameId="1324340")
        extra = self.game / "Engine/Binaries/ThirdParty"
        env["PATH"] = ";".join(str(extra / d) for d in DLL_PATHS) + ";" + env["PATH"]
        return env

    def launch(self, desktop):
        require(self.prepared, "Audio policy missing")
        copy_file(self.dll, self.probe / "dlls/main.dll", self.sha)
        (self.probe / "enabled.txt").touch(exist_ok=False)
        command = [self.exe, "-NoSteam", "-SaveToUserDir", "-UserDir=" + self.profile.as_posix() + "/",
                   "-AbyssTitleTravelProbe", "-FixedSeed", "-windowed", "-ResX=800", "-ResY=450",
                   "-NoSplash", "-unattended"]
        if self.role == "baseline":
            command.append("-AbyssCombatBaseline")
        if self.pacing:
            pacing = self.probe.parent / "AbyssTestFramePacing"
            copy_file(Path(self.pacing), pacing / "dlls/main.dll", PACING_HASH)
            (pacing / "enabled.txt").touch(exist_ok=False)
            command.append("-AbyssTestFramePacing")
        width, height = metrics(0), metrics(1)
        if width >= 1656 and height >= 520:
            command.extend(["-WinX=" + str(width - 828 if self.role == "client" else 12), "-WinY=12"])
        elif width >= 840 and height >= 1030:
            command.extend(["-WinX=12", "-WinY=" + str(height - 512 if self.role == "client" else 12)])
        self.proc = desktop.start(command, self.exe.parent, self.environment(self.profile))
        self.started = time.monotonic()
        self.detail.update(pid=self.proc.pid, command=list(map(str, command)))
        print(f"Started isolated {self.role} PID {self.proc.pid}", flush=True)

    def read_log(self):
        # Keep partial terminal lines across reads without repeatedly scanning long traces.
        if not self.log.is_file():
            return
        with self.log.open("rb") as file:
            file.seek(self.log_position)
            lines = (self.unfinished + file.read()).split(b"\n")
            self.log_position = file.tell()
        self.unfinished = lines.pop()
        for line in lines:
            if line.startswith((b"CASE ",b"END ")) and getattr(self,"on_case",None):
                self.on_case(line.split()[1].decode("ascii"), "Running" if line.startswith(b"CASE ") else "Recorded")
            if line.startswith(b"Title travel probe ready"):
                self.detail["ready"] = True
            if line.startswith((b"DONE:", b"FAIL:")):
                self.detail.update(done=True, terminal=line.decode("utf-8", "replace").strip())
                print(self.role, self.detail["terminal"], flush=True)
                if line.startswith(b"FAIL:"):
                    raise RuntimeError(self.detail["terminal"])

    def poll(self, desktop, audio):
        require(wait(self.proc.ph, 0) != 0, f"{self.role} exited during test")
        desk = thread_desk(self.proc.tid)
        if desk:
            require(name(desk) == desktop.label, "Game changed desktops")
        age = time.monotonic() - self.started
        if not self.detail.get("window"):
            for _, kind in windows(desktop.desktop, self.proc.pid):
                if kind == "UnrealWindow":
                    self.detail["window"] = age
                    break
            require(age <= 125, f"No game window on the private desktop for {self.role}")
        elif not self.detail.get("audio_policy") and age > self.detail["window"] + 1:
            require(audio.matches(self.proc.pid), "Per-app playback policy did not persist")
            self.detail["audio_policy"] = True
        require(not any(self.exe.parent.glob("crash_*.dmp")), f"{self.role} wrote a crash dump")
        self.read_log()
        require(self.detail.get("ready") or age < 180, f"No combat probe marker for {self.role}")

    def collect(self, batch, results, keys):
        self.detail["seeds_unchanged"] = all(digest(self.seeds / k) == h
                                            for k, h in self.detail["seed_sha256"].items())
        self.detail["copied_seed_unchanged"] = digest(self.saves / SEED) == self.detail["seed_sha256"][SEED]
        self.detail["post_save_sha256"] = state(self.saves)
        self.detail["dump_sizes"] = [p.stat().st_size for p in self.exe.parent.glob("crash_*.dmp")]
        for file, suffix in [(self.log, ".log"), (self.exe.parent / "UE4SS.log", "-UE4SS.log"),
                             (self.probe.parent / "AbyssTestFramePacing/frame-pacing.log", "-pacing.log")]:
            if file.is_file():
                copy_file(file, batch / (self.role + suffix))
        self.detail["cases_collected"] = []
        for key in keys:
            folder = self.evidence / key
            if folder.is_dir():
                collect_tree(folder, results / key / self.role, results)
                self.detail["cases_collected"].append(key)
        screenshots = self.profile / "Saved/Screenshots"
        if screenshots.is_dir():
            collect_tree(screenshots, batch / (self.role + "-screenshots"), results)


def collect_tree(source, dest, root):
    require(regular(source) and regular(dest) and dest.resolve().is_relative_to(root),
            f"Invalid evidence destination {dest}")
    require(not dest.exists() or not any(dest.iterdir()), f"Refusing to overwrite {dest}")
    for entry in source.rglob("*"):
        require(regular(entry) and (entry.is_dir() or entry.is_file() and entry.stat().st_nlink == 1),
                f"Unexpected link in evidence {entry}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    if source.drive == dest.drive and not dest.exists():
        source.rename(dest)
    else:
        shutil.copytree(source, dest, dirs_exist_ok=True)


def close_games(desktop, clients):
    for client in clients:
        if not client.proc or wait(client.proc.ph, 0) == 0:
            continue
        for window, kind in windows(desktop.desktop, client.proc.pid):
            if kind in ("UnrealWindow", "SlateAppWindow"):
                post(window, 0x10, 0, 0)  # WM_CLOSE only to a window in the owned private desktop.
    deadline = time.monotonic() + 55
    interrupted = None
    for client in clients:
        if not client.proc:
            continue
        while wait(client.proc.ph, 120) != 0 and time.monotonic() < deadline:
            try:
                desktop.guard()
            except (RuntimeError, OSError) as exc:
                # The game is already closing. Allow it to finish flushing its own evidence.
                interrupted = exc
        if wait(client.proc.ph, 0) == 0:
            code = U()
            check(exit_code(client.proc.ph, ct.byref(code)))
            client.detail["exit_code"] = code.value
        else:
            client.detail["exit_code"] = "timeout"
        print(f"{client.role} shutdown {client.detail['exit_code']}", flush=True)
    if interrupted is not None and sys.exc_info()[0] is None:
        raise interrupted


def play(clients, desktop, audio, lock, timeout_s):
    desktop.verify()
    for client in clients:
        require(own_lock(lock, desktop.nonce) and not active(), "Test slot changed during initialization")
        desktop.warm(client, audio)
    deadline = time.monotonic() + timeout_s
    next_check = 0
    finished = None
    while True:
        desktop.guard()
        now = time.monotonic()
        require(now < deadline, "Combat test timed out")
        if clients[0].preview:
            clients[0].preview.tick(clients,clients[0].keys)
        if now >= next_check:
            require(own_lock(lock, desktop.nonce), "Lost game-test lock")
            running = {c.proc.pid for c in clients if c.proc}
            require(active().issubset(running), "Unexpected game process")
            audio.poll(running)
            for client in clients:
                if not client.proc:
                    if client is clients[0] or clients[0].detail.get("window"):
                        client.launch(desktop)
                    break
                client.poll(desktop, audio)
            if all(c.detail["done"] for c in clients):
                if finished is None:
                    finished = now
                elif now >= finished + 2:  # Allow the final screenshot to reach disk.
                    return
            next_check = now + .35
        time.sleep(.06)


def run(config: dict, plan: Path, results: Path, dll: Path, baseline: bool, timeout_s: int):
    """Run one TSV batch on a solo game or on a host and client using the real Session transport."""
    require(os.name == "nt" and ct.sizeof(P) == 8 and sys.version_info >= (3, 12),
            "Interactive Windows 11 x64 with Python 3.12 or later is required")
    require(type(timeout_s) is int and timeout_s > 0 and type(baseline) is bool, "Invalid mode or timeout")
    if __package__:
        from .audio import Audio
    else:
        from audio import Audio

    results = Path(results).resolve()
    plan = Path(plan).resolve(strict=True)
    dll = Path(dll).resolve(strict=True)
    scratch = Path(config.get("scratch") or HERE / "results/.scratch").resolve()
    game, originals, fixtures = (Path(config[key]).resolve(strict=True) for key in ("game", "originals", "fixtures"))
    lock = Path(config["lock"]).absolute()
    require(lock.name == "active-test.lock" and lock.parent.is_dir(), "Invalid coordination lock")
    require(game.drive == scratch.drive, "Game content and private scratch folder must be on the same volume")
    require(all(not dest.is_relative_to(src) for src in (game, originals, fixtures) for dest in (results, scratch)),
            "Scratch and results must be outside the game, fixtures and original saves")
    keys = cases(plan)
    roles = ("baseline",) if baseline else ("host", "client")
    for key in keys:
        for role in roles:
            out = results / key / role
            require(out.resolve().is_relative_to(results) and (not out.exists() or not any(out.iterdir())),
                    f"Output already populated or outside results: {out}")
    blob = dll.read_bytes()
    require(blob.startswith(b"MZ") and all(s.encode("utf-16-le") in blob for s in
            ("-NoSteam", "-AbyssTitleTravelProbe", "-SaveToUserDir", "-AbyssCombatBaseline")),
            "This is not the combat-test probe")
    nonce = uuid.uuid4().hex
    run_root = scratch / ("combat-" + nonce)
    timestamp = dt.datetime.now(dt.UTC).strftime("%Y%m%dT%H%M%SZ")
    batch = results / "_batches" / (timestamp + "-" + nonce)
    require(batch.resolve().is_relative_to(results), "Invalid batch path")
    report = dict(nonce=nonce, started_utc=timestamp, baseline=baseline, plan_sha256=digest(plan),
                  sha256=hashlib.sha256(blob).hexdigest(), batches=str(batch), results=[],
                  engine_seed=0, frame_pacing=bool(config.get("pacing_dll")),
                  focus_checks=0, focus_violations=0, clip_changes=0)
    clients = []
    with claim(lock, nonce):
        original = state(originals)
        batch.mkdir(parents=True)
        copy_file(plan, batch / "plan.tsv", report["plan_sha256"])
        run_root.mkdir(parents=True)
        print(f"Combat-test logs: {batch}", flush=True)
        started = time.monotonic()
        failures = []
        try:
            for role in roles:
                clients.append(Client(run_root, role, config, plan, keys, dll, report))
            audio = Audio(config.get("audio_device"))
            try:
                desktop = PrivateDesktop(nonce, batch, report)
                try:
                    try:
                        play(clients, desktop, audio, lock, timeout_s)
                    finally:
                        if config.get("preview"):
                            config["preview"].pause()
                        close_games(desktop, clients)
                finally:
                    desktop.close()
                    report["desktop_unchanged"] = input_name() == desktop.base
            finally:
                try:
                    report.update(default_unchanged=audio.defaults() == audio.original,
                                  playback_endpoint=audio.target, game_audio_pids=sorted(audio.observed))
                finally:
                    audio.close()
        except BaseException as exc:
            report["error"] = str(exc)
            raise
        finally:
            try:
                for client in clients:
                    try:
                        client.collect(batch, results, keys)
                    except Exception as exc:
                        failures.append(f"{client.role} evidence collection: {exc}")
                report["collection_errors"] = failures
                report["originals_unchanged"] = state(originals) == original
                report["seeds_unchanged"] = len(clients) == len(roles) and all(
                    c.detail.get("seeds_unchanged") and c.detail.get("copied_seed_unchanged") for c in clients)
            finally:
                report["elapsed_s"] = round(time.monotonic() - started, 3)
                save(batch / "safety.json", report)
        require(not failures, ", ".join(failures))
        require(report["originals_unchanged"] and report["seeds_unchanged"], "Save integrity check failed")
        require(report["default_unchanged"] and report["desktop_unchanged"], "Environment changed during test")
        require(len(report["game_audio_pids"]) == len(roles), "Missing per-game WASAPI session")
        for client in clients:
            detail = client.detail
            require(detail["done"] and detail.get("ready") and detail.get("audio_policy")
                    and detail["exit_code"] == 0 and not detail["dump_sizes"], f"Probe failed: {client.role}")
            require(detail["cases_collected"] == keys, f"Missing case directories for {client.role}")
        # Only dispose of our successful, uniquely named copies after evidence has been retained.
        require(run_root.resolve() == run_root and run_root.parent == scratch
                and run_root.name == "combat-" + nonce and regular(run_root),
                "Unexpected scratch directory")
        shutil.rmtree(run_root)
    return report


if __name__ == "__main__":
    # This helper runs in the private desktop to verify isolation. It never starts a game.
    require(len(sys.argv) == 3 and sys.argv[1] == "--child", "Use the combat-test entry point")
    desktop_name = name(thread_desk(thread_id()))
    save(Path(sys.argv[2]), dict(pid=os.getpid(), desktop=name(station()) + "\\" + desktop_name,
                                active=input_name() == desktop_name, foreground=foreground_pid()))
