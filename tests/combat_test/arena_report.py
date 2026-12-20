"""Compare two players against paired or shared enemies in the active window.

Only the controlling process supplies player input. Damage requires a source
and a measured HP loss. A guest proxy's HP loss is not a guest HP receipt.
Target duration sums adjacent observations at most 250 ms apart. An attack
cycle starts with a stock AI action or a fresh attack, never a damage callback.
"""
import argparse
import json
import statistics
from arena_media import report as media_report
from collections import defaultdict
from pathlib import Path


SIDES = ("host", "client")
MOBS = ("enemy0", "enemy1")
PARTY = ("host_companion", "client_companion")
SAMPLE_MS = 250
TIMING_MS = 150
WATCH_EVENTS = {"companion_guard", "spectator_mode", "companion_guard_release", "companion_target",
                "companion_target_violation", "companion_exposure", "companion_outcome", "spectator_damage"}


class Trace:
    def __init__(self, path, side, errors):
        self.rows = []
        self.watch = defaultdict(list)
        self.teardown_failed = False
        self.actors = {}
        self.net = {}
        self.key = self.digest = self.start = None
        ended = False
        try:
            with path.open(encoding="utf-8-sig") as stream:
                for line in stream:
                    row = json.loads(line)
                    event = row["event"]
                    if row.get("role") != side:
                        errors.add(side + ".role_mismatch")
                        continue
                    if event in ("host_authority_violation", "incomplete"):
                        errors.add(side + "." + event)
                    if event == "case":
                        self.key = row.get("key")
                        self.digest = row.get("plan_sha256")
                    if event == "start":
                        self.start = row.get("scheduled_ms")
                    if event == "end":
                        ended = True
                    # Setup and teardown are outside the active scoring window.
                    if event in WATCH_EVENTS:
                        self.watch[event].append(row)
                    if event == "support_teardown" and (row.get("same_party") is not True or row.get("active") is not False):
                        self.teardown_failed = True
                    if event in ("spawn_observed", "spawn_link") and row.get("index") in (0, 1):
                        i = row["index"]
                        if row.get("actor_id"):
                            if self.actors.setdefault(row["actor_id"], i) != i:
                                errors.add(side + ".duplicate_enemy")
                        if row.get("enemy_id") and self.net.setdefault(i, row["enemy_id"]) != row["enemy_id"]:
                            errors.add(side + ".enemy_rebound")
                    if row.get("run_phase") == "active" and row["t_ms"] >= 0:
                        if event == "companion_target":
                            row.update(id=row.get("actor_id"), target=None if row.get("ally") else "none")
                        self.rows.append(row)
        except (OSError, ValueError, KeyError, TypeError):
            errors.add(side + ".unreadable_log")
        if not self.rows or self.start is None or not ended:
            errors.add(side + ".incomplete")

    def validate(self, side, count, errors, mixed):
        if any(r.get("pvp_enabled") or r.get("pvp_rule") for r in self.rows if r["event"]=="network"):
            errors.add(side+".pvp_enabled")
        if (len(self.actors) != count or set(self.actors.values()) != set(range(count))
                or set(self.net) != set(range(count)) or len(set(self.net.values())) != count):
            errors.add(side + ".missing_or_ambiguous_enemy_link")
        census = [r for r in self.rows if r["event"] == "arena_census"]
        expected = count if side == "host" else 0
        if not any(r.get("selected") == expected and r["t_ms"] <= 1000 for r in census):
            errors.add(side + ".missing_initial_census")
        if any(r.get("unrelated") != 0 or r.get("selected", expected) > expected for r in census):
            mixed.add(side + ".unrelated_enemies")
        for r in self.rows:
            if r["event"] == "motion" and r.get("team") == "enemy":
                i = self.actors.get(r.get("id"))
                if i is None or r.get("focus_index") != i or r.get("net_id") not in (None, self.net.get(i)):
                    errors.add(side + ".focus_identity_mismatch")


def spectator_evidence(host, client, indexes, hard, mixed):
    """Validate isolation first. A missing outcome invalidates only its own encounter."""
    def single(rows, phase):
        return rows[0] if len(rows) == 1 and rows[0].get("run_phase") == phase else {}

    guard = single(host.watch["companion_guard"], "setup")
    mode = single(host.watch["spectator_mode"], "setup")
    identities = dict(zip(SIDES + PARTY, (guard.get(k) for k in
                      ("host_player", "guest_proxy", "host_ally", "guest_ally"))))
    observed = {(r.get("team"), r.get("id")) for r in host.rows if r["event"] == "motion"
                and r.get("source") == ("proxy" if r.get("team") == "client" else "native")
                and r.get("hidden") is not True}
    if (guard.get("verified") is not True or not all(isinstance(v, str) and v for v in identities.values())
            or len(set(identities.values())) != 4 or not identities.items() <= observed):
        hard.add("spectator_guard_unverified")
    elif any(actor != identities[team] for team, actor in observed if team in PARTY):
        hard.add("spectator_ally_changed")
    if mode.get("both_confirmed") is not True or mode.get("mode") not in ("smoke", "retreat"):
        hard.add("spectator_mode_unverified")

    for side, trace in zip(SIDES, (host, client)):
        release = single(trace.watch["companion_guard_release"], "postcombat")
        if trace.teardown_failed or release.get("tags_restored") is not True or release.get("returned") is not True:
            hard.add(side + ".spectator_cleanup_unverified")
        if not any(r["event"] == "network" and r.get("pvp_enabled") is False and r.get("pvp_rule") == 0
                   for r in trace.rows):
            hard.add(side + ".pvp_unverified")
        if trace.watch["companion_target_violation"] or trace.watch["spectator_damage"]:
            mixed.add("human_in_companion_fight")
        humans = {r["id"] for r in trace.rows if r.get("id") and r.get("team") in SIDES}
        if trace is host:
            humans.update(identities[s] for s in SIDES if identities[s])
        for r in trace.rows:
            ev = r["event"]
            if (r.get("target") in SIDES or r.get("target_id") in humans
                    or (ev == "attack_input" and r.get("handled"))
                    or (ev == "guest_attack_request" and r.get("accepted"))
                    or (ev == "damage_applied" and r.get("applied"))
                    or (ev in ("hit", "damage_callback", "melee_witness", "contact")
                        and (r.get("victim") in SIDES or r.get("team") in SIDES
                             or any(r.get(k) in humans for k in ("id","victim_id","attacker_id","causer","owner"))))):
                mixed.add("human_in_companion_fight")

    outcomes = {}
    if client.watch["companion_outcome"] or any(type(r.get("focus_index")) is not int or
                                               r["focus_index"] not in indexes for r in host.watch["companion_outcome"]):
        hard.add("unexpected_spectator_outcome")
    for i in set(indexes):
        def rows(event):
            return [r for r in host.watch[event] if r.get("focus_index") == i]
        def linked(r):
            return (host.actors.get(r.get("actor_id")) == i and type(r.get("enemy_id")) is int
                    and r["enemy_id"] == host.net.get(i))

        result = single(rows("companion_outcome"), "postcombat")
        expected = {ally: identities[ally] for ally, index in zip(PARTY, indexes) if index == i}
        exposures = [r for r in rows("companion_exposure") if r.get("run_phase") == "active"]
        released = [r for r in exposures if r.get("release") is True]
        exposed = {r.get("ally"): r.get("ally_id") for r in released
                   if all(r.get(k) is True for k in ("exposed", "inside", "unobstructed"))
                   and all(type(r.get(k)) in (int, float) for k in ("distance_cm", "reach_cm"))
                   and 0 <= r["distance_cm"] <= r["reach_cm"] and r["reach_cm"] > 0}
        if (len(released) != len(expected) or exposed != expected
                or any(not linked(r) or expected.get(r.get("ally")) != r.get("ally_id") for r in exposures)
                or result.get("fled") is not any(r.get("fled") is True for r in exposures)):
            continue
        samples = [r for r in rows("companion_target") if r.get("run_phase") == "active"]
        acquired = any(r.get("ally") is True for r in samples)
        seen = all(any(r["event"] == "motion" and r.get("focus_index") == i and r.get("team") == "enemy"
                       and r.get("net_id") == trace.net.get(i) and trace.actors.get(r.get("id")) == i
                       for r in trace.rows) for trace in (host, client))
        if not acquired and any(r.get("id") == result.get("actor_id") and r.get("target_id") in expected.values()
                                for r in host.rows):
            continue
        if (not linked(result) or not seen or not samples
                or any(not linked(r) or r.get("retreat") is not (mode.get("mode") == "retreat")
                       or not ((r.get("ally") is True and r.get("target_id") in expected.values())
                               or (r.get("ally") is False and r.get("target_id") in ("", None))) for r in samples)
                or type(result.get("samples")) is not int or result["samples"] < len(samples)
                or result.get("acquired") is not acquired or result.get("exposure_verified") is not True
                or result.get("outcome") != ("companion_acquired" if acquired else "no_target_observed")
                or type(result.get("fled")) is not bool or type(result.get("exposure_ms")) is not int
                or result["exposure_ms"] < (0 if acquired or result["fled"] else 750)):
            continue
        outcomes[i] = {key: result[key] for key in ("enemy_id", "outcome", "acquired", "samples", "exposure_ms", "fled")}
    return outcomes


class Flow:
    """One directed interaction, such as the guest's opponent attacking the guest."""

    def __init__(self):
        self.first_target = None
        self.duration = 0
        self.attacks = {}
        self.losses = []

    def metrics(self, prefix, observed):
        times = sorted(self.attacks.values())
        intervals = [b - a for a, b in zip(times, times[1:])]
        values = {
            "attack_count": len(times),
            "first_attack_ms": times[0] if times else None,
            "hit_count": len(self.losses),
            "first_hit_ms": self.losses[0][0] if self.losses else None,
            "damage": round(sum(n for _, n in self.losses), 3),
        }
        if prefix != "player_enemy":
            values.update(first_target_ms=self.first_target, target_duration_ms=self.duration or None,
                          median_interval_ms=statistics.median(intervals) if intervals else None)
        return {prefix + "_" + k: v if observed else None for k, v in values.items()}


def measure(host, client, indexes, party, errors, mixed, notes):
    # Never join the two processes by an Unreal object path. Only enemy net IDs
    # cross processes. A weapon can identify a pawn via a same-log BP_OnHit.
    actors = {a: MOBS[i] for a, i in host.actors.items()}
    weapons = {}
    for r in host.rows:
        actor, team = r.get("id"), r.get("team")
        if r["event"] in ("motion", "spawn") and team in SIDES + PARTY and actor:
            if r.get("source") == "replica" or (r.get("type") == "proxy" and r.get("hidden")):
                continue
            if actors.setdefault(actor, team) != team:
                errors.add("host.actor_changed_team")
        if r["event"] == "melee_witness" and r.get("method") in ("BP_OnHit", "CalcAttackResultFromMeleeWeapon"):
            if r.get("causer") and r.get("owner"):
                weapons[r["causer"]] = r["owner"]

    def resolve(actor):
        return actors.get(weapons.get(actor, actor))

    def edge(a, b):
        if not a or not b:
            return None
        for i, index in enumerate(indexes):
            mob = MOBS[index]
            if mob in (a, b):
                other = b if a == mob else a
                if other == SIDES[i] or (party and other == PARTY[i]):
                    return flows[a, b]
        mixed.add(a + "->" + b)
        return None

    flows = defaultdict(Flow)
    seen, targeting, episodes, ai_start = set(), {}, {}, {}
    unknown_loss, readable_target, unknown_input = set(), set(), set()
    presses = defaultdict(list)
    requested = False
    physiology=set()
    for i, trace in enumerate((host, client)):
        first=next((r for r in trace.rows if r["event"]=="motion" and r.get("team")==SIDES[i]
                    and r.get("type")=="player" and r.get("source")=="native"), None)
        if first and (first.get("statuses") or {}).get("mask"):
            mixed.add(SIDES[i]+".condition_at_start")
        for r in trace.rows:
            if i==0 and r["event"]=="native_response" and r.get("damage_type")=="/Script/MadeInAbyss.MIADamageType_Physiology":
                physiology.add((r["id"],r["t_ms"]))
            if (i == 1 and r.get("team") == "client_companion" and r.get("source") == "native"
                    and r.get("target") == "enemy" and r.get("target_id")
                    and r["target_id"] not in trace.actors):
                mixed.add("client_companion->unlinked_client_enemy")
            if i == 1 and r["event"] == "guest_attack_request" and r.get("accepted"):
                if r.get("net_id") and r["net_id"] == host.net.get(indexes[i]):
                    requested = True
                elif r.get("net_id"):
                    mixed.add("client->wrong_request_target")
                else:
                    unknown_input.add("client")
            if r["event"] != "attack_input" or not r.get("pressed") or not r.get("handled"):
                continue
            if not r.get("target_id") or r.get("focus_index") is None:
                unknown_input.add(SIDES[i])
            elif r["focus_index"] == indexes[i] and trace.actors.get(r["target_id"]) == indexes[i]:
                presses[SIDES[i]].append(r["t_ms"])
            else:
                mixed.add(SIDES[i] + "->unmatched_input_target")
    notes.update(side + ".missing_input_target" for side in unknown_input)

    callbacks, receipts = defaultdict(list), defaultdict(list)
    for r in host.rows:
        event, t, actor = r["event"], r["t_ms"], r.get("id")
        a = resolve(actor)
        if not a:
            continue
        if r.get("team") not in (None, "enemy" if a in MOBS else a):
            errors.add("host.team_identity_mismatch")
            continue
        if r.get("focus_index") is not None and a in MOBS and r["focus_index"] != MOBS.index(a):
            errors.add("host.focus_identity_mismatch")
            continue
        if event == "motion" and r.get("hidden") is not True:
            seen.add(a)
        if event in ("aggro", "switch", "disengage", "motion", "attack", "companion_target") and a in MOBS + PARTY:
            b = resolve(r.get("target_id"))
            tag = r.get("target")
            if tag not in (None, "none") and not b:
                if r.get("target_id"):
                    mixed.add(a + "->unknown_target")
                else:
                    notes.add(a + ".missing_target_id")
            if b and tag not in (None, "enemy" if b in MOBS else b):
                mixed.add(a + "->conflicting_target")
                b = None
            if b or tag == "none":
                readable_target.add(a)
            previous, last = targeting.get(actor, (None, 0))
            targeting[actor] = b, t
            flow = edge(a, b)
            if flow:
                if flow.first_target is None:
                    flow.first_target = t
                if previous == b and 0 < t - last <= SAMPLE_MS:
                    flow.duration += t - last

        if event == "ai" and r.get("method") == "ReceiveExecuteAI" and any(
                word in (r.get("ai_state") or "") for word in ("PlayAttack", "ComboBase")):
            ai_start[actor] = episodes[actor] = t
        if event == "attack":
            # Stock Start/Loop/End and multi-hit callbacks are one attack.
            continued = (r.get("clip") or "").lower().endswith(("_loop", "_end", "_finish"))
            executing = 0 <= t - ai_start.get(actor, -1000) <= SAMPLE_MS
            if not continued and actor not in ai_start:
                episodes[actor] = t
            if executing and a in MOBS + PARTY and flow:
                flow.attacks.setdefault((actor, episodes[actor]), t)
        if event == "attack_window" and r.get("method") in ("OnNotifyAimFireBegin", "OnNotifyHitColsOn"):
            b, last = targeting.get(actor, (None, 0))
            if 0 <= t - last <= SAMPLE_MS and (flow := edge(a, b)):
                cycle = episodes.setdefault(actor, t)
                flow.attacks.setdefault((actor, cycle), cycle)

        if event in ("contact", "damage_callback", "melee_witness"):
            if event == "contact":
                source, victim = actor, r.get("victim_id")
                amount = None
            elif event == "melee_witness":
                source, victim = r.get("attacker_id") or r.get("owner"), actor
                amount = r.get("received")
            else:
                source, victim = r.get("causer"), r.get("victim_id")
                amount = r.get("damage")
                if actor != victim:
                    mixed.add("conflicting_victim")
                    continue
            source = weapons.get(source, source)
            src, dst = resolve(source), resolve(victim)
            if (source==victim and src in SIDES and event=="damage_callback" and
                    (victim,t) in physiology):
                callbacks[victim].append((t,"physiology",amount))
                notes.add(src+".physiology")
                continue
            if not src or not dst:
                if event == "contact" and r.get("victim"):
                    mixed.add(a + "->unknown_victim")
                continue
            if r.get("victim") not in (None, "enemy" if dst in MOBS else dst):
                mixed.add("conflicting_victim_team")
                continue
            flow = edge(src, dst)
            if not flow:
                continue
            cycle = episodes.setdefault(source, t)
            if src in SIDES:
                cycle = next((at for at in reversed(presses[src]) if 0 <= t - at <= 2000), cycle)
            flow.attacks.setdefault((source, cycle), cycle)
            # A calculated result alone doesn't establish that any HP was lost.
            if ((event == "melee_witness" and r.get("method") == "CalcAttackResultFromMeleeWeapon")
                    or (event == "contact" and r.get("method") == "OnHitCollisionOverlap")):
                continue
            callbacks[victim].append((t, src, amount))
            if event=="melee_witness" and r.get("method")=="ReceiveAnyDamage" and amount and amount>0:
                receipts[victim].append((t,src,amount))

        if event == "hit" and a != "client" and actor == r.get("victim_id"):
            if r.get("victim") not in (None, "enemy" if a in MOBS else a):
                mixed.add("conflicting_victim_team")
                continue
            if None in (r.get("before"), r.get("after")) or r["before"] <= r["after"]:
                continue
            loss = r["before"] - r["after"]
            candidates = {src for when, src, n in callbacks.pop(actor, [])
                          if 0 <= t - when <= SAMPLE_MS and (n is None or n > 0)}
            # One HP sample can span both players' strikes. Split only when distinct
            # ReceiveAnyDamage witnesses account for the entire measured loss.
            parts = [(src,n) for when,src,n in receipts.pop(actor,[]) if 0 <= t-when <= SAMPLE_MS]
            if candidates == {"physiology"}:
                continue
            if len(candidates) == 1:
                flow = edge(candidates.pop(), a)
                if flow:
                    flow.losses.append((t, loss))
            elif (a in MOBS and len(candidates)>1 and {src for src,_ in parts}==candidates
                  and abs(sum(n for _,n in parts)-loss)<=.01):
                for src,n in parts:
                    flows[src,a].losses.append((t,n))
            else:
                notes.add(a + ".unattributed_hp_loss")
                unknown_loss.add(a)

    # The host proxy may be restored immediately. A serialled client receipt
    # must match a positive host damage callback on that same guest and enemy.
    pending = [(t, src, amount) for actor, events in callbacks.items() if resolve(actor) == "client"
               for t, src, amount in events if amount and amount > 0]
    serials = set()
    for r in client.rows:
        if r["event"] != "damage_applied" or not r.get("applied") or r.get("serial") in serials:
            continue
        if r.get("serial") is None:
            notes.add("client.unidentified_receipt")
            unknown_loss.add("client")
            continue
        serials.add(r.get("serial"))
        if r.get("net_id") != host.net.get(indexes[1]) or not r.get("net_id"):
            mixed.add("other_enemy->client")
            continue
        if None in (r.get("before"), r.get("after")) or r["before"] <= r["after"]:
            continue
        t = r["t_ms"]
        mob = MOBS[indexes[1]]
        match = next((x for x in pending if x[1] == mob and -SAMPLE_MS <= t - x[0] <= 1000
                      and abs(x[2] - (r.get("amount") or 0)) <= .01), None)
        if match:
            pending.remove(match)
            flows[mob, "client"].losses.append((t, r["before"] - r["after"]))
        else:
            notes.add("client.unmatched_receipt")
            unknown_loss.add("client")

    output = {}
    for i, trace in enumerate((host, client)):
        side, mob, ally = SIDES[i], MOBS[indexes[i]], PARTY[i]
        inputs = presses[side]
        checks, metrics = {}, {}
        pairs = [(mob, side, "enemy_player"), (side, mob, "player_enemy")]
        if party:
            pairs += [(mob, ally, "enemy_companion"), (ally, mob, "companion_enemy")]
        for a, b, prefix in pairs:
            flow = flows[a, b]
            first, second = prefix.split("_")
            observed = a in seen and b in seen and not errors
            if not observed:
                notes.update(name + ".not_observed" for name in (a, b) if name not in seen)
            if a == side:
                attempted = bool(inputs or flow.attacks or (side == "client" and requested))
                checks["player_attempted_hit"] = attempted if observed and (attempted or side not in unknown_input) else None
            else:
                checks[f"{first}_targeted_{second}"] = flow.first_target is not None if observed else None
                checks[f"{first}_attacked_{second}"] = bool(flow.attacks) if observed else None
                checks[f"{first}_attacked_{second}_more_than_once"] = len(flow.attacks) > 1 if observed else None
            checks[f"{first}_damaged_{second}"] = bool(flow.losses) if observed else None
            metrics.update(flow.metrics(prefix, observed))
            if b in unknown_loss:
                if not flow.losses:
                    checks[f"{first}_damaged_{second}"] = None
                for key in ("damage", "first_hit_ms", "hit_count"):
                    metrics[prefix + "_" + key] = None
            if (a in MOBS + PARTY and flow.first_target is None
                    and (a not in readable_target or a + ".missing_target_id" in notes)):
                checks[f"{first}_targeted_{second}"] = None
                notes.add(a + ".missing_target_samples")
        metrics["handled_input_count"] = len(inputs) if trace.rows and not errors and side not in unknown_input else None
        metrics["first_input_ms"] = inputs[0] if inputs and not errors else None
        output[side] = dict(checks=checks, metrics=metrics)
    return output


def similarity(key, a, b):
    """Match first-event latencies within 150 ms. Compare positive quantities by ratio."""
    if a is None or b is None:
        return None
    if "_first_" in key or key == "first_input_ms":
        return round(10 * TIMING_MS / max(TIMING_MS, abs(a - b)), 2)
    return round(10 * min(a, b) / max(a, b), 2) if max(a, b) else None


def report(case_dir):
    root = Path(case_dir)
    errors, mixed, notes = set(), set(), set()
    host, client = (Trace(root / side / "events.jsonl", side, errors) for side in SIDES)
    if (host.key, host.digest, host.start, host.net) != (client.key, client.digest, client.start, client.net):
        errors.add("pair_identity_mismatch")
    case_file = root / "case.json"
    try:
        case = json.loads(case_file.read_text(encoding="utf-8-sig")) if case_file.is_file() else {}
    except (OSError, ValueError):
        case = {}
        errors.add("unreadable_case")
    if case.get("key") and host.key != case["key"]:
        errors.add("case_identity_mismatch")
    key = host.key or root.name
    scenario = case.get("scenario") or ("arena_party" if "arena_party" in key else "arena")
    group = case.get("group") or ("solo" if "_solo_" in key else "mixed")
    if scenario not in ("arena", "arena_party"):
        errors.add("wrong_scenario")
    if group not in ("solo", "mixed"):
        errors.add("wrong_group")
    indexes = (0, 0) if group == "solo" else (0, 1)
    host.validate("host", len(set(indexes)), errors, mixed)
    client.validate("client", len(set(indexes)), errors, mixed)
    # A stopped recording can still contain matched observations. Wrong identities,
    # authority or binding cannot establish that the two records describe one fight.
    stopped = {e for e in errors if e.endswith((".incomplete",".unreadable_log"))}
    hard = errors - stopped
    spectators = case.get("spectators") is True or bool(host.watch or client.watch)
    outcomes = {}
    if spectators:
        if scenario != "arena_party" or case.get("spectators") is False:
            hard.add("spectator_scenario_mismatch")
        if not host.key or host.start is None:
            hard.add("spectator_pair_unverified")
        outcomes = spectator_evidence(host, client, indexes, hard, mixed)
        errors.update(f"enemy{i}.spectator_outcome_unverified" for i in set(indexes) - outcomes.keys())
    sides = measure(host, client, indexes, scenario == "arena_party", hard, mixed, notes)
    if spectators:
        if any(v is True for side in sides.values() for k,v in side["checks"].items() if "player" in k):
            mixed.add("human_in_companion_fight")
        if mixed:
            hard.add("spectator_interference")
        for side, index in zip(SIDES, indexes):
            valid = not hard and index in outcomes
            for section in ("checks", "metrics"):
                sides[side][section] = {k:v if valid else None for k,v in sides[side][section].items()
                                        if "companion" in k}
    errors.update(hard)
    pvp = [r.get("pvp_enabled") for trace in (host,client) for r in trace.rows
           if r["event"]=="network" and "pvp_enabled" in r]
    scores = {}
    for key, a in sides["host"]["metrics"].items():
        b = sides["client"]["metrics"][key]
        # A zero inferred from an interrupted window does not prove absence.
        unknown_zero = stopped and (a == 0 or b == 0) and not ("first_" in key)
        scores[key] = None if hard or unknown_zero else similarity(key, a, b)
    if stopped:
        for side in sides.values():
            for name, value in side["checks"].items():
                if value is False:
                    side["checks"][name] = None
    partial = bool(errors or mixed or any(n.endswith(".not_observed") for n in notes))
    if spectators and any(None in side["checks"].values() for side in sides.values()):
        partial = True
    media = media_report(root) if not hard else {"flags":["unverified_pair"], "focus":{}, "participants":{}}
    if spectators:
        for i in set(indexes) - outcomes.keys():
            media["focus"].pop(str(i), None)
    return dict(scenario=scenario, group=group, spectators=spectators, pvp_enabled=any(pvp) if pvp else None,
                companion_outcomes={str(i):v for i,v in outcomes.items()} if not hard else {},
                complete=not errors, contaminated=bool(mixed),
                partial=partial, flags=sorted(errors | mixed | notes), **sides, similarity_10=scores, media=media)


def markdown(cases, names=None):
    """A side-by-side summary of the same booleans and measurements as index.json."""
    lines = ["# Paired combat results", "", "Each score measures agreement between the two sides. "
             "Unknown means the recording did not establish an answer. A dash means no comparable score.", ""]
    for key, row in cases.items():
        name = key.split("_arena_", 1)[0].split("_", 1)[-1]
        if names and key in names:
            name += " " + names[key]
        layout = "shared" if row["group"] == "solo" else "separate"
        party = ("companions only" if row.get("spectators") else
                 "with companions" if row["scenario"] == "arena_party" else "without companions")
        state = ("Incomplete" if not row["complete"] else "Contaminated" if row["contaminated"]
                 else "Partial" if row.get("partial") else "Measured")
        lines += [f"## {name} · {layout} {party}", "", f"**{state}**", ""]
        lines += [f"[Comparison]({key}/summary.json) · [Host]({key}/host/events.jsonl) · [Guest]({key}/client/events.jsonl)", ""]
        if clip := row.get("capture"):
            link = f"[Paired video]({key}/fight.mp4)" if clip["saved"] else "Viewport samples"
            lines += [f"{link} · {clip['fps']} fps target · Host {clip['host']['frames']}/{clip['slots']} "
                      f"· Guest {clip['client']['frames']}/{clip['slots']}", ""]
        if row.get("partial"):
            lines += ["Scores apply only to measured fields in the recorded window. This case has unresolved checks.", ""]
        if row["flags"]:
            lines += ["Flags include " + ", ".join(row["flags"]) + ".", ""]
        lines += ["| Check | Host | Guest |", "| --- | --- | --- |"]
        sides = row["host"],row["client"]
        for k in sides[0]["checks"]:
            a,b = ({True:"Yes", False:"No", None:"Unknown"}[s["checks"][k]] for s in sides)
            lines.append(f"| {k.replace('_',' ').capitalize()} | {a} | {b} |")
        lines += ["", "| Measurement | Host | Guest | Similarity / 10 |", "| --- | ---: | ---: | ---: |"]
        for k, score in row["similarity_10"].items():
            a,b = (s["metrics"][k] for s in sides)
            values = " | ".join("—" if v is None else str(v) for v in (a,b,score))
            lines.append(f"| {k.replace('_',' ').capitalize()} | {values} |")
        media=row.get("media",{})
        if media.get("focus"):
            lines += ["","| Subject and playback | Host | Guest | Paired | Missing | Extra | Late | Events / 10 | Timing / 10 |",
                      "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |"]
            subjects={f"Enemy {int(i)+1}": data for i,data in media["focus"].items()}
            subjects.update(media["participants"])
            for actor,data in subjects.items():
                for channel in ("animation","audio","particle"):
                    values=data[channel]
                    counts=[values[k] for k in ("host","client","matched","missing","extra","late")]
                    counts.extend(values["similarity_10"].get(k) for k in ("events","timing"))
                    detail=" | ".join(str(n) if n is not None else "—" for n in counts)
                    lines.append(f"| {actor.replace('_',' ')} · {channel} | {detail} |")
            if media["flags"]:
                lines += ["", "Some playback samples lack coverage. See the media flags in the JSON report."]
        lines.append("")
    return "\n".join(lines)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("case_dir", type=Path)
    print(json.dumps(report(parser.parse_args().case_dir), separators=(",", ":"), allow_nan=False))
