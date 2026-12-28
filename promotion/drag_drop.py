"""Build the standalone Steam install from an existing manual mod ZIP and stock UE4SS."""
import argparse
import hashlib
from pathlib import Path
import re
import tempfile
import zipfile

LOADER_SHA256 = "251ad0d1381a241750e036f5918cbf2b5d7ec58ebc608cb2dd09d459d0c81e45"
GAME = "MadeInAbyss-BSFD/"
BIN = GAME + "Binaries/Win64/"
MOD = "Mods/AbyssMultiplayer/"
PAK = "Content/Paks/~mods/AbyssMultiplayerEmotes_P.pak"
ASSET = "AbyssMultiplayer-Drag-and-Drop.zip"
RUNTIME = {
    "dwmapi.dll": "dwmapi.dll",
    "ue4ss/UE4SS.dll": "UE4SS.dll",
    "ue4ss/UE4SS-settings.ini": "UE4SS-settings.ini",
    "ue4ss/LICENSE": "UE4SS-LICENSE.txt",
}


def build(manual, loader, layout, output):
    match = re.fullmatch(r"AbyssMultiplayer-v(\d+\.\d+\.\d+)\.zip", manual.name)
    if not match or hashlib.sha256(loader.read_bytes()).hexdigest() != LOADER_SHA256:
        raise ValueError("Expected a versioned manual release and the official UE4SS_v4.0.0.zip")
    names = [MOD + part for part in ("dlls/main.dll", "dlls/steam_api64.dll", "LICENSE", "enabled.txt")]
    with zipfile.ZipFile(manual) as z:
        if sorted(i.filename for i in z.infolist() if not i.is_dir()) != sorted(names + [PAK]):
            raise ValueError("Unexpected manual package contents")
        if sum(i.file_size for i in z.infolist()) > 64_000_000:
            raise ValueError("Manual release exceeds the package limit")
        files = {BIN + name: z.read(name) for name in names}
        files[GAME + PAK] = z.read(PAK)
    if (match[1] + "\0").encode("utf-16le") not in files[BIN + MOD + "dlls/main.dll"] or \
            files[BIN + MOD + "enabled.txt"] != b"GitHub":
        raise ValueError("Wrong version or distribution channel")
    # UE4SS loads Mods and the layout beside the active DLL. Supply both
    # locations, but leave the secondary DLL and all mods.txt files alone.
    ini = layout.read_bytes()
    if b"[UClass]" not in ini or len(ini)>65536:
        raise ValueError("Missing UE4SS class layout")
    for name in names:
        files[BIN + "ue4ss/" + name] = files[BIN + name]
    for folder in (BIN, BIN+"ue4ss/"):
        files[folder+"MemberVariableLayout.ini"] = ini
    with zipfile.ZipFile(loader) as z:
        # Keep the loader license. No third-party mods, mods.txt or console bindings.
        for src, name in RUNTIME.items():
            files[BIN + name] = z.read(src)
    output.mkdir(parents=True, exist_ok=True)
    target = output / ASSET
    if target.exists():
        raise FileExistsError(target)
    with tempfile.TemporaryDirectory(dir=output) as temp:
        candidate = Path(temp) / ASSET
        with zipfile.ZipFile(candidate, "x") as z:
            for path, data in sorted(files.items()):
                if not data:
                    raise ValueError("Empty payload " + path)
                z.writestr(zipfile.ZipInfo(path), data, compress_type=zipfile.ZIP_DEFLATED)
        with zipfile.ZipFile(candidate) as z:
            if z.testzip() or sorted(z.namelist()) != sorted(files) or any(z.read(k) != v for k, v in files.items()):
                raise ValueError("Archive verification failed")
        candidate.rename(target)
    return target


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for opt in ("manual", "loader", "layout", "output"):
        parser.add_argument(opt, type=Path)
    target = build(**vars(parser.parse_args()))
    print(target.name, target.stat().st_size, hashlib.sha256(target.read_bytes()).hexdigest())
