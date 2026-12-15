"""Lossless per-case telemetry storage. Only the runner calls pack on completed cases.

Use python tests/combat_test/archive.py unpack CASE [CASE ...] before re-analysis.
The ZIP keeps paths relative to the case folder. It stores the case identity in
its comment and a SHA-256 digest in each member's comment.
"""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
from zipfile import ZIP_DEFLATED, ZipFile

ARCHIVE = "telemetry.zip"
ROLES = ("baseline", "host", "client")
# Exact writer paths only. Never accept absolute, nested or arbitrary filenames.
MEMBER = re.compile(
    r"mismatches\.jsonl|(?:baseline|host|client)/(?:events\.jsonl|effects\.jsonl|snapshots/frame_[0-9]{6}\.json)"
)


def _identity(path, directory=False):
    try:
        s = path.lstat()
    except FileNotFoundError:
        return None
    valid = stat.S_ISDIR(s.st_mode) if directory else stat.S_ISREG(s.st_mode) and s.st_nlink == 1
    if not valid or getattr(s, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        raise ValueError(f"Refusing linked or unexpected path {path}")
    return s.st_dev, s.st_ino, s.st_size, s.st_mtime_ns, s.st_ctime_ns


def _case(case_dir):
    root = Path(case_dir).absolute()
    for directory in (*reversed(root.parents), root):
        if directory.name == ".." or not _identity(directory, directory=True):
            raise ValueError(f"Invalid case directory {directory}")
    marker = root / "case.json"
    if not _identity(marker):
        raise ValueError(f"Missing case metadata {marker}")
    data = marker.read_bytes()
    if json.loads(data)["key"] != root.name:
        raise ValueError(f"Case key does not match {root.name}")
    return root, b"combat-v1:" + hashlib.sha256(data).hexdigest().encode("ascii")


def _sources(root):
    names = ["mismatches.jsonl"]
    for role in ROLES:
        if not _identity(root / role, directory=True):
            continue
        names.extend([f"{role}/events.jsonl", f"{role}/effects.jsonl"])
        folder = root / role / "snapshots"
        if _identity(folder, directory=True):
            names.extend(f"{role}/snapshots/{p.name}" for p in sorted(folder.iterdir()))
    return {n: s for n in names if MEMBER.fullmatch(n) and (s := _identity(root / n))}


def _hash(stream):
    return hashlib.file_digest(stream, "sha256").hexdigest().encode("ascii")


@contextmanager
def _create(path):
    """An interrupted write must not leave a partial file blocking the next attempt."""
    with path.open("xb") as stream:
        owned = os.fstat(stream.fileno())
        try:
            yield stream
        except BaseException:
            stream.close()
            if path.exists() and os.path.samestat(path.lstat(), owned):
                path.unlink()
            raise


def _verify(z, root, tag):
    """Check every member before any restore or removal, including existing destinations."""
    if z.comment != tag or not z.infolist():
        raise ValueError("Missing or mismatched combat archive identity")
    contents = {}
    for info in z.infolist():
        name = info.filename
        if (not MEMBER.fullmatch(name) or info.orig_filename != name or name in contents
                or stat.S_IFMT(info.external_attr >> 16) not in (0, stat.S_IFREG)
                or info.external_attr & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError(f"Invalid combat archive member {name!r}")
        path = root / name
        for parent in reversed(Path(name).parents):
            _identity(root / parent, directory=True)
        contents[name] = _identity(path)
    missing_bytes = sum(i.file_size for i in z.infolist() if contents[i.filename] is None)
    if missing_bytes > shutil.disk_usage(root).free:
        raise OSError(f"Insufficient space for telemetry at {root}")
    for info in z.infolist():
        name = info.filename
        with z.open(info) as member:
            if _hash(member) != info.comment:
                raise ValueError(f"Archive integrity failure in {name}")
        if contents[name]:
            with (root / name).open("rb") as source:
                if _hash(source) != info.comment:
                    raise FileExistsError(f"Different telemetry already exists at {root / name}")
    return contents


def _write(archive, root, tag, sources):
    with _create(archive) as stream:
        with ZipFile(stream, "w", ZIP_DEFLATED, compresslevel=4) as z:
            z.comment = tag
            for name in sources:
                digest = hashlib.sha256()
                with (root / name).open("rb") as source, z.open(name, "w", force_zip64=True) as dest:
                    while chunk := source.read(1024 * 1024):
                        dest.write(chunk)
                        digest.update(chunk)
                z.getinfo(name).comment = digest.hexdigest().encode("ascii")
        stream.flush()
        os.fsync(stream.fileno())


def pack(case_dir: Path) -> Path | None:
    """Compress once. After re-analysis, only discard byte-identical restored files."""
    root, tag = _case(case_dir)
    archive = root / ARCHIVE
    sources = _sources(root)
    identity = _identity(archive)
    if not identity:
        if not sources:
            return None
        _write(archive, root, tag, sources)
        identity = _identity(archive)
    with ZipFile(archive) as z:
        verified = _verify(z, root, tag)
        if set(sources) - set(verified):
            raise FileExistsError(f"New telemetry not in {archive}. Files retained.")
        if any(verified[n] != s for n, s in sources.items()) or _sources(root) != sources:
            raise RuntimeError("Telemetry changed during compression. Sources retained.")
    for name, before in sources.items():
        path = root / name
        if _identity(archive) != identity or _identity(path) != before:
            raise RuntimeError(f"File changed before removal, stopping at {path}")
        path.unlink()
    return archive


def unpack(case_dir: Path) -> int:
    """Restore missing files only, preserving the archive and all existing evidence."""
    root, tag = _case(case_dir)
    archive = root / ARCHIVE
    if not _identity(archive):
        return 0
    with ZipFile(archive) as z:
        missing = [n for n, previous in _verify(z, root, tag).items() if previous is None]
        for name in missing:
            path = root / name
            path.parent.mkdir(exist_ok=True, parents=True)
            with z.open(name) as source, _create(path) as dest:
                shutil.copyfileobj(source, dest, 1024 * 1024)
                dest.flush()
                with path.open("rb") as restored:
                    if _hash(restored) != z.getinfo(name).comment:
                        raise OSError(f"Restored bytes differ at {path}")
    return len(missing)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["unpack"])
    parser.add_argument("cases", type=Path, nargs="+")
    for directory in parser.parse_args().cases:
        print(f"Restored {unpack(directory)} files in {directory}")
