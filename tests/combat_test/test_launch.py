"""Offline runner checks. All process, lock, save and audio data here are disposable."""
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

if __package__:
    from . import launch
else:
    import launch


class LauncherTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        self.lock = self.root / "active-test.lock"
        self.plan = self.root / "plan.tsv"
        self.plan.write_text("a_1\tone\nb-2\ttwo\n")

    def test_plan_keys(self):
        self.assertEqual(launch.cases(self.plan), ["a_1", "b-2"])
        for key in ("", "../outside", "/absolute", "a/b", "_batches", "x" * 79, "a\nA"):
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                self.plan.write_text(key + "\ttest")
                launch.cases(self.plan)

    def test_large_roster_batch(self):
        self.plan.write_text("".join(f"enemy_{i}\tcase\n" for i in range(224)))
        self.assertEqual(len(launch.cases(self.plan)),224)
        self.plan.write_text("".join(f"enemy_{i}\tcase\n" for i in range(257)))
        with self.assertRaises(RuntimeError):
            launch.cases(self.plan)

    @patch.object(launch, "active")
    def test_lock_is_exclusive(self, active):
        active.return_value = {123}
        with self.assertRaises(RuntimeError), launch.claim(self.lock, "new"):
            self.fail("Claimed a running game")
        active.return_value = set()
        with launch.claim(self.lock, "new"):
            self.assertTrue(launch.own_lock(self.lock, "new"))
            self.lock.write_text('{"nonce":"replacement"}')
        with self.assertRaises(RuntimeError), launch.claim(self.lock, "other"):
            self.fail("Claimed another coordinator's slot")
        self.assertEqual(self.lock.read_text(), '{"nonce":"replacement"}')

    def test_desktop_focus_and_clip_changes_halt_the_run(self):
        desktop = object.__new__(launch.PrivateDesktop)
        desktop.base, desktop.boundary = "Default", (-800, 0, 800, 450)
        desktop.stats = {"focus_checks": 0, "focus_violations": 0, "clip_changes": 0}
        desktop.processes = [Mock(pid=123)]
        with (patch.object(launch, "input_name", return_value="Default") as active,
              patch.object(launch, "clipping", return_value=desktop.boundary) as clip,
              patch.object(launch, "foreground_pid", return_value=456) as pid):
            desktop.guard()
            clip.return_value = (10, 20, 50, 60)
            with self.assertRaisesRegex(RuntimeError, "Cursor boundary"):
                desktop.guard()
            clip.return_value = desktop.boundary
            pid.return_value = 123
            with self.assertRaisesRegex(RuntimeError, "Input isolation"):
                desktop.guard()
            pid.return_value, active.return_value = 456, "Private"
            with self.assertRaisesRegex(RuntimeError, "Input isolation"):
                desktop.guard()
        self.assertEqual(desktop.stats, {"focus_checks": 4, "focus_violations": 2, "clip_changes": 1})

    @unittest.skipUnless(os.name == "nt" and sys.version_info >= (3, 12), "Windows staging")
    def test_copy_and_collect_without_executing_a_game(self):
        config = {key: self.root / key for key in ("game", "fixtures", "originals", "scratch")}
        for directory in config.values():
            directory.mkdir()
        config["lock"] = self.lock
        game = config["game"]
        for folder in ("SaveGames", "GuestSaveGames"):
            for name in ("Slot00.sav", "Slot04.sav", "System.sav", launch.SEED):
                source = config["fixtures"] / folder / name
                source.parent.mkdir(exist_ok=True)
                source.write_text(folder)
        (config["originals"] / "test.sav").write_bytes(b"original")
        (game / launch.BIN).mkdir(parents=True)
        stock = {}
        for name in launch.STOCK:
            source = game / launch.BIN / name
            source.write_text(name)
            stock[name] = launch.digest(source)
        (game / launch.PAKS).mkdir(parents=True)
        (game / launch.PAKS / "stock.pak").write_bytes(b"x")
        dll = self.root / "fixture.bin"
        dll.write_bytes(b"MZ" + "-NoSteam -SaveToUserDir -AbyssTitleTravelProbe -AbyssCombatBaseline".encode("utf-16-le"))
        keys = launch.cases(self.plan)

        def simulate(clients, desktop, audio, lock, timeout):
            for client in clients:
                folder = "GuestSaveGames" if client.role == "client" else "SaveGames"
                seed = client.saves / launch.SEED
                self.assertEqual(seed.read_text(), folder)
                self.assertEqual(seed.stat().st_nlink, 1)
                self.assertEqual((client.profile / "plan.tsv").read_bytes(), self.plan.read_bytes())
                self.assertFalse(client.prepared)
                client.detail.update(audio_policy=True, exit_code=0)
                client.log.parent.mkdir()
                client.log.write_text("Title travel probe ready\nDO")
                client.read_log()
                self.assertFalse(client.detail["done"])
                with client.log.open("a") as output:
                    output.write("NE: fixture\n")
                client.read_log()
                audio.observed.add(client.role)
                for key in keys:
                    (client.evidence / key).mkdir()
                    (client.evidence / key / "events.jsonl").write_text(client.role)
            if timeout == 1:
                raise RuntimeError("simulated interruption")

        results = self.root / "results"
        module = f"{launch.__package__}.audio" if launch.__package__ else "audio"
        with (patch.dict(sys.modules, {module: Mock()}) as modules,
              patch.object(launch, "PrivateDesktop") as desktop,
              patch.object(launch, "active", return_value=set()),
              patch.object(launch, "input_name", return_value="Default"),
              patch.object(launch, "STOCK", stock),
              patch.object(launch, "ARCHIVES", {"stock.pak": 1}),
              patch.object(launch, "play", simulate)):
            desktop.return_value.base = "Default"
            modules[module].Audio.side_effect = lambda _: Mock(
                target="fake", observed=set(), original=(), defaults=Mock(return_value=()))
            for baseline in (True, False):
                report = launch.run(config, self.plan, results, dll, baseline, 30)
                self.assertTrue(report["originals_unchanged"] and report["seeds_unchanged"])
                self.assertFalse(self.lock.exists())
                self.assertFalse(list(config["scratch"].iterdir()))
                with self.assertRaisesRegex(RuntimeError, "already populated"):
                    launch.run(config, self.plan, results, dll, baseline, 30)
            for role in ("baseline", "host", "client"):
                for key in keys:
                    self.assertEqual((results / key / role / "events.jsonl").read_text(), role)
            partial = self.root / "interrupted"
            with self.assertRaisesRegex(RuntimeError, "simulated interruption"):
                launch.run(config, self.plan, partial, dll, False, 1)
            self.assertFalse(self.lock.exists())
            for role in ("host", "client"):
                self.assertTrue((partial / keys[0] / role / "events.jsonl").is_file())
            desktop.return_value.start.assert_not_called()


if __name__ == "__main__":
    unittest.main()
