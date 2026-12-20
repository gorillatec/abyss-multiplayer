"""Portable preview checks with disposable frame files and no Tk windows."""
import io
import struct
import tempfile
import unittest
import zlib
from contextlib import redirect_stderr
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

if __package__:
    from . import arena_preview as preview
else:
    import arena_preview as preview


def png(width=800):
    def chunk(kind, data):
        return (struct.pack(">I", len(data)) + kind + data +
                struct.pack(">I", zlib.crc32(kind + data)))
    header = struct.pack(">IIBBBBB", width, 450, 8, 0, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(bytes((width + 1) * 450))) + chunk(b"IEND", b""))


class PreviewTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.clients = [SimpleNamespace(role=r, evidence=Path(tmp.name) / r) for r in preview.ROLES]
        self.rows = [dict(key=k, mob="1281", name="Mountain-spinner", mode=m)
                     for k, m in (("fight_a", "separate"), ("fight_b", "join"))]
        self.keys = [r["key"] for r in self.rows]

    def frames(self, role=0, case=0):
        folder = self.clients[role].evidence / self.keys[case] / "frames"
        folder.mkdir(parents=True, exist_ok=True)
        return folder

    def test_waits_for_completed_correct_size_without_touching_evidence(self):
        folder = self.frames()
        data = png()
        original = {"v_000000.png": data, "v_000100.png": data[:-4],
                    "v_000200.png": png(799), "v_200.png": data, "frame_000300.png": data}
        for name, body in original.items():
            (folder / name).write_bytes(body)
        self.assertEqual(preview._newest(folder, -1), (0, data))
        self.assertIsNone(preview._newest(folder, 0))
        self.assertEqual({p.name: p.read_bytes() for p in folder.iterdir()}, original)
        (folder / "v_000100.png").write_bytes(data)
        self.assertEqual(preview._newest(folder, 0), (100, data))

    def test_transition_never_mixes_cases_and_does_not_decode_twice(self):
        view = preview.Preview(self.rows)
        view.root, view.tk, view.header, view.scale = Mock(), Mock(), Mock(), 1
        view.panels = {r: (Mock(), Mock()) for r in preview.ROLES}
        view.tick(self.clients, self.keys)
        self.assertEqual(view.last, {"host": -1, "client": -1})
        for role in (0, 1):
            (self.frames(role) / "v_000050.png").write_bytes(png())
        view.tick(self.clients, self.keys)
        view.tick(self.clients, self.keys)
        self.assertEqual(view.tk.PhotoImage.call_count, 2)
        (self.frames(1, 1) / "v_000000.png").write_bytes(png())
        view.tick(self.clients, self.keys)
        self.assertEqual(view.last, {"host": -1, "client": 0})
        self.assertIsNone(view.panels["host"][1].image)
        label = view.header.configure.call_args.kwargs["text"]
        self.assertIn("Mountain-spinner", label)
        self.assertIn("join", label)

    def test_close_and_tk_failure_are_permanent_for_the_run(self):
        view = preview.Preview(self.rows)
        with patch.object(view, "_open", side_effect=RuntimeError("Tk unavailable")) as opened:
            with redirect_stderr(io.StringIO()) as err:
                view.tick(self.clients, self.keys)
                view.tick(self.clients, self.keys)
            self.assertIn("Tk unavailable", err.getvalue())
            opened.assert_called_once()
        view = preview.Preview(self.rows)
        root = view.root = Mock()
        root.update.side_effect = view.close
        with patch.object(view, "_draw") as draw:
            view.tick(self.clients, self.keys)
            view.tick(self.clients, self.keys)
            view.close()
            draw.assert_not_called()
            root.destroy.assert_called_once()


if __name__ == "__main__":
    unittest.main()
