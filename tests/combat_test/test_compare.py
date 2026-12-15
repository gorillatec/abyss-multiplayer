"""Run with python -m unittest discover -s tests/combat_test -p test_compare.py."""

import json
import struct
import tempfile
import unittest
import zlib
from pathlib import Path

from compare import compare_case, compare_round


def image():
    def chunk(name, data):
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))

    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(b"\0\x30\x40\x50"))
        + chunk(b"IEND", b"")
    )


def write(path, obj):
    path.parent.mkdir(exist_ok=True, parents=True)
    path.write_text(json.dumps(obj), encoding="utf-8")


def log(path, rows):
    path.write_text("".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8")


def lines(path):
    return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]


class Compare(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        common = dict(
            mob="sample",
            name="Sample",
            stock_id=1280,
            scenario="host",
            group="solo",
            seed=1234,
            level=23,
            site="Spawn_Kame_A",
            duration_ms=1000,
            interval_ms=500,
        )
        self.cases = [dict(common, key="a", origin="host"), dict(common, key="b", origin="client", baseline_key="a")]
        write(self.root / "manifest.json", dict(cases=self.cases))
        for case in self.cases:
            write(self.root / case["key"] / "case.json", case)
            for role in ("baseline", "host", "client"):
                if role != "baseline" or case["key"] == "a":
                    self.run_fixture(case, role)
        self.case = self.root / "b"
        self.viewer = self.case / "client"
        self.frame = self.viewer / "snapshots" / "frame_000001.json"

    def run_fixture(self, case, role):
        path = self.root / case["key"] / role
        authority = "baseline" if role == "baseline" else "host"
        write(
            path / "result.json",
            dict(
                role=role,
                key=case["key"],
                status="completed",
                authority=authority,
                seed=case["seed"],
                frames_saved=3,
                frames_requested=3,
                duration_ms=1000,
            ),
        )
        actor = "sample_" + case["key"] + "_" + role
        link = dict(request_id=142, origin=case["origin"], t_ms=-20, role=role)
        events = []
        if role == "client":
            if case["origin"] == "client":
                events.append(dict(link, event="spawn_request"))
            events.append(dict(link, event="spawn_approved"))
        elif role == "host":
            if case["origin"] == "client":
                events.append(dict(link, event="request_received"))
            events.append(dict(link, event="spawn_authorized"))
        if role != "baseline":
            events.append(dict(role=role, event="network", t_ms=0, peers=1, host_authority=True, run_phase="active"))
        events.append(
            dict(
                t_ms=0,
                role=role,
                event="spawn_observed",
                index=0,
                actor_id=actor,
                position=[0, 0, 0],
                placement="Spawn_Kame_A",
            )
        )
        effect = dict(
            kind="projectile",
            type="BP_Ice",
            id=role + "-ice",
            source=actor,
            owner=actor,
            pos=[1, 2, 3],
            direction=[1, 0, 0],
            target="host",
            spawn_ms=10,
            role=role,
        )
        fx = [
            dict(effect, event="spawn", t_ms=10),
            dict(effect, event="sample", t_ms=500),
            dict(effect, event="hit", hit="host", t_ms=610),
            dict(effect, event="stop", reason="impact", t_ms=630, duration_ms=620),
        ]
        for i, event in enumerate(("aggro", "attack", "hit")):
            time = 500 * i
            frame = f"frame_{i:06d}"
            ent = dict(
                id=actor,
                net_id=None if role == "baseline" else 7,
                type="enemy",
                focus_index=0,
                stock_id=1280,
                position=[time / 10, 0, 0],
                rotation=[0, 0, 0],
                health=10,
                source="replica" if role == "client" else "native",
                target="host",
                statuses={},
                attack=1,
                ai_state="chase",
                hidden=False,
                collision=True,
            )
            events.append(dict(ent, role=role, t_ms=time, event=event, damage=5 if i == 2 else None))
            events.append(dict(ent, role=role, t_ms=time, event="motion"))
            events.append(dict(role=role, t_ms=time, event="capture", requested=True, frame=frame))
            write(
                path / "snapshots" / (frame + ".json"),
                dict(role=role, frame=frame, t_ms=time, event=event, entities=[ent], effects=[effect] if i == 1 else []),
            )
            (path / "frames").mkdir(exist_ok=True)
            (path / "frames" / (frame + ".png")).write_bytes(image())
        log(path / "events.jsonl", events)
        log(path / "effects.jsonl", fx)

    def compare(self):
        result = compare_case(self.case)
        self.details = lines(self.case / "mismatches.jsonl")
        return result["counts"]

    def alter(self, **fields):
        f = json.loads(self.frame.read_bytes())
        f["entities"][0].update(fields)
        write(self.frame, f)

    def test_equal_and_deterministic(self):
        index = compare_round(self.root)
        self.assertEqual(index["status_counts"], {"no_detected_difference": 2})
        self.assertEqual(index["counts"], {})
        original = (self.root / "index.json").read_bytes()
        compare_round(self.root)
        self.assertEqual(original, (self.root / "index.json").read_bytes())
        summary = json.loads((self.case / "summary.json").read_bytes())
        self.assertEqual(
            set(summary["metrics"]),
            {
                "baseline vs host",
                "baseline vs client",
                "host vs client",
                "host_origin_host vs host",
                "host_origin_client vs client",
            },
        )

    def test_world_never_treats_wire_as_visual_readback(self):
        self.alter(target=None, health=None, received_health=10, rotation=[0, 359, 0], ai_state=None)
        counts = self.compare()
        self.assertGreater(counts["gap"], 0)
        self.assertIn("target_unobserved", counts)
        self.assertIn("health_unobserved", counts)
        self.assertNotIn("rotation_deg", counts)

    def test_world_and_authority(self):
        self.alter(
            target="client", health=8, position=[962, 0, 0], statuses={"curse": True}, rotation=[0, 90, 0], attack=3
        )
        frames = self.viewer / "snapshots" / "frame_000002.json"
        f = json.loads(frames.read_bytes())
        f["entities"] *= 2
        write(frames, f)
        role_file = self.viewer / "result.json"
        result = json.loads(role_file.read_bytes())
        write(role_file, dict(result, authority="client"))
        counts = self.compare()
        for issue in (
            "target",
            "health",
            "position_drift_cm",
            "rotation_deg",
            "attack",
            "statuses",
            "duplicate_entity_id",
            "authority_invalid",
        ):
            self.assertIn(issue, counts)
        detail = next(d for d in self.details if d["issue"] == "target")
        self.assertEqual(detail["t_ms"], 500)
        self.assertTrue((self.root / detail["observed"]["image"]).is_file())

    def test_effects_and_cross_origin(self):
        path = self.case / "host" / "effects.jsonl"
        events = lines(path)
        events[0].update(pos=[180, 0, 0], direction=[0, 0, 1], t_ms=250, spawn_ms=250)
        events[2]["hit"] = "client"
        events[-1]["duration_ms"] = 900
        events += [dict(e, id="another") for e in events]
        events.append(dict(events[0], type="Spark", kind="particle", id="p"))
        log(path, events)
        counts = self.compare()
        for issue in (
            "duplicate_effect",
            "effect_one_sided",
            "effect_spawn_ms",
            "effect_spawn_drift_cm",
            "effect_direction_deg",
            "effect_hit",
            "effect_duration_ms",
        ):
            self.assertIn(issue, counts)
        self.assertTrue(any(d["comparison"] == "host_origin_host vs host" for d in self.details))

    def test_partial_and_corrupt_runs(self):
        self.frame.unlink()
        path = self.viewer / "frames" / "frame_000000.png"
        path.write_bytes(image()[:-6])
        (self.viewer / "effects.jsonl").unlink()
        (self.root / "a" / "baseline" / "result.json").unlink()
        counts = self.compare()
        for issue in (
            "snapshot_missing",
            "capture_missing_or_invalid",
            "effects_missing",
            "result_missing_or_invalid",
            "comparison_unavailable",
        ):
            self.assertIn(issue, counts)

    def test_damage_timing_and_request_id(self):
        path = self.viewer / "events.jsonl"
        events = lines(path)
        for e in events:
            if e["event"] == "spawn_request":
                e["request_id"] = 111
            if e["event"] == "hit":
                e["damage"] = 0
            if e["event"] == "attack":
                e["t_ms"] += 201
        log(path, events)
        counts = self.compare()
        for issue in ("spawn_request_id_mismatch", "damage", "attack_timing_ms", "event_capture_missing"):
            self.assertIn(issue, counts)

    def test_manifest_traversal(self):
        write(self.root / "manifest.json", dict(cases=[dict(self.cases[0], key="../other")]))
        with self.assertRaises(ValueError):
            compare_round(self.root)

    def test_materials_gauges_and_motion_include_matching_evidence(self):
        for path in self.case.glob("*/snapshots/frame_000001.json"):
            snap = json.loads(path.read_bytes())
            row = snap["entities"][0]
            row.update(
                materials=["A", "B"],
                textures=["0:mask:C", "1:base:D"],
                gauge_present=True,
                gauge_visible=True,
                gauge_eligible=True,
                rendered=True,
                montage="steady",
                clip="run",
                clip_seconds=0.25,
            )
            write(path, snap)
        self.alter(textures=["1:base:D", "0:mask:C"])
        first = compare_case(self.case)
        info = first["metrics"]["host vs client"]["readings"]["active/focus:0"]["checks"]
        self.assertEqual(info["textures"]["matched"], 1)
        self.assertEqual(info["materials"]["matched"], 1)
        self.assertEqual(info["gauge_visible"]["matched"], 1)
        self.alter(
            materials=["B", "A"],
            textures=["1:base:Y"],
            gauge_present=False,
            gauge_visible=False,
            gauge_eligible=False,
            rendered=False,
            montage="hit",
            clip="idle",
            clip_seconds=0.73,
        )
        counts = self.compare()
        for field in (
            "materials",
            "textures",
            "gauge_present",
            "gauge_visible",
            "gauge_eligible",
            "rendered",
            "montage",
            "clip",
            "clip_seconds",
        ):
            self.assertIn(field, counts)
        self.alter(textures=None)
        self.assertIn("textures_unobserved", self.compare())

    def test_postcombat_death_support_and_effects(self):
        for role in ("host", "client"):
            directory = self.case / role
            path = directory / "events.jsonl"
            events = lines(path)
            actor = next(r["actor_id"] for r in events if r["event"] == "spawn_observed")
            marker = dict(role=role, run_phase="postcombat")
            events.append(dict(marker, event="platform_attempt", attempted=True, actor_id=actor, t_ms=1080))
            for delta in (40, 170, 320):
                events.append(
                    dict(
                        marker,
                        event="motion",
                        id="pawn",
                        type="player",
                        team=role,
                        source="native",
                        grounded=True,
                        walkable=True,
                        movement_base="floor",
                        floor_component="floor",
                        standing_on=actor if role == "host" else "other",
                        t_ms=1080 + delta,
                    )
                )
            death = "Die_A" if role == "host" else "Die_B"
            events.append(
                dict(
                    marker,
                    event="death_test" if role == "host" else "death_observation",
                    actor_id=actor,
                    t_ms=1600,
                    hp_before=10,
                    hp_after=0,
                    applied=True,
                )
            )
            events.append(dict(marker, event="motion", focus_index=0, id=actor, death_clip=death, t_ms=1700))
            events.append(dict(marker, event="death", focus_index=0, id=actor, death_clip=death, t_ms=1700))
            log(path, events)
            frame = "frame_000003"
            row = dict(id=actor, type="enemy", focus_index=0, health=0, clip=death, death_clip=death)
            write(
                directory / "snapshots" / (frame + ".json"),
                dict(marker, t_ms=1700, frame=frame, entities=[row], effects=[]),
            )
            (directory / "frames" / (frame + ".png")).write_bytes(image())
            result = directory / "result.json"
            write(result, dict(json.loads(result.read_bytes()), frames_requested=4, frames_saved=4))
            if role == "host":
                fx = directory / "effects.jsonl"
                log(fx, lines(fx) + [dict(marker, event="dispatch", id="death", kind="audio", type="Cry", t_ms=1700)])
        counts = self.compare()
        for key in ("platform_supported", "death_clip", "death_clips", "effect_one_sided"):
            self.assertIn(key, counts)
        meta = json.loads((self.case / "summary.json").read_bytes())
        self.assertTrue(meta["evidence"]["host"]["postcombat"]["supported"])
        self.assertFalse(meta["evidence"]["client"]["postcombat"]["supported"])
        self.assertTrue(any(d["issue"] == "death_clip" and d["run_phase"] == "postcombat" for d in self.details))

    def test_archived_pair_can_be_recompared(self):
        import archive

        summary = compare_round(self.root)
        for case in self.cases:
            archive.pack(self.root / case["key"])
        self.assertFalse(self.frame.exists())
        self.assertEqual(compare_round(self.root), summary)
        self.assertTrue(self.frame.is_file())

    def test_gauge_text_binding_and_widget_visibility(self):
        for p in self.case.glob("*/snapshots/frame_000001.json"):
            snap = json.loads(p.read_bytes())
            is_host = p.parent.parent.name == "host"
            snap["entities"][0].update(
                gauge_text="Mountain-spinner",
                gauge_widget="HUD.Gauge_C_134" if is_host else "Test.Gauge_C_34",
                gauge_binding="component" if is_host else "initialize_parameters",
                gauge_viewport=True,
                gauge_root_visibility=0,
                gauge_panel_visibility=3,
                gauge_slot_visibility=4,
                gauge_text_visibility=3,
                gauge_alpha=0.016 if is_host else 0.02,
                gauge_root_alpha=1.0,
            )
            write(p, snap)
        meta = compare_case(self.case)
        active = meta["metrics"]["host vs client"]["readings"]["active/focus:0"]
        for key in ("gauge_text", "gauge_alpha", "gauge_widget", "gauge_binding"):
            self.assertEqual(active["checks"][key]["matched"], 1)
        self.assertEqual(active["gauge_sources"]["right"], {"initialize_parameters": 1})
        self.alter(
            gauge_widget="Guest.Different_C_1",
            gauge_binding="absent",
            gauge_text="",
            gauge_viewport=False,
            gauge_root_visibility=1,
            gauge_panel_visibility=2,
            gauge_slot_visibility=1,
            gauge_text_visibility=2,
            gauge_alpha=0.009,
            gauge_root_alpha=0.12,
        )
        self.compare()
        codes = {row["issue"] for row in self.details if row["comparison"] == "host vs client"}
        for key in (
            "gauge_text",
            "gauge_widget",
            "gauge_binding",
            "gauge_viewport",
            "gauge_root_visibility",
            "gauge_slot_visibility",
            "gauge_panel_visibility",
            "gauge_text_visibility",
            "gauge_root_alpha",
            "gauge_alpha",
        ):
            self.assertIn(key, codes)
        self.alter(gauge_binding="unresolved", gauge_text=None)
        self.assertIn("gauge_binding_unobserved", self.compare())

    def test_telemetry_requires_snapshots_but_never_passes_visuals(self):
        for case in self.cases:
            case["evidence"] = "telemetry"
            write(self.root / case["key"] / "case.json", case)
        write(self.root / "manifest.json", dict(cases=self.cases))
        for image_path in self.root.glob("*/*/frames/*.png"):
            image_path.unlink()
        self.alter(health=2)
        counts = self.compare()
        self.assertIn("visuals_unmeasured", counts)
        self.assertNotIn("capture_count", counts)
        self.assertNotIn("capture_missing_or_invalid", counts)
        self.assertIn("health", counts)
        self.frame.unlink()
        counts = self.compare()
        self.assertIn("event_capture_missing", counts)
        self.assertIn("snapshot_missing", counts)

    def test_resume_keeps_unrun_and_blocked_cases_in_denominator(self):
        planned = dict(self.cases[0], key="future")
        blocked = dict(self.cases[1], key="blocked", blocked="no stock approach")
        write(self.root / "manifest.json", dict(cases=[*self.cases, planned, blocked]))
        write(self.root / "future" / "case.json", planned)
        result = compare_round(self.root)
        self.assertEqual(result["planned"], 4)
        self.assertEqual(result["status_counts"]["unrun"], 1)
        self.assertEqual(result["status_counts"]["blocked"], 1)

    def test_live_ai_separate_from_pre_roll(self):
        role_file = self.viewer / "result.json"
        result = json.loads(role_file.read_bytes())
        write(role_file, dict(result, start_clock_ms=100))
        self.alter(source="native", tick=True, controller="brain")
        f = json.loads(self.frame.read_bytes())
        write(self.frame, dict(f, clock_ms=90))
        self.assertNotIn("authority_client_ai_candidate", self.compare())
        write(self.frame, dict(f, clock_ms=600))
        self.assertIn("authority_client_ai_candidate", self.compare())
