"""Offline checks for the arena command and its transport plan."""
import unittest
import tempfile
import json
from pathlib import Path
from contextlib import ExitStack
from unittest.mock import Mock
from unittest.mock import patch
import arena
from plan import line


class ArenaCommand(unittest.TestCase):
    def cases(self, *args):
        return arena.cases(arena.arguments(args), "20261220T073000Z")

    def test_defaults(self):
        rows = self.cases("--enemy", "1281")
        self.assertEqual([(r["scenario"], r["group"]) for r in rows],
                         [("arena", "mixed"), ("arena_party", "mixed")])
        for r in rows:
            self.assertEqual(r["duration_ms"],15000)
            self.assertEqual(r["primary"]["class_path"], r["secondary"]["class_path"])
            self.assertEqual(r["primary"]["map_key"], r["secondary"]["map_key"])
            self.assertGreaterEqual(r["min_cross_cm"],4000)
            self.assertEqual(r["evidence"],"summary")
            self.assertEqual(len(line(r).split("\t")),48)
        self.assertEqual(rows[0]["primary"], rows[1]["primary"])
        self.assertEqual(rows[0]["secondary"], rows[1]["secondary"])

    def test_manual(self):
        rows=self.cases("-e","1281","-m","companian, join, seperate","-t","8")
        self.assertEqual([r["mode"] for r in rows],["companion","join","separate"])
        self.assertEqual(len({r["key"] for r in rows}),3)
        self.assertTrue(all(r["duration_ms"]==8000 for r in rows))
        self.assertFalse(rows[1]["secondary"])
        self.assertEqual(rows[0]["primary"],rows[1]["primary"])
        self.assertEqual(rows[2]["scenario"],"arena")

    def test_draw(self):
        rows=self.cases("--qty","10","--seed","216")
        self.assertEqual(len(rows),20)
        self.assertEqual(len({r["mob"] for r in rows}),10)
        self.assertEqual(rows,self.cases("-q","10","--seed","216"))
        for i in range(0,len(rows),2):
            self.assertEqual(rows[i]["mob"],rows[i+1]["mob"])

    def test_join_only(self):
        row,=self.cases("--enemy","1280","-m","join","--full")
        self.assertEqual(row["scenario"],"arena")
        self.assertEqual(row["evidence"],"telemetry")
        self.assertFalse(row["secondary"])

    def test_invalid(self):
        with patch("sys.stderr"):
            for args in [("-q","-1"),("-e","1280","-q","1"),("-t","0"),("-t","181"),("-m","noise")]:
                with self.subTest(args=args),self.assertRaises((SystemExit,ValueError)):
                    self.cases(*args)

    def test_no_duplicate_modes(self):
        self.assertEqual(len(self.cases("-e","1281","-m"," separate, SEPARATE ")),1)

    def test_independent_capture_flags(self):
        for flags,show,record in [((),False,False),(("--show",),True,False),
                                  (("--record",),False,True),(("--show","--record"),True,True)]:
            args=arena.arguments(["-e","1281",*flags])
            self.assertEqual((args.show,args.record),(show,record))
            row=self.cases("-e","1281",*flags)[0]
            self.assertEqual(line(row).split("\t")[11],"summary-video" if flags else "summary")
        self.assertEqual(self.cases("-e","1281","--full","--record")[0]["evidence"],"telemetry-video")

    def test_all_covers_every_enemy_without_fabricating_placements(self):
        rows=self.cases("--all","-m","separate,companion,join,join-companion")
        roster=arena.arena_sites.coverage()
        self.assertEqual(len(roster),86)
        self.assertEqual(len({(r["mob"],r["mode"]) for r in rows}),len(roster)*4)
        self.assertEqual(len({r["key"] for r in rows}),len(rows))
        for row in rows:
            kind="joined" if row["mode"].startswith("join") else "separate"
            self.assertEqual(bool(row["blocked"]),not roster[row["mob"]][kind])
            if not row["blocked"]:
                self.assertEqual(len(line(row).split("\t")),48)
        self.assertEqual(sum(not row["blocked"] for row in rows),224)

    def test_reuse_pair_across_species_by_default(self):
        with tempfile.TemporaryDirectory() as tmp, ExitStack() as stack:
            out=Path(tmp)
            launch=Mock()
            for key,value in (("OUTPUT",out),("config",lambda _:{}),("inventory",dict),
                              ("compile_driver",lambda _:Path(__file__)),("launcher",lambda *a:launch)):
                stack.enter_context(patch.object(arena.run,key,value))
            stack.enter_context(patch("builtins.print"))
            stack.enter_context(patch.object(arena,"report",return_value=dict(complete=True,contaminated=False,flags=[])))
            stack.enter_context(patch.object(arena,"markdown",return_value=""))
            self.assertEqual(arena.main(["-e","1280","-e","1281"]),0)
            launch.assert_called_once()
            cases,baseline=launch.call_args.args
            self.assertFalse(baseline)
            self.assertEqual(len({c["key"] for c in cases}),4)
            self.assertEqual({c["mob"] for c in cases},{"1280","1281"})
            self.assertGreaterEqual(arena.arguments(["--all"]).batch,224)

    def test_explicit_clean_pair_per_case_and_readable_report(self):
        with tempfile.TemporaryDirectory() as tmp, ExitStack() as stack:
            out=Path(tmp)
            pair=Mock()
            for key, value in (("OUTPUT",out),("config",lambda _:{}),("inventory",dict),
                               ("compile_driver",lambda _:Path(__file__)),("launcher",lambda *a:pair)):
                stack.enter_context(patch.object(arena.run,key,value))
            stack.enter_context(patch("builtins.print"))
            side=dict(checks={"enemy_targeted_player":True}, metrics={"enemy_player_attack_count":2})
            row=dict(complete=True,contaminated=False,flags=[],group="mixed",scenario="arena",
                     host=side,client=side,similarity_10={"enemy_player_attack_count":10})
            stack.enter_context(patch.object(arena,"report",return_value=row))
            self.assertEqual(arena.main(["--enemy","1281","--batch","1"]),0)
            self.assertEqual([len(call.args[0]) for call in pair.call_args_list],[1,1])
            self.assertTrue(all(call.args[1] is False for call in pair.call_args_list))
            self.assertIn("| Yes | Yes |", next(out.glob("*/summary.md")).read_text(encoding="utf-8"))
            self.assertIn("2/2 processed", next(out.glob("*/progress.txt")).read_text(encoding="utf-8-sig"))
            self.assertEqual(len(json.loads(next(out.glob("*/index.json")).read_bytes())),2)
            build=json.loads(next(out.glob("*/manifest.json")).read_bytes())["build"]
            self.assertRegex(build["started_utc"],r"^\d{4}-\d{2}-\d{2}T.*Z$")
            self.assertRegex(build["version"],r"^\d+\.\d+\.\d+")
            for file in ("summary.md","progress.txt"):
                text=next(out.glob("*/"+file)).read_text("utf-8-sig")
                for key in ("version","source_sha256","driver_sha256","started_utc"):
                    self.assertIn(build[key],text)
