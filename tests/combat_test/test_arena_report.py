import json
import tempfile
import unittest
from pathlib import Path

from arena_report import report, similarity


class ArenaReportTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for side in ("host", "client"):
            (self.root / side).mkdir()

    def add(self, event, t, role="host", phase="active", **fields):
        self.rows[role].append(dict(event=event, role=role, t_ms=t, run_phase=phase, **fields))

    def setup_arena(self, shared=False, party=False):
        scenario = "arena_party" if party else "arena"
        group = "solo" if shared else "mixed"
        key = f"stub_{scenario}_{group}_host"
        (self.root / "case.json").write_text(json.dumps(dict(key=key, scenario=scenario, group=group)))
        count = 1 if shared else 2
        self.rows = {"host": [], "client": []}
        for side in self.rows:
            self.add("case", 0, side, "setup", key=key)
            self.add("start", 0, side, scheduled_ms=500)
            self.add("arena_census", 1, side, selected=count if side == "host" else 0, unrelated=0)
            self.add("end", 5000, side, "postcombat")
            for i in range(count):
                actor = f"mob{i}" if side == "host" else f"view{i}"
                self.add("spawn_link", 0, side, index=i, enemy_id=5+i, actor_id=actor)
                self.add("motion", 0, side, id=actor, team="enemy", focus_index=i, net_id=5+i, target="none")
            self.add("motion", 0, id=side, team=side, source="native" if side == "host" else "proxy")
            if party:
                self.add("motion", 0, id=side+"_companion", team=side+"_companion", source="native")

    def read(self):
        for side, rows in self.rows.items():
            lines = [json.dumps(r) for r in sorted(rows, key=lambda r: r["t_ms"])]
            (self.root / side / "events.jsonl").write_text("\n".join(lines), encoding="utf-8")
        return report(self.root)

    def test_physiology_is_neither_an_attack_nor_a_crossed_fight(self):
        self.setup_arena()
        self.add("native_response", 230, id="host", team="host", method="BP_OnPostTakeDamage",
                 damage_type="/Script/MadeInAbyss.MIADamageType_Physiology")
        self.add("damage_callback", 230, id="host", team="host", victim_id="host",
                 victim="host", causer="host", method="BP_OnPostTakeDamage", damage=6.88)
        self.add("hit", 240, id="host", team="host", victim_id="host", before=688, after=681.12)
        result=self.read()
        self.assertFalse(result["contaminated"])
        self.assertFalse(result["host"]["checks"]["enemy_damaged_player"])
        self.assertIn("host.physiology",result["flags"])

    def test_effect_already_present_at_start_invalidates_comparison(self):
        self.setup_arena()
        self.add("motion",0,id="host",type="player",team="host",source="native",statuses={"mask":2})
        result=self.read()
        self.assertTrue(result["contaminated"])
        self.assertIn("host.condition_at_start",result["flags"])

    def test_two_confirmed_losses_in_one_hp_sample(self):
        self.setup_arena(shared=True)
        for i, side in enumerate(("host","client")):
            self.add("melee_witness",500+i*10,id="mob0",team="enemy",focus_index=0,
                     attacker_id=side,method="ReceiveAnyDamage",received=1)
        self.add("hit",560,id="mob0",team="enemy",focus_index=0,victim_id="mob0",before=800,after=798)
        result=self.read()
        for side in ("host","client"):
            self.assertTrue(result[side]["checks"]["player_damaged_enemy"])
            self.assertEqual(result[side]["metrics"]["player_enemy_damage"],1)
        self.rows["host"][-1]["after"]=799
        self.assertIsNone(self.read()["client"]["checks"]["player_damaged_enemy"])

    def attack(self, i, t, target, damage=10):
        mob = f"mob{i}"
        args = dict(id=mob, focus_index=i, team="enemy", target=target, target_id=target)
        self.add("aggro", t, **args)
        self.add("motion", t+80, **args)
        self.add("ai", t+100, id=mob, team="enemy", method="ReceiveExecuteAI", ai_state="BTTask_PlayAttackMontages_C")
        self.add("attack", t+110, clip="Strike_Start", **args)
        self.add("contact", t+150, id=mob, victim=target, victim_id=target, method="EventSendDamage")
        self.add("damage_callback", t+155, id=target, victim_id=target, victim=target, causer=mob, damage=damage)
        if target == "client":
            self.add("damage_applied", t+200, "client", serial=t, net_id=5+i, applied=True, before=90,
                     after=90-damage, amount=damage)
        else:
            self.add("hit", t+190, id=target, victim_id=target, victim=target, before=90, after=90-damage)

    def test_distinct_attacks_durations_and_similarity(self):
        self.setup_arena()
        self.attack(0, 100, "host")
        self.attack(0, 2100, "host")
        self.attack(1, 400, "client")
        result = self.read()
        self.assertEqual(result["flags"], [])
        self.assertTrue(result["complete"])
        self.assertTrue(result["host"]["checks"]["enemy_attacked_player_more_than_once"])
        self.assertFalse(result["client"]["checks"]["enemy_attacked_player_more_than_once"])
        self.assertTrue(result["client"]["checks"]["enemy_damaged_player"])
        self.assertEqual(result["host"]["metrics"]["enemy_player_target_duration_ms"], 220)
        self.assertEqual(result["host"]["metrics"]["enemy_player_median_interval_ms"], 2000)
        scores = result["similarity_10"]
        self.assertEqual(scores["enemy_player_attack_count"], 5)
        self.assertEqual(scores["enemy_player_first_target_ms"], 5)
        self.assertIsNone(scores["enemy_player_median_interval_ms"])

    def test_shared_target_switch_and_distinct_player_contacts(self):
        self.setup_arena(shared=True)
        self.attack(0, 100, "host")
        self.attack(0, 900, "client")
        for side, target_id, t in (("host", "mob0", 1400), ("client", "view0", 2100)):
            self.add("attack_input", t, side, pressed=True, handled=True, focus_index=0, target_id=target_id)
            self.add("melee_witness", t+100, id="mob0", method="ReceiveAnyDamage", attacker_id=side, received=5)
            self.add("hit", t+130, id="mob0", victim_id="mob0", before=50, after=45)
        result = self.read()
        self.assertFalse(result["contaminated"])
        self.assertTrue(result["complete"])
        for side in self.rows:
            checks = result[side]["checks"]
            self.assertTrue(checks["enemy_targeted_player"])
            self.assertTrue(checks["enemy_damaged_player"])
            self.assertTrue(checks["player_attempted_hit"])
            self.assertTrue(checks["player_damaged_enemy"])
            self.assertEqual(result[side]["metrics"]["enemy_player_attack_count"], 1)
            self.assertEqual(result[side]["metrics"]["player_enemy_damage"], 5)

    def test_companion_directions_and_weapon_owner(self):
        self.setup_arena(party=True)
        self.attack(1, 500, "client_companion")
        self.add("motion", 900, id="client_companion", target="enemy", target_id="mob1")
        self.add("melee_witness", 950, id="mob1", method="ReceiveAnyDamage", owner="pick", received=7)
        self.add("melee_witness", 950, id="mob1", method="BP_OnHit", owner="client_companion", causer="pick")
        self.add("hit", 1010, id="mob1", victim_id="mob1", before=100, after=93)
        result = self.read()
        checks = result["client"]["checks"]
        self.assertFalse(result["contaminated"])
        self.assertTrue(checks["enemy_damaged_companion"])
        self.assertTrue(checks["companion_attacked_enemy"])
        self.assertTrue(checks["companion_damaged_enemy"])
        self.assertFalse(checks["player_damaged_enemy"])
        self.assertFalse(checks["enemy_attacked_player"])

    def test_duplicate_callbacks_and_clip_phases(self):
        self.setup_arena()
        self.attack(1, 100, "client")
        self.add("damage_applied", 350, "client", serial=100, net_id=6, applied=True, before=90, after=80, amount=10)
        for t, clip in ((680, "Strike_Loop"), (1260, "Strike_End")):
            self.add("attack", t, id="mob1", target_id="client", target="client", clip=clip)
            self.add("damage_callback", t, id="client", victim_id="client", causer="mob1", damage=10)
        metrics = self.read()["client"]["metrics"]
        self.assertEqual(metrics["enemy_player_attack_count"], 1)
        self.assertEqual(metrics["enemy_player_hit_count"], 1)
        self.assertEqual(metrics["enemy_player_damage"], 10)

    def test_no_credit_for_clips_receipt_alone_or_postcombat(self):
        self.setup_arena()
        self.add("attack", 100, id="mob0", target="host", target_id="host", clip="Attack")
        self.add("attack_input", 120, pressed=True, handled=False, focus_index=0, target_id="mob0")
        self.add("damage_applied", 200, "client", serial=1, net_id=6, applied=True, before=90, after=80, amount=10)
        self.add("contact", 4900, phase="postcombat", id="mob0", victim_id="host")
        self.add("hit", 4910, phase="postcombat", id="host", victim_id="host", before=100, after=90)
        result = self.read()
        self.assertTrue(result["host"]["checks"]["enemy_targeted_player"])
        self.assertFalse(result["host"]["checks"]["enemy_attacked_player"])
        self.assertFalse(result["host"]["checks"]["player_attempted_hit"])
        self.assertIsNone(result["client"]["checks"]["enemy_damaged_player"])
        self.assertIn("client.unmatched_receipt", result["flags"])
        self.assertTrue(all(n is None for n in result["similarity_10"].values()))

    def test_ambiguous_damage_is_unknown(self):
        self.setup_arena(shared=True)
        for side in self.rows:
            self.add("damage_callback", 140, id="mob0", victim_id="mob0", causer=side, damage=3)
        self.add("hit", 180, id="mob0", victim_id="mob0", before=100, after=97)
        result = self.read()
        self.assertIn("enemy0.unattributed_hp_loss", result["flags"])
        for side in self.rows:
            self.assertIsNone(result[side]["checks"]["player_damaged_enemy"])
            self.assertIsNone(result[side]["metrics"]["player_enemy_hit_count"])

    def test_wrong_lane_and_stray_enemy_keep_observed_scores_flagged(self):
        self.setup_arena()
        self.attack(0, 100, "host")
        self.attack(1, 200, "client")
        self.add("aggro", 900, id="mob0", target="client", target_id="client")
        self.add("arena_census", 1100, selected=2, unrelated=1)
        result = self.read()
        self.assertTrue(result["contaminated"])
        self.assertIn("host.unrelated_enemies", result["flags"])
        self.assertIn("enemy0->client", result["flags"])
        self.assertEqual(result["similarity_10"]["enemy_player_first_attack_ms"],10)
        self.assertTrue(result["partial"])
        self.assertIsNone(result["similarity_10"]["enemy_player_median_interval_ms"])

    def test_incomplete_pair_keeps_observed_fields_only(self):
        self.setup_arena(party=True)
        self.attack(0, 100, "host")
        self.attack(1, 400, "client")
        self.add("incomplete", 1000, "client")
        self.rows["client"]=[r for r in self.rows["client"] if r["event"]!="end"]
        result=self.read()
        self.assertFalse(result["complete"])
        self.assertTrue(result["partial"])
        self.assertEqual(result["similarity_10"]["enemy_player_first_attack_ms"],5)
        self.assertEqual(result["similarity_10"]["enemy_player_attack_count"],10)
        self.assertIsNone(result["similarity_10"]["companion_enemy_first_hit_ms"])

    def test_poison_warning_preserves_attack_measurements(self):
        self.setup_arena()
        self.add("motion",0,id="host",type="player",team="host",source="native",statuses={"mask":2})
        self.attack(0,100,"host")
        self.attack(1,100,"client")
        result=self.read()
        self.assertTrue(result["contaminated"])
        self.assertEqual(result["similarity_10"]["enemy_player_attack_count"],10)
        self.assertIsNone(result["similarity_10"]["enemy_player_median_interval_ms"])

    def test_input_requires_process_local_link_and_guest_request_is_only_attempt(self):
        self.setup_arena(shared=True)
        self.add("attack_input", 100, pressed=True, handled=True)
        self.add("guest_attack_request", 180, "client", accepted=True, net_id=5)
        result = self.read()
        self.assertIn("host.missing_input_target", result["flags"])
        self.assertIsNone(result["host"]["checks"]["player_attempted_hit"])
        self.assertTrue(result["client"]["checks"]["player_attempted_hit"])
        self.assertFalse(result["client"]["checks"]["player_damaged_enemy"])
        self.add("attack_input", 210, "client", pressed=True, handled=True, focus_index=0, target_id="mob0")
        self.assertTrue(self.read()["contaminated"])

    def test_client_clip_and_proxy_hp_do_not_prove_applied_guest_damage(self):
        self.setup_arena()
        self.add("attack", 100, "client", id="view1", target_id="client", target="client")
        self.add("damage_callback", 210, id="client", victim_id="client", causer="mob1", damage=10)
        self.add("hit", 220, id="client", victim_id="client", before=100, after=90)
        self.add("damage_applied", 300, "client", "postcombat", serial=1, net_id=6, applied=True, before=100, after=90, amount=10)
        checks = self.read()["client"]["checks"]
        self.assertFalse(checks["enemy_targeted_player"])
        self.assertTrue(checks["enemy_attacked_player"])
        self.assertFalse(checks["enemy_damaged_player"])

    def test_source_identity_mismatch_and_no_motion(self):
        self.setup_arena()
        self.add("motion", 100, "client", id="view1", team="enemy", focus_index=1, net_id=5)
        self.assertFalse(self.read()["complete"])
        self.setup_arena(party=True)
        self.rows["host"] = [r for r in self.rows["host"] if r.get("id") != "client_companion"]
        result = self.read()
        self.assertIn("client_companion.not_observed", result["flags"])
        self.assertIsNone(result["client"]["checks"]["companion_attacked_enemy"])
        self.assertIsNone(result["similarity_10"]["enemy_companion_attack_count"])

    def test_guest_companion_targeting_parked_local_enemy(self):
        self.setup_arena(shared=True, party=True)
        self.add("aggro", 180, "client", id="guest_ally", team="client_companion", source="native",
                 target="enemy", target_id="parked_native")
        result = self.read()
        self.assertTrue(result["contaminated"])
        self.assertIn("client_companion->unlinked_client_enemy", result["flags"])
        self.assertIsNone(result["client"]["checks"]["companion_targeted_enemy"])

    def test_missing_evidence_and_authority_loss(self):
        self.setup_arena()
        self.add("host_authority_violation", 10)
        self.rows["client"].clear()
        result = self.read()
        self.assertFalse(result["complete"])
        self.assertIsNone(result["host"]["checks"]["enemy_targeted_player"])
        self.assertTrue(all(n is None for n in result["similarity_10"].values()))

    def test_pvp_is_an_invalid_combat_environment(self):
        self.setup_arena()
        self.attack(0, 100, "host")
        self.attack(1, 100, "client")
        self.add("network", 200, "client", pvp_enabled=False, pvp_rule=0)
        self.assertTrue(self.read()["complete"])
        self.add("network", 300, "client", pvp_enabled=True, pvp_rule=1)
        invalid=self.read()
        self.assertIn("client.pvp_enabled",invalid["flags"])
        self.assertFalse(invalid["complete"])
        self.assertTrue(all(v is None for v in invalid["similarity_10"].values()))

    def test_companion_spectators_have_no_attack_grades(self):
        self.setup_arena(party=True)
        case=self.root / "case.json"
        data=json.loads(case.read_text(encoding="utf-8"))
        data["spectators"]=True
        case.write_text(json.dumps(data),encoding="utf-8")
        self.add("network", 200, "client", pvp_enabled=False, pvp_rule=0)
        self.add("network", 300, "host", pvp_enabled=False, pvp_rule=0)
        result=self.read()
        self.assertFalse(result["pvp_enabled"])
        self.assertNotIn("player_attempted_hit",result["host"]["checks"])
        self.assertIn("companion_damaged_enemy",result["client"]["checks"])
        self.assertNotIn("player_enemy_damage",result["similarity_10"])
        self.add("companion_target_violation", 600)
        self.assertTrue(self.read()["contaminated"])

    def spectator(self, shared=False, acquired=True):
        self.setup_arena(shared=shared, party=True)
        path = self.root / "case.json"
        case = json.loads(path.read_text())
        case.update(spectators=True, mode="join-companion" if shared else "companion")
        path.write_text(json.dumps(case))
        self.add("companion_guard", 0, phase="setup", verified=True, host_player="host",
                 guest_proxy="client", host_ally="host_companion", guest_ally="client_companion")
        self.add("spectator_mode", 0, phase="setup", mode="smoke", both_confirmed=True)
        for i, side in enumerate(self.rows):
            self.add("network", 100, side, pvp_enabled=False, pvp_rule=0)
            self.add("companion_guard_release", 5000, side, "postcombat", tags_restored=True, returned=True)
            j = 0 if shared else i
            ally = side + "_companion"
            link = dict(focus_index=j, actor_id=f"mob{j}", enemy_id=5+j)
            self.add("companion_exposure", 0, **link, ally=ally, ally_id=ally, release=True,
                     exposed=True, inside=True, unobstructed=True, distance_cm=100, reach_cm=500)
            self.add("companion_target", 150+i*50, **link, ally=acquired,
                     target_id=ally if acquired else "", retreat=False)
            if not shared or not i:
                self.add("companion_outcome", 5000, phase="postcombat", **link, acquired=acquired,
                         samples=18, outcome="companion_acquired" if acquired else "no_target_observed",
                         fled=False, exposure_verified=True, exposure_ms=810)

    def test_bound_spectator_acquisition_uses_native_readback_even_between_motion_samples(self):
        for shared in (False, True):
            self.spectator(shared=shared)
            result = self.read()
            self.assertTrue(result["complete"], result["flags"])
            self.assertFalse(result["contaminated"])
            for side in self.rows:
                self.assertTrue(result[side]["checks"]["enemy_targeted_companion"])
            self.assertEqual(result["similarity_10"]["enemy_companion_first_target_ms"], 10)

    def test_spectators_require_guard_both_mode_confirmations_and_both_releases(self):
        for event, field, side in [("companion_guard", "verified", "host"),
                                   ("companion_guard", "host_ally", "host"),
                                   ("spectator_mode", "both_confirmed", "host"),
                                   ("spectator_mode", "mode", "host"),
                                   ("companion_guard_release", "returned", "client"),
                                   ("companion_guard_release", "tags_restored", "host")]:
            with self.subTest(event=event, field=field, side=side):
                self.spectator()
                next(r for r in self.rows[side] if r["event"] == event)[field] = False
                result = self.read()
                self.assertFalse(result["complete"])
                self.assertTrue(all(x is None for x in result["similarity_10"].values()))

    def test_invalid_outcome_only_suppresses_its_unverified_lane(self):
        for defect in ("missing", "duplicate", "actor_id", "enemy_id", "samples", "exposure_verified", "no_read"):
            with self.subTest(defect=defect):
                self.spectator()
                rows = self.rows["host"]
                result = next(r for r in rows if r["event"] == "companion_outcome" and r["focus_index"] == 1)
                if defect == "missing":
                    rows.remove(result)
                elif defect == "duplicate":
                    rows.append(result.copy())
                elif defect == "no_read":
                    rows.remove(next(r for r in rows if r["event"] == "companion_target" and r["focus_index"] == 1))
                else:
                    result[defect] = 0
                value = self.read()
                self.assertFalse(value["complete"])
                self.assertTrue(value["partial"])
                self.assertTrue(value["host"]["checks"]["enemy_targeted_companion"])
                self.assertIsNone(value["client"]["checks"]["enemy_targeted_companion"])
                self.assertIsNone(value["similarity_10"]["enemy_companion_first_target_ms"])

    def test_no_target_needs_both_shared_exposures_and_time_or_verified_retreat(self):
        self.spectator(shared=True, acquired=False)
        result = self.read()
        self.assertTrue(result["complete"], result["flags"])
        self.assertIs(result["host"]["checks"]["enemy_targeted_companion"], False)
        rows = self.rows["host"]
        outcome = next(r for r in rows if r["event"] == "companion_outcome")
        outcome["exposure_ms"] = 25
        self.assertFalse(self.read()["complete"])
        outcome["fled"] = True
        self.assertFalse(self.read()["complete"])
        self.add("companion_exposure", 230, focus_index=0, actor_id="mob0", enemy_id=5,
                 ally="client_companion", ally_id="client_companion", release=False, exposed=False,
                 inside=True, unobstructed=True, distance_cm=590, reach_cm=500, fled=True)
        self.assertTrue(self.read()["complete"])
        exposure = next(r for r in rows if r["event"] == "companion_exposure" and r["ally"] == "client_companion")
        exposure["exposed"] = False
        self.assertFalse(self.read()["complete"])

    def test_spectator_release_requires_active_visible_exposure_and_consistent_acquisition(self):
        for change in (dict(run_phase="setup"), dict(inside=False), dict(distance_cm=550),
                       dict(ally_id="replacement"), dict(unobstructed=False)):
            with self.subTest(change=change):
                self.spectator()
                next(r for r in self.rows["host"] if r["event"] == "companion_exposure").update(change)
                self.assertFalse(self.read()["complete"])
        self.spectator(acquired=False)
        self.add("aggro", 200, id="mob0", team="enemy", target="host_companion", target_id="host_companion")
        self.assertFalse(self.read()["complete"])

    def test_verified_retreat_and_wrong_target_actor_are_distinct(self):
        self.spectator()
        for row in self.rows["host"]:
            if row["event"] == "spectator_mode":
                row["mode"] = "retreat"
            if row["event"] == "companion_target":
                row["retreat"] = True
        self.assertTrue(self.read()["complete"])
        next(r for r in self.rows["host"] if r["event"] == "companion_target")["actor_id"] = "unlinked"
        self.assertFalse(self.read()["complete"])

    def test_spectator_human_evidence_disallows_credit_before_filtering(self):
        probes = [
            ("attack_input", "client", dict(pressed=True, handled=True)),
            ("guest_attack_request", "client", dict(accepted=True, net_id=6)),
            ("aggro", "host", dict(id="mob0", target="client", target_id="client")),
            ("damage_callback", "host", dict(id="host", victim_id="host", damage=8)),
            ("hit", "client", dict(id="local", victim="client", before=9, after=8)),
            ("damage_applied", "client", dict(applied=True, net_id=6, amount=2)),
            ("melee_witness", "host", dict(id="mob1", attacker_id="client", received=4)),
            ("companion_target_violation", "host", dict(phase="setup")),
            ("spectator_damage", "client", dict(phase="waiting")),
        ]
        for event, side, fields in probes:
            with self.subTest(event=event):
                self.spectator()
                self.add(event, 900, side, **fields)
                result = self.read()
                self.assertTrue(result["contaminated"])
                self.assertIn("human_in_companion_fight", result["flags"])
                self.assertTrue(all(x is None for x in result["similarity_10"].values()))
                self.assertNotIn("player_attempted_hit", result["host"]["checks"])

    def test_old_mode_only_party_cases_stay_interactive_but_native_guard_activates_validation(self):
        self.setup_arena(party=True)
        path = self.root / "case.json"
        case = json.loads(path.read_text())
        case["mode"] = "companion"
        path.write_text(json.dumps(case))
        self.assertFalse(self.read()["spectators"])
        self.add("spectator_mode", 0, phase="setup", mode="smoke", both_confirmed=True)
        result = self.read()
        self.assertTrue(result["spectators"])
        self.assertFalse(result["complete"])

    def test_similarity_distinguishes_real_zero_time_from_absence(self):
        self.assertEqual(similarity("enemy_player_first_attack_ms", 0, 100), 10)
        self.assertEqual(similarity("enemy_player_attack_count", 0, 1), 0)
        self.assertIsNone(similarity("enemy_player_attack_count", 0, 0))
        self.assertIsNone(similarity("enemy_player_target_duration_ms", 10, None))


if __name__ == "__main__":
    unittest.main()
