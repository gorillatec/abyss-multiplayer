import json
import tempfile
import unittest
from pathlib import Path

from arena_media import report


class ArenaMediaTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.events, self.fx = {}, {}
        for role in ("host", "client"):
            (self.root / role).mkdir()
            self.events[role] = [dict(event="case", t_ms=0, key="case1", plan_sha256="same"),
                                 dict(event="start", t_ms=0, scheduled_ms=5000),
                                 dict(event="end", t_ms=1000)]
            self.fx[role] = [dict(event="coverage", t_ms=1040, active_scans=11, scope="world",
                                  first_active_ms=0, last_active_ms=980, max_active_gap_ms=100,
                                  overflow=0, dropped=0, audio_unknown=0, particle_unknown=0)]
        self.enemy(0)

    def enemy(self, i):
        for role in self.events:
            actor = f"{role}-mob-{i}"
            self.events[role].append(dict(event="spawn_link", t_ms=0, actor_id=actor, index=i, enemy_id=6+i))
            for t in range(0, 1000, 100):
                self.events[role].append(dict(event="motion", t_ms=t, focus_index=i, net_id=6+i,
                    id=actor, team="enemy", source="native" if role == "host" else "replica",
                    actor_bound=True, anim_bound=True, anim_instance=actor+"-anim", anim_playing=True,
                    sequence_path="/Game/Attack", sequence_seconds=t/1000, rendered=True))

    def emit(self, role, kind="audio", t=200, uid="fx1", focus=0, **fields):
        r = dict(event="spawn", t_ms=t, focus_index=focus, id=uid, component=role+"-"+uid, type="/Game/Same",
                 source=f"{role}-mob-{focus}", source_basis="attachment", basis="world_scan",
                 kind=kind, playing=kind == "audio", active=True)
        self.fx[role].append({**r, **fields})

    def read(self):
        for file, sides in (("events", self.events), ("effects", self.fx)):
            for role, rows in sides.items():
                path = self.root / role / (file+".jsonl")
                path.write_text("\n".join(json.dumps({"role": role, "run_phase": "active", **r})
                                          for r in sorted(rows, key=lambda r: r["t_ms"])), encoding="utf-8")
        return report(self.root)

    def test_exact_enemy_and_direct_audio_only(self):
        self.enemy(1)
        self.emit("host", focus=0)
        self.emit("client", focus=1)
        self.emit("client", event="dispatch", basis="dispatch_only")
        self.emit("client", uid="fx2", playing=False)
        result = self.read()["focus"]
        for key in ("0", "1"):
            self.assertEqual(result[key]["audio"]["similarity_10"]["events"], 0)
            self.assertEqual(result[key]["audio"]["matched"], 0)
        self.assertEqual(result["0"]["audio"]["missing"], 1)
        self.assertEqual(result["1"]["audio"]["extra"], 1)
        self.assertIsNone(result["1"]["particle"]["similarity_10"]["count"])

    def test_same_bank_different_cues(self):
        self.emit("host", audio_int_params=[["Cue", 5]])
        self.emit("client", audio_int_params=[["Cue", 6]])
        audio = self.read()["focus"]["0"]["audio"]
        self.assertEqual(audio["matched"], 0)
        self.assertEqual(audio["similarity_10"]["events"], 0)

    def test_bank_switch_unknown_on_other_side(self):
        self.emit("host", audio_int_params=[["Cue", 5]])
        self.emit("client")
        audio = self.read()["focus"]["0"]["audio"]
        self.assertIsNone(audio["similarity_10"]["events"])
        self.assertIsNone(audio["missing"])

    def test_repeated_samples_and_one_to_one_duplicates(self):
        self.emit("host")
        self.emit("host", event="sample", t=300)
        self.emit("client", t=500, uid="new")
        self.emit("client", t=510, uid="duplicate")
        audio = self.read()["focus"]["0"]["audio"]
        self.assertEqual((audio["host"], audio["client"], audio["matched"]), (1, 2, 1))
        self.assertEqual(audio["late"], 1)
        self.assertEqual(audio["max_drift_ms"], 300)
        self.assertEqual(audio["duplicate_candidates"], [0, 1])
        self.assertEqual(audio["similarity_10"]["timing"], 5)
        self.assertEqual(audio["similarity_10"]["count"], 5)

    def test_particle_emission_render_and_lifetime_are_independent(self):
        for role in self.fx:
            self.emit(role, "particle", particle_count=0, rendered=False)
            self.emit(role, "particle", t=300, event="sample", particle_count=4, rendered=role=="host")
            self.emit(role, "particle", t=600, event="stop", duration_ms=400)
        particle = self.read()["focus"]["0"]["particle"]
        self.assertEqual(particle["emitting"], [1, 1])
        self.assertEqual(particle["rendered"], [1, 0])
        self.assertEqual(particle["similarity_10"]["rendered"], 0)
        self.assertEqual(particle["similarity_10"]["duration"], 10)
        self.assertEqual(particle["similarity_10"]["events"], 10)

    def test_unobserved_audio_does_not_erase_particle_or_animation(self):
        self.fx["client"][0]["audio_unknown"] = 1
        self.emit("host")
        for side in self.fx:
            self.emit(side, "particle", active=True)
        value = self.read()["focus"]["0"]
        self.assertIsNone(value["audio"]["client"])
        self.assertIsNone(value["audio"]["missing"])
        self.assertIsNone(value["audio"]["similarity_10"]["events"])
        self.assertEqual(value["particle"]["similarity_10"]["events"], 10)
        self.assertEqual(value["animation"]["similarity_10"]["phase"], 10)

    def test_direct_sequence_time_not_montage_or_wire_clip(self):
        for r in self.events["client"]:
            if r["event"] == "motion":
                r.update(anim_playing=False, clip_seconds=90, sequence_seconds=r["sequence_seconds"]+.3)
        value = self.read()["focus"]["0"]["animation"]
        self.assertEqual(value["similarity_10"]["phase"], 5)
        self.assertEqual(value["playing"], [1, 0])
        self.assertEqual(value["advancing"], [1, 1])
        for r in self.events["client"]:
            if r["event"] == "motion":
                r.update(sequence_path=None, wire_clip="/Game/Attack", anim_playing=False)
        value = self.read()["focus"]["0"]["animation"]
        self.assertEqual(value["similarity_10"]["events"], 0)
        self.assertIsNone(value["similarity_10"]["phase"])

    def test_no_cross_actor_or_mismatched_bindings(self):
        self.enemy(1)
        self.events["client"][4]["net_id"] = 88
        result = self.read()
        self.assertNotIn("0", result["focus"])
        self.assertEqual(result["focus"]["1"]["net_id"], 7)
        self.events["client"][0]["key"] = "different"
        self.assertFalse(self.read()["focus"])

    def test_wrong_asset_and_postcombat(self):
        self.emit("host", type="/A/Cue")
        self.emit("client", type="/B/Cue")
        self.emit("client", uid="extra", type="/A/Cue", run_phase="postcombat")
        audio = self.read()["focus"]["0"]["audio"]
        self.assertEqual(audio["similarity_10"]["count"], 10)
        self.assertEqual(audio["similarity_10"]["events"], 0)
        self.assertIsNone(audio["similarity_10"]["timing"])

    def test_gaps_prevent_false_absence(self):
        self.emit("host","particle")
        self.fx["client"][0]["max_active_gap_ms"] = 420
        value = self.read()["focus"]["0"]
        self.assertIsNone(value["particle"]["missing"])
        self.assertEqual(value["animation"]["similarity_10"]["events"], 10)

    def test_warmup_component_is_observed_once_without_onset_or_lifetime(self):
        for side in self.fx:
            self.emit(side, event="present", run_phase="setup", t=0)
            self.emit(side, event="sample", t=150)
            self.emit(side, event="sample", t=500)
            self.emit(side, event="stop", t=650, duration_ms=650)
        audio = self.read()["focus"]["0"]["audio"]
        self.assertEqual(audio["matched"], 1)
        self.assertIsNone(audio["similarity_10"]["timing"])
        self.assertIsNone(audio["similarity_10"]["duration"])

    def test_frozen_sequence_selection_and_unknown_emission(self):
        for row in self.events["client"]:
            if row["event"] == "motion":
                row.update(anim_playing=False, sequence_seconds=.5)
        for side in self.fx:
            self.emit(side, "particle", particle_count=None, rendered=None)
        result = self.read()["focus"]["0"]
        self.assertEqual(result["animation"]["similarity_10"]["events"], 0)
        self.assertEqual(result["particle"]["similarity_10"]["events"], 10)
        self.assertIsNone(result["particle"]["similarity_10"]["emitting"])

    def test_detached_ownerless_effect_never_inherits_nearest_enemy(self):
        self.emit("host", "particle", source=None, source_basis=None)
        result = self.read()
        self.assertEqual(result["unattributed"][0]["particle"], 1)
        self.assertIsNone(result["focus"]["0"]["particle"]["similarity_10"]["events"])

    def test_guest_supporter_loan_uses_host_brain_and_guest_display(self):
        for side in self.events:
            self.events[side].append(dict(event="motion", t_ms=50, id=side+"-ally", team="client_companion",
                source="native" if side=="host" else "replica", type="companion", stock_id=9,
                hidden=False, mesh_visible=True))
            self.emit(side, source=side+"-ally", focus=None)
        self.events["client"].append(dict(self.events["client"][-1], id="original", source="native", hidden=True))
        self.assertEqual(self.read()["participants"]["client_companion"]["audio"]["matched"], 1)
        self.events["host"][-1]["stock_id"] = 3
        self.assertNotIn("client_companion", self.read()["participants"])

    def test_participants_are_unique_role_pairs_only(self):
        for side in self.events:
            self.events[side].append(dict(event="motion", t_ms=50, id=side+"-player", team="client",
                source="replica" if side=="host" else "native", type="player", hidden=False, mesh_visible=True))
            self.emit(side, source=side+"-player", focus=None)
        result = self.read()
        self.assertEqual(result["participants"]["client"]["audio"]["matched"], 1)
        self.events["host"].append(dict(self.events["host"][-1], id="replacement"))
        self.assertNotIn("client", self.read()["participants"])


if __name__ == "__main__":
    unittest.main()
