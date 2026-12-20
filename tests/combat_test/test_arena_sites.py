"""Offline checks of encounter selection, without opening profiles or launching the game."""
from pathlib import Path
import unittest
from unittest.mock import patch

import arena_sites as arena
import plan


class ArenaSitesTests(unittest.TestCase):
    def test_distinct_draw_and_replay(self):
        cases = arena.build("A", count=10, seed=145)
        self.assertEqual(len({c["primary"]["class_path"] for c in cases}), 10)
        self.assertEqual(cases, arena.build("A", count=10, seed=145))
        order = [c["mob"] for c in cases]
        self.assertNotEqual(order, [c["mob"] for c in arena.build("A", count=10, seed=146)])
        for case in cases:
            a, b = case["primary"], case["secondary"]
            self.assertEqual(a["class_path"], b["class_path"])
            self.assertEqual(a["map_key"], b["map_key"])
            self.assertNotEqual(a["placement"], b["placement"])
            self.assertGreaterEqual(case["territory_gap_cm"], 3000)
            self.assertGreaterEqual(case["min_cross_cm"], 4000)
            self.assertEqual((case["scenario"], case["group"], case["origin"]), ("arena", "mixed", "host"))
            self.assertEqual(len(plan.line(case).split("\t")), 48)

    def test_both_modes_with_and_without_companions(self):
        explicit = ["BP_1281Kame_C", "1281", "1282"]
        cases = [arena.build("A", explicit, joined=j, party=p) for j in (False, True) for p in (False, True)]
        self.assertEqual(len({row["key"] for rows in cases for row in rows}), 8)
        self.assertEqual(len({row["request_id"] for rows in cases for row in rows}), 8)
        for sep, party, join, join_party in zip(*cases):
            self.assertEqual(sep["level"], 24)
            self.assertEqual(party["scenario"], "arena_party")
            self.assertEqual(join_party["scenario"], "arena_party")
            for row in (join, join_party):
                self.assertEqual(row["primary"], sep["primary"])
                self.assertEqual((row["group"], row["secondary"]), ("solo", {}))
                self.assertEqual(len(plan.line(row).split("\t")), 48)
        one, = arena.build("A", ["1280"], joined=True)
        self.assertEqual(one["level"], 23)
        with self.assertRaises(ValueError):
            arena.build("A", ["1280"])

    def test_refuses_unavailable_or_invalid_selection(self):
        for args in (dict(mobs=["missing"]), dict(mobs=[]), dict(mobs=["1281"], count=1),
                     dict(count=0), dict(count=10000), dict(seed=-1), dict(duration_ms=1)):
            with self.subTest(args=args), self.assertRaises(ValueError):
                arena.build("A", **args)
        with self.assertRaises(ValueError):
            arena.build("../A", ["1281"])

    def test_mod_inventory_and_rejections(self):
        # Use two surveyed locations and a synthetic matching class in all three
        # in-memory files. Never let a supplied class overwrite a stock site.
        a, b = arena.available()["1281"]
        roster, sites = plan.catalog()
        spawners = plan.read("../animal-audit/map-spawners.csv", "placement")
        path = "/Game/MadeInAbyss/Enemies/Fire/AI/BP_Fire.BP_Fire_C"
        root = Path("local-catalog").resolve()
        mobs = {"fire": dict(roster["1281"], mob="fire", class_path=path)}
        locations = {s["site"]: dict(sites[s["site"]], mob="fire") for s in (a, b)}
        audits = {s["placement"]: dict(spawners[s["placement"]], creature_classes=path) for s in (a, b)}
        files = {root/"roster.csv": mobs, root/"sites.csv": locations, root/"map-spawners.csv": audits}
        with patch.object(plan, "read", side_effect=lambda file, key: files[file]):
            case, = arena.build("A", [path], catalog_dir=root)
            self.assertEqual(case["mob"], "fire")
            self.assertEqual(case["secondary"]["class_path"], path)
            for changes in (dict(spawn_verified="0"), dict(approach_verified="0"), dict(map_key="0"),
                            dict(proof="placement"), dict(approach_yaw="nan"), dict(radius="1"),
                            dict(radius="9000"), dict(approach_x="99999"), dict(placement=a["placement"])):
                with self.subTest(changes=changes), patch.dict(locations[b["site"]], changes):
                    self.assertFalse(arena.available(root))
            for changes in (dict(creature_classes=a["class_path"]), dict(slots="2"), dict(qte="1"),
                            dict(invoke="1"), dict(battle="1"), dict(stop_random="1"),
                            dict(stock_class="BP_SpawnFromTable_C"),
                            dict(stock_class="BP_SpawnReinforce_C", parent="MIASpawnReinforce",
                                 refill_conditions="0", refill_num="1")):
                with self.subTest(changes=changes), patch.dict(audits[b["placement"]], changes):
                    self.assertFalse(arena.available(root))


if __name__ == "__main__":
    unittest.main()
