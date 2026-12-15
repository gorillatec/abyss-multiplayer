"""Archive tests operate solely on synthetic data in tests/temp."""
import hashlib
import json
import os
from pathlib import Path
import stat
import tempfile
import unittest
from unittest.mock import patch
import warnings
import zipfile

if __package__:
    from . import archive
else:
    import archive


class TelemetryArchive(unittest.TestCase):
    def setUp(self):
        scratch = Path(__file__).resolve().parents[1] / "temp"
        scratch.mkdir(exist_ok=True)
        tmp = tempfile.TemporaryDirectory(prefix="combat-archive-", dir=scratch)
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / "round_A"
        self.case = self.root / "1280_mixed_host"
        self.case.mkdir(parents=True)
        self.zip = self.case / "telemetry.zip"
        self.frame = "snapshots/frame_000001.json"
        self.kept = {"case.json": json.dumps({"key": self.case.name}).encode(),
                     "summary.json": b"{}", "custom.json": b"user notes"}
        self.raw = {"mismatches.jsonl": b'{"missing":1}\r\n'}
        for role in ("baseline", "host", "client"):
            self.raw.update({f"{role}/events.jsonl": role.encode() * 5000,
                             f"{role}/effects.jsonl": b"",
                             f"{role}/{self.frame}": b'\xef\xbb\xbf{"a":1}\r\n'})
            self.kept.update({f"{role}/result.json": b"{}",
                              f"{role}/frames/frame_000001.png": b"unchanged"})
        for name, value in (self.raw | self.kept).items():
            path = self.case / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(value)
        (self.root / "ranked.jsonl").write_bytes(b"ranking")

    def check_files(self, expected):
        for name, value in expected.items():
            self.assertEqual((self.case / name).read_bytes(), value)
        self.assertEqual((self.root / "ranked.jsonl").read_bytes(), b"ranking")

    def test_pack_unpack_exact_bytes(self):
        self.assertEqual(archive.pack(self.case), self.zip)
        self.check_files(self.kept)
        self.assertFalse(any((self.case / n).exists() for n in self.raw))
        with zipfile.ZipFile(self.zip) as z:
            self.assertEqual(set(z.namelist()), set(self.raw))
            self.assertLess(self.zip.stat().st_size, sum(map(len, self.raw.values())))
            for n, b in self.raw.items():
                self.assertEqual(z.read(n), b)
        self.assertEqual(archive.pack(self.case), self.zip)
        self.assertEqual(archive.unpack(self.case), len(self.raw))
        self.assertEqual(archive.unpack(self.case), 0)
        self.check_files(self.raw | self.kept)

    def test_corruption_or_changed_source_keeps_originals(self):
        with patch.object(archive, "_verify", side_effect=ValueError("checksum")):
            with self.assertRaises(ValueError):
                archive.pack(self.case)
        self.check_files(self.raw | self.kept)

    def test_partial_restore_does_not_clobber(self):
        archive.pack(self.case)
        before = self.zip.read_bytes()
        edited = self.case / "client/events.jsonl"
        edited.write_bytes(b"edited")
        with self.assertRaises(FileExistsError):
            archive.unpack(self.case)
        with self.assertRaises(FileExistsError):
            archive.pack(self.case)
        self.assertFalse((self.case / "mismatches.jsonl").exists())
        self.assertEqual(edited.read_bytes(), b"edited")
        self.assertEqual(self.zip.read_bytes(), before)
        edited.write_bytes(self.raw["client/events.jsonl"])
        self.assertEqual(archive.unpack(self.case), len(self.raw) - 1)
        self.check_files(self.raw | self.kept)

    def test_resume_reuses_only_matching_archive(self):
        archive.pack(self.case)
        before = self.zip.read_bytes()
        archive.unpack(self.case)
        late = self.case / "host/snapshots/frame_000002.json"
        late.write_bytes(b"new")
        with self.assertRaises(FileExistsError):
            archive.pack(self.case)
        self.check_files(self.raw | self.kept)
        late.unlink()
        self.assertEqual(archive.pack(self.case), self.zip)
        self.assertEqual(before, self.zip.read_bytes())
        self.assertFalse(any((self.case / n).exists() for n in self.raw))
        self.check_files(self.kept)

    def test_restore_interruption_is_retryable(self):
        archive.pack(self.case)
        with patch.object(archive.shutil, "copyfileobj", side_effect=OSError("interruption")):
            with self.assertRaises(OSError):
                archive.unpack(self.case)
        self.assertEqual(archive.unpack(self.case), len(self.raw))
        self.check_files(self.raw | self.kept)

    def test_unrelated_directory_and_hardlinks(self):
        with self.assertRaises(ValueError):
            archive.pack(self.root)
        os.link(self.case / "host/events.jsonl", self.root / "hardlink")
        with self.assertRaises(ValueError):
            archive.pack(self.case)
        self.assertFalse(self.zip.exists())
        self.check_files(self.raw | self.kept)

    def test_unsafe_archives_are_rejected_before_writing(self):
        archive.pack(self.case)
        with zipfile.ZipFile(self.zip) as z:
            tag = z.comment
        for bad in ("../escape.json", "/absolute.json", "C:/log", "host\\events.jsonl",
                    "client/result.json", "link", "duplicate", "bad hash", "wrong case"):
            with self.subTest(bad=bad), warnings.catch_warnings():
                warnings.simplefilter("ignore", UserWarning)
                with zipfile.ZipFile(self.zip, "w") as z:
                    z.comment = b"wrong" if bad == "wrong case" else tag
                    for name in ["mismatches.jsonl", "host/events.jsonl"]:
                        if name.startswith("host/"):
                            if bad == "duplicate":
                                name = "mismatches.jsonl"
                            elif bad.endswith(("json", "jsonl", "log")):
                                name = bad
                        info = zipfile.ZipInfo(name)
                        if bad == "link":
                            info.external_attr = stat.S_IFLNK << 16
                        info.comment = hashlib.sha256(b"x").hexdigest().encode()
                        z.writestr(info, b"y" if bad == "bad hash" else b"x")
                if bad == "host\\events.jsonl":
                    # Windows ZipInfo converts backslashes at write time. Encode the
                    # invalid path in both the local header and the central directory.
                    encoded = self.zip.read_bytes().replace(b"host/events.jsonl", bad.encode())
                    self.assertEqual(encoded.count(bad.encode()), 2)
                    self.zip.write_bytes(encoded)
                with self.assertRaises(ValueError):
                    archive.unpack(self.case)
                self.check_files(self.kept)
                self.assertFalse((self.case / "mismatches.jsonl").exists())
                self.assertFalse((self.root / "escape.json").exists())


if __name__ == "__main__":
    unittest.main()
