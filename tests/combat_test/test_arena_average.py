import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from arena_average import average, digest, render


def save(path, data):
    path.parent.mkdir(exist_ok=True, parents=True)
    path.write_text(json.dumps(data), encoding="utf-8")


class AverageTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.base = Path(temp.name)

    def trial(self, day, *, legacy=False, indexed=False, mode="separate", **changes):
        root = self.base / f"run-{day}"
        stamp = f"202612{day:02}T023000Z"
        key = f"{stamp}_1280_arena_{mode}"
        group = "solo" if mode == "join" else "mixed"
        case = dict(key=key, mob="1280", mode=mode, name="Spinner", scenario="arena", group=group,
                    duration_ms=15000, evidence="summary", request_id=day*300, seed=day, blocked="",
                    primary={"site":"A"}, secondary={"site":"B"} if group=="mixed" else {})
        sources = {"src/a.cpp":"a"*64, "tests/b.py":"b"*64}
        driver = f"{day:064x}"
        manifest = dict(cases=[case], seed=day, sources=sources, driver=driver, pak=None)
        if not legacy:
            manifest.update(build=dict(version="v1.0", git_commit="a"*40, source_sha256=digest(sources),
                                       driver_sha256=driver, started_utc=f"2026-12-{day:02}T02:30:00Z"),
                            capture=dict(show=False, record=False))
        summary = dict(scenario="arena", group=group, complete=True, partial=False, contaminated=False, flags=[],
                       host=dict(checks={"target":True}, metrics={"count":2}),
                       client=dict(checks={"target":False}, metrics={"count":1}),
                       similarity_10={"count":5})
        summary.update(changes)
        save(root/"manifest.json", manifest)
        if indexed:
            save(root/"index.json", {key:summary})
        else:
            save(root/key/"summary.json", summary)
        return root

    def modify(self, root, change):
        path = root/"manifest.json"
        value = json.loads(path.read_text())
        change(value)
        save(path, value)

    def test_unique_runs_clean_partials_and_media(self):
        a = self.trial(1)
        b = self.trial(2, indexed=True, complete=False, partial=True, flags=["host.incomplete"],
                       client=dict(checks={"target":None}, metrics={"count":2}),
                       similarity_10={"count":10, "missing":10, "invalid":False},
                       media={"focus":{"0":{"audio":{"host":1,"client":0,"similarity_10":{"events":0}}}}})
        c = self.trial(3, contaminated=True)
        d = self.trial(4, complete=False, partial=True, flags=["host.missing_initial_census"])
        e = self.trial(5, complete=False, partial=True, host=dict(checks={"target":False}),
                       client=dict(checks={"target":False}), similarity_10={})
        result = average([b,a,c,d,e,a])
        cell = result["cells"]["1280","separate"]
        self.assertEqual(cell["host"]["target"], (2,2))
        self.assertEqual(cell["client"]["target"], (0,1))
        self.assertEqual(cell["scores"], {"count":(7.5,2), "focus.0.audio.events":(0,1)})
        self.assertEqual(cell["counts"], dict(complete=1,partial=1,excluded=3))
        text = render(result)
        self.assertIn("5 distinct runs",text)
        self.assertIn("count 7.50 | 2",text)
        self.assertIn("different driver hashes",text)
        self.assertIn("Version v1.0",text)
        for n in range(1,6):
            self.assertIn(f"{n:064x}",text)

    def test_duplicate_manifests_and_conflicting_copies(self):
        a = self.trial(1)
        copy = self.base/"renamed"
        save(copy/"manifest.json", json.loads((a/"manifest.json").read_text()))
        uid = next(a.glob("*/summary.json")).parent.name
        row = json.loads((a/uid/"summary.json").read_text())
        save(copy/"index.json", {uid:row})
        self.assertEqual(len(average([a,copy])["runs"]),1)
        row["complete"] = False
        save(copy/"index.json", {uid:row})
        with self.assertRaisesRegex(ValueError, "Conflicting copies"):
            average([a,copy])

    def test_legacy_digest_dates_and_independent_modes(self):
        a, b = self.trial(1,legacy=True), self.trial(2,mode="join")
        result = average([a,b])
        self.assertEqual(len(result["cells"]),2)
        self.assertEqual(result["runs"][0]["source"], result["runs"][1]["source"])
        self.assertIn("2026-12-01T02:30:00+00:00",render(result))
        self.assertIn("Version unknown",render(result))

    def test_build_and_plan_differences_are_not_pooled(self):
        a = self.trial(1)
        for change in (lambda m:m["cases"][0].update(duration_ms=8000),
                       lambda m:m["cases"][0]["primary"].update(site="X"),
                       lambda m:m["cases"][0].update(evidence="telemetry"),
                       lambda m:m["capture"].update(record=True),
                       lambda m:m["build"].update(version="v2.0"),
                       lambda m:m.update(pak="3"*64)):
            b = self.trial(2)
            self.modify(b,change)
            with self.assertRaisesRegex(ValueError, "Incompatible"):
                average([a,b])
        b=self.trial(2,legacy=True)
        self.modify(b,lambda m:m["sources"].update({"src/a.cpp":"2"*64}))
        with self.assertRaisesRegex(ValueError,"Incompatible source"):
            average([a,b])

    def test_blocked_unrun_and_invalid_fields(self):
        a, b = self.trial(1), self.trial(2)
        self.modify(a,lambda m:m["cases"][0].update(blocked="no native site"))
        key = json.loads((b/"manifest.json").read_text())["cases"][0]["key"]
        save(b/key/"summary.json", {})
        c = self.trial(3, similarity_10={"count":20}, host=dict(checks={"target":1},metrics={"count":2}))
        cell = average([a,b,c])["cells"]["1280","separate"]
        self.assertEqual(cell["counts"],dict(blocked=1,unrun=1,complete=1))
        self.assertEqual(cell["host"],{})
        self.assertEqual(cell["scores"],{})

    def test_cli_writes_standalone_text(self):
        a, b = self.trial(1), self.trial(2)
        path = self.base/"averages.txt"
        subprocess.run([sys.executable,"-B",str(Path(__file__).with_name("arena_average.py")),str(a),str(b),
                        "-o",str(path)], check=True)
        self.assertEqual(path.read_text(encoding="utf-8-sig"),render(average([a,b])))

    def test_fixture_changes_are_incompatible_even_if_selection_seeds_may_vary(self):
        a,b = self.trial(1), self.trial(2)
        for n, path in enumerate((a,b)):
            key = json.loads((path/"manifest.json").read_text())["cases"][0]["key"]
            save(path/key/"client"/"events.jsonl", dict(event="case", role="client", key=key,
                                                      seed_sha256=str(n)*64))
        with self.assertRaisesRegex(ValueError, "client_fixture"):
            average([a,b])

    def test_partial_spectator_keeps_known_no_only_in_verified_lane(self):
        a = self.trial(1, scenario="arena_party", spectators=True, complete=False, partial=True,
                       companion_outcomes={"1":{"outcome":"no_target_observed"}},
                       flags=["enemy0.spectator_outcome_unverified"])
        self.modify(a, lambda m:m["cases"][0].update(mode="companion",scenario="arena_party",spectators=True))
        cell = average([a])["cells"]["1280","companion"]
        self.assertEqual(cell["client"], {"target":(0,1)})
        self.assertEqual(cell["host"], {})
        self.assertEqual(cell["scores"], {})

    def test_unverified_setup_cannot_vote_and_bad_score_is_skipped(self):
        a = self.trial(1,complete=False,partial=True,flags=["host.setup_failed"])
        b = self.trial(2, host=dict(checks={"target":True},metrics={"count":False}))
        cell = average([a,b])["cells"]["1280","separate"]
        self.assertEqual(cell["host"]["target"], (1,1))
        self.assertEqual(cell["scores"], {})


if __name__ == "__main__":
    unittest.main()
