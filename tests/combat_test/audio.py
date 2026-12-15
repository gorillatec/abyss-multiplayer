"""Route only the disposable executables to a chosen Windows playback endpoint.

Windows 11 (21H2+) AudioPolicyConfig vtable layout:
https://github.com/File-New-Project/EarTrumpet/blob/master/EarTrumpet/Interop/MMDeviceAPI/IAudioPolicyConfigFactoryVariantFor21H2.cs
"""

import ctypes as ct
import sys
import uuid
import winreg
from contextlib import contextmanager
from ctypes import POINTER, byref, c_long, c_ulong, c_void_p
from pathlib import Path

GUID = ct.c_ubyte * 16
Pointer = POINTER(c_void_p)
DWord = c_ulong


def guid(value):
    return GUID.from_buffer_copy(uuid.UUID(value).bytes_le)


def bind(lib, name, result, *types):
    method = getattr(lib, name)
    method.argtypes = types
    method.restype = result
    return method


def method(interface, index, *args, result=c_long):
    if not interface.value:
        raise RuntimeError("Windows audio interface is unavailable")
    address = ct.cast(interface, POINTER(Pointer)).contents[index]
    return ct.WINFUNCTYPE(result, c_void_p, *args)(address)


def check(hr):
    if hr < 0:
        raise OSError(f"Windows audio error {hr & 0xffffffff:#x}")


def release(interface):
    if interface.value:
        method(interface, 2, result=DWord)(interface)
        interface.value = None


ole = ct.WinDLL("ole32")
winrt = ct.WinDLL("combase")
initialize = bind(winrt, "RoInitialize", c_long, DWord)
uninitialize = bind(winrt, "RoUninitialize", None)
create_string = bind(winrt, "WindowsCreateString", c_long, ct.c_wchar_p, DWord, Pointer)
free_string = bind(winrt, "WindowsDeleteString", c_long, c_void_p)
string_data = bind(winrt, "WindowsGetStringRawBuffer", c_void_p, c_void_p, POINTER(DWord))
activate = bind(winrt, "RoGetActivationFactory", c_long, c_void_p, POINTER(GUID), Pointer)
create = bind(ole, "CoCreateInstance", c_long, POINTER(GUID), c_void_p, DWord, POINTER(GUID), Pointer)
deallocate = bind(ole, "CoTaskMemFree", None, c_void_p)

ENUMERATOR = guid("BCDE0395-E52F-467C-8E3D-C4579291692E")
DEVICE_ENUMERATOR = guid("A95664D2-9614-4F35-A746-DE8DB63617E6")
SESSION_MANAGER = guid("77AA99A0-1BD6-484F-8BC7-2C654C9A9B6F")
SESSION_CONTROL = guid("bfb7ff88-7239-4fc9-8fa2-07c950be9c6d")
AUDIO_POLICY = guid("ab3d4648-e242-459f-b02f-541c70306324")


@contextmanager
def hstring(value):
    handle = c_void_p()
    check(create_string(value, len(value), byref(handle)))
    try:
        yield handle
    finally:
        free_string(handle)


def render_id(device):
    out = c_void_p()
    check(method(device, 5, Pointer)(device, byref(out)))
    try:
        return ct.wstring_at(out).lower()
    finally:
        deallocate(out)


def endpoint(requested):
    """Require an unambiguous active adapter or full endpoint ID."""
    tree = r"SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render"
    found = []
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, tree) as root:
        for i in range(winreg.QueryInfoKey(root)[0]):
            key = winreg.EnumKey(root, i)
            identity = "{0.0.0.00000000}." + key.lower()
            with winreg.OpenKey(root, key) as device:
                if winreg.QueryValueEx(device, "DeviceState")[0] != 1:
                    continue
                if identity == requested.lower():
                    return identity
                with winreg.OpenKey(device, "Properties") as props:
                    try:
                        label = winreg.QueryValueEx(props, "{b3f8fa53-0004-438e-9003-51a46e139bfc},6")[0]
                    except FileNotFoundError:
                        continue
                    if label == requested:
                        found.append(identity)
    if len(found) != 1:
        raise RuntimeError(f"Expected one active audio adapter named {requested!r}, found {len(found)}")
    return found[0]


def sessions(device, watched):
    """Identify active WASAPI sessions, without recording or adjusting their levels."""
    manager = c_void_p()
    enumerator = c_void_p()
    result = set()
    try:
        check(method(device, 3, POINTER(GUID), DWord, c_void_p, Pointer)(
            device, byref(SESSION_MANAGER), 23, None, byref(manager)))
        check(method(manager, 5, Pointer)(manager, byref(enumerator)))
        count = DWord()
        check(method(enumerator, 3, POINTER(DWord))(enumerator, byref(count)))
        for i in range(count.value):
            base = c_void_p()
            control = c_void_p()
            pid, state = DWord(), DWord()
            try:
                check(method(enumerator, 4, DWord, Pointer)(enumerator, i, byref(base)))
                check(method(base, 0, POINTER(GUID), Pointer)(base, byref(SESSION_CONTROL), byref(control)))
                if method(control, 14, POINTER(DWord))(control, byref(pid)) < 0 or pid.value not in watched:
                    continue
                check(method(control, 3, POINTER(DWord))(control, byref(state)))
                if state.value == 1:
                    result.add(pid.value)
            finally:
                release(control)
                release(base)
        return result
    finally:
        release(enumerator)
        release(manager)


class Audio:
    def __init__(self, requested=None):
        if sys.getwindowsversion().build < 22000:
            raise RuntimeError("The audio route verifier requires Windows 11")
        self.devices = c_void_p()
        self.policy = c_void_p()
        self.observed = set()
        initialize_result = initialize(1)
        check(initialize_result)
        try:
            check(create(byref(ENUMERATOR), None, 23, byref(DEVICE_ENUMERATOR), byref(self.devices)))
            with hstring("Windows.Media.Internal.AudioPolicyConfig") as key:
                check(activate(key, byref(AUDIO_POLICY), byref(self.policy)))
            self.original = self.defaults()
            # Pin the current multimedia default for this run; never change system defaults.
            self.target = endpoint(requested) if requested else self.original[1]
            self.path = r"\\?\SWD#MMDEVAPI#" + self.target + "#{e6327cad-dcec-4949-ae8a-991e976a79d2}"
            self.poll(set())
        except BaseException:
            self.close()
            raise

    def defaults(self):
        result = []
        for role in (0, 1, 2):
            device = c_void_p()
            try:
                check(method(self.devices, 4, DWord, DWord, Pointer)(
                    self.devices, 0, role, byref(device)))
                result.append(render_id(device))
            finally:
                release(device)
        return result

    def read(self, pid, role):
        name, length = c_void_p(), DWord()
        try:
            hr = method(self.policy, 26, DWord, DWord, DWord, Pointer)(
                self.policy, pid, 0, role, byref(name))
            if (hr & 0xffffffff) in (0x80070490, 0x80070002):
                return ""
            check(hr)
            if not name.value:
                return ""
            data = string_data(name, byref(length))
            return ct.wstring_at(data, length.value)
        finally:
            free_string(name)

    def matches(self, pid):
        return all(self.read(pid, role).lower() == self.path.lower() for role in (0, 1))

    def route(self, child, exe):
        """Set per-app playback only after checking the still-open child handle."""
        length = DWord(32768)
        path = ct.create_unicode_buffer(length.value)
        query = bind(ct.WinDLL("kernel32", use_last_error=True), "QueryFullProcessImageNameW",
                     DWord, c_void_p, DWord, c_void_p, POINTER(DWord))
        if (exe.name != "MadeInAbyss-Win64-Shipping.exe" or exe.parent.name != "Win64" or
                not query(child.ph, 0, path, byref(length)) or Path(path.value).resolve() != exe.resolve()):
            raise RuntimeError("Refusing to route a different application")
        for role in (0, 1):
            if self.read(child.pid, role).lower() != self.path.lower():
                with hstring(self.path) as name:
                    check(method(self.policy, 25, DWord, DWord, DWord, c_void_p)(
                        self.policy, child.pid, 0, role, name))
        if not self.matches(child.pid) or self.defaults() != self.original:
            raise RuntimeError("Per-app playback policy failed verification")

    def poll(self, watched):
        devices = c_void_p()
        count = DWord()
        found = False
        try:
            check(method(self.devices, 3, DWord, DWord, Pointer)(
                self.devices, 0, 1, byref(devices)))
            check(method(devices, 3, POINTER(DWord))(devices, byref(count)))
            for i in range(count.value):
                device = c_void_p()
                try:
                    check(method(devices, 4, DWord, Pointer)(devices, i, byref(device)))
                    target = render_id(device) == self.target
                    found |= target
                    playing = sessions(device, watched) if watched else set()
                    if playing and not target:
                        raise RuntimeError("Game sessions detected on the wrong playback device")
                    self.observed.update(playing)
                finally:
                    release(device)
        finally:
            release(devices)
        if not found:
            raise RuntimeError("The configured playback device is no longer available")

    def close(self):
        release(self.policy)
        release(self.devices)
        uninitialize()
