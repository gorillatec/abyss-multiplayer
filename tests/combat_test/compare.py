"""Deterministic encounter comparisons. Uses only role-local observations from the run.

No numerical grade is assigned here. All thresholds describe *reporting* tolerances;
raw events, including outliers, stay in their original files.
"""

from __future__ import annotations

import argparse
import filecmp
import json
import math
import os
import re
import struct
import zlib
from bisect import bisect_left
from collections import Counter, defaultdict
from functools import lru_cache
from pathlib import Path

LIMIT = dict(
    frame_ms=200,
    event_ms=150,
    spawn_cm=10,
    drift_cm=50,
    angle_deg=20,
    hp=0.05,
    effect_cm=50,
    effect_ms=150,
    duplicate_ms=50,
    direction_deg=15,
    clip_seconds=0.15,
    gauge_alpha=0.01,
)
PHASES = ("active", "postcombat")
SURFACE = (
    "materials",
    "textures",
    "gauge_eligible",
    "gauge_present",
    "gauge_visible",
    "gauge_text",
    "gauge_widget",
    "gauge_binding",
    "gauge_viewport",
    "gauge_root_visibility",
    "gauge_panel_visibility",
    "gauge_slot_visibility",
    "gauge_text_visibility",
    "gauge_alpha",
    "gauge_root_alpha",
    "rendered",
    "montage",
    "clip",
    "clip_seconds",
    "death_clip",
)
SUPPORT = ("grounded", "walkable", "movement_base", "floor_component", "standing_on")
KEY = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9_.-]*\Z")
TARGETS = {"host", "client", "host_companion", "client_companion"}
REQUIRED = ("spawn_observed", "aggro", "attack", "hit", "death")
TRANSITIONS = {
    "aggro",
    "switch",
    "attack",
    "hit",
    "death",
    "despawn",
    "flee",
    "retreat",
    "stagger",
    "knockback",
    "status",
    "curse",
    "damage",
    "spawn_observed",
    "disengage",
    "attack_window",
    "animation",
    "ai",
    "contact",
    "damage_callback",
    "death_callback",
    "pre_despawn",
    "lost",
    "attack_input",
    "target_placed",
    "native_begin",
    "platform_attempt",
    "death_test",
}


def number(value):
    return type(value) in (int, float) and math.isfinite(value)


def vec(v):
    return isinstance(v, list) and len(v) == 3 and all(map(number, v))


def dist(a, b):
    return math.dist(a, b) if vec(a) and vec(b) else math.inf


def png_ok(path):
    try:
        stat = path.stat()
    except OSError:
        return False
    return _validate_png(path, stat.st_size, stat.st_mtime_ns, stat.st_ctime_ns)


@lru_cache(maxsize=8192)
def _validate_png(path, _bytes, _modified, _created):
    """Validate actual PNG bytes. A capture request alone is never visual evidence."""
    try:
        with path.open("rb") as stream:
            if stream.read(8) != b"\x89PNG\r\n\x1a\n":
                return False
            data = header = False
            while True:
                n, kind = struct.unpack(">I4s", stream.read(8))
                if n > 64 * 1024**2:
                    return False
                buf = stream.read(n)
                if len(buf) != n or struct.unpack(">I", stream.read(4))[0] != zlib.crc32(buf, zlib.crc32(kind)):
                    return False
                if not header:
                    if kind != b"IHDR" or n != 13 or min(struct.unpack(">II", buf[:8])) == 0:
                        return False
                    header = True
                elif kind == b"IDAT" and n:
                    data = True
                elif kind == b"IEND":
                    return n == 0 and data and not stream.read(1)
    except (OSError, struct.error):
        return False


def save(path, data):
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_text(json.dumps(data, ensure_ascii=False, allow_nan=False, indent=2) + "\n", encoding="utf-8")
    os.replace(tmp, path)


def parse(text):
    value = json.loads(text, parse_constant=lambda token: None)
    if not isinstance(value, dict):
        raise ValueError("JSON object required")
    return value


def meta(path):
    return parse(path.read_text(encoding="utf-8-sig"))


def time_of(row):
    return row.get("t_ms") if row else None


def nearest(rows, times, t):
    i = bisect_left(times, t)
    return min(rows[max(i - 1, 0) : i + 1], key=lambda r: abs(time_of(r) - t), default=None)


def ref(row):
    if not row:
        return None
    return {
        k: row[k]
        for k in (
            "file",
            "line",
            "t_ms",
            "frame",
            "image",
            "id",
            "net_id",
            "focus_index",
            "stock_id",
            "event",
            "kind",
            "type",
            "source",
            "basis",
            "target",
            "victim",
            "team",
            "callback_line",
            "clock_ms",
            "run_phase",
        )
        if row.get(k) is not None
    }


class Report:
    """Retain every occurrence in JSONL and only aggregations and first witnesses in memory."""

    def __init__(self, data, output):
        self.data, self.output = data, output
        self.counts, self.metrics, self.first = Counter(), Counter(), {}
        self.once = set()
        self.rows = 0

    def flag(self, pair, issue, left=None, right=None, *, subject=None, values=None, gap=False, once=False):
        a, b = left or {}, right or {}
        subject = subject or a.get("type") or b.get("type") or "encounter"
        phase = a.get("run_phase") or b.get("run_phase")
        token = (pair, issue, str(subject), phase)
        if once and token in self.once:
            return
        self.once.add(token)
        self.rows += 1
        level = "gap" if gap else "difference"
        self.counts[level] += 1
        self.counts[issue] += 1
        item = dict(
            issue=issue,
            run_phase=phase,
            level=level,
            comparison=pair,
            subject=subject,
            t_ms=time_of(a) if time_of(a) is not None else time_of(b),
            expected=ref(a),
            observed=ref(b),
            values=values,
        )
        self.output.write(json.dumps(item, ensure_ascii=False, allow_nan=False, separators=(",", ":")) + "\n")
        if token not in self.first:
            self.first[token] = dict(item, detail_line=self.rows, occurrences=0)
        self.first[token]["occurrences"] += 1

    def gap(self, where, reason, row=None, **kwargs):
        self.flag(where, reason, row, gap=True, once=True, **kwargs)

    def summary(self, runs):
        outcome = (
            "blocked"
            if self.data.get("blocked")
            else "incomplete"
            if self.counts["gap"]
            else "differences"
            if self.rows
            else "no_detected_difference"
        )
        first = sorted(self.first.values(), key=priority)
        return dict(
            case=self.data,
            status=outcome,
            counts=dict(sorted(self.counts.items())),
            metrics=dict(self.metrics),
            evidence={k: v.stats for k, v in runs.items()},
            tolerances=LIMIT,
            details="mismatches.jsonl",
            finding_groups=len(first),
            findings=first[:25],
        )


def priority(issue):
    code = issue["issue"]
    if code.startswith(("authority", "unauthorized", "duplicate", "spawn_decision", "spawn_request")):
        level = 0
    elif "missing" in code or "damage" in code or "target" in code or "hit" in code or "health" in code:
        level = 1
    elif "effect" in code or "attack" in code or "status" in code or "death" in code:
        level = 2
    else:
        level = 3
    if issue["level"] == "gap":
        level = 4
    subject = str(issue["subject"])
    if subject.startswith("focus:") or code.startswith(("authority", "unauthorized", "spawn_request")):
        category = 0
    elif subject in TARGETS or subject.startswith("projectile/"):
        category = 1
    elif subject.startswith(("world:", "warmup:")):
        category = 3
    else:
        category = 2
    return category, level, -issue["occurrences"], issue["comparison"], issue["issue"], subject


class Trace:
    def __init__(self, root, case, role, report, label):
        self.case, self.role, self.report, self.label = case, role, report, label
        self.path = root / case["key"] / role
        self.root = root
        self.stats = {"role": role, "folder": self.rel(self.path), "complete": False}
        self.telemetry = case.get("evidence") == "telemetry"
        self.stats["visuals"] = "unmeasured" if self.telemetry else "required"
        self.aliases, self.physical, self.world, self.screens = {}, {}, [], set()
        self.snapshot_effects = set()
        self.scenes = {}
        self.events, self.effects = [], []
        self.valid = False
        self.by_event = defaultdict(list)
        result = self.path / "result.json"
        here = {"file": self.rel(result)}
        if not self.path.is_dir():
            report.gap(label, "role_missing", here)
            return
        try:
            outcome = meta(result)
        except (ValueError, OSError):
            report.gap(label, "result_missing_or_invalid", here)
            outcome = {}
        if outcome:
            self.stats.update(status=outcome.get("status"), reason=outcome.get("reason"))
            for k, v in (("role", role), ("key", case["key"]), ("seed", case.get("seed"))):
                if v is None or str(outcome.get(k)) != str(v):
                    report.gap(label, "run_identity_invalid", here, values=[k, v, outcome.get(k)])
                    return
            expected = "baseline" if role == "baseline" else "host"
            if outcome.get("authority") != expected:
                report.flag(
                    label,
                    "authority_invalid",
                    here,
                    values=[expected, outcome.get("authority")],
                    gap=not outcome.get("authority"),
                )
            if outcome.get("status") != "completed":
                report.gap(label, "run_incomplete", here, values=outcome.get("reason"))
                if outcome.get("status") == "skipped":
                    return
            elif not number(outcome.get("duration_ms")) or outcome["duration_ms"] < case.get("duration_ms", 0):
                report.gap(
                    label, "duration_incomplete", here, values=[case.get("duration_ms"), outcome.get("duration_ms")]
                )
            else:
                self.stats["complete"] = True
            self.stats["start_clock_ms"] = outcome.get("start_clock_ms")
        self.events = self.lines("events")
        self.effects = self.lines("effects")
        for row in self.events:
            ev = row["event"]
            self.by_event[ev].append(row)
            if ev == "host_authority_violation":
                report.flag(label, "authority_violation", row)
            if ev == "case":
                for k in ("plan_sha256", "engine_seed", "seed_sha256"):
                    self.stats[k] = row.get(k)
            if ev in ("spawn_observed", "spawn_link"):
                self.bind(row.get("actor_id"), "focus:" + str(row.get("index", 0)))
            if ev == "target_placed":
                target = row.get("target_type")
                if target in TARGETS:
                    self.bind(row.get("actor_id"), target)
                    if role == "baseline" and row.get("physical_role"):
                        self.physical[row["physical_role"]] = target
                if dist(row.get("requested"), row.get("position")) > LIMIT["spawn_cm"] and vec(row.get("requested")):
                    report.flag(label, "target_position", row, values=[row["requested"], row.get("position")])
        if not self.events:
            report.gap(label, "events_empty", {"file": self.rel(self.path / "events.jsonl")})
        for i in range(2 if case["group"] == "mixed" else 1):
            seen = [r for r in self.by_event["spawn_observed"] if r.get("index", 0) == i]
            subject = "focus:" + str(i)
            if not seen:
                report.gap(label, "spawn_unobserved", {"file": self.rel(self.path / "events.jsonl")}, subject=subject)
            elif len(seen) > 1:
                report.flag(label, "duplicate_spawn", seen[0], seen[1], subject=subject)
            elif not vec(seen[0].get("position")):
                report.gap(label, "spawn_position_unknown", seen[0], subject=subject)
        self.census()
        self.validate_frames(outcome)
        self.valid = bool(outcome and (self.world or self.events))
        self.stats.update(
            events=len(self.events),
            pngs=len(self.screens),
            effects=len(self.effects),
            event_counts={k: len(v) for k, v in sorted(self.by_event.items()) if v},
        )

    def rel(self, path):
        return path.relative_to(self.root).as_posix()

    def bind(self, local_id, alias):
        if local_id not in (None, "", 0, "-"):
            self.aliases[str(local_id)] = alias

    def resolve(self, value):
        if value in (None, "", "-"):
            return None
        return self.aliases.get(str(value), self.physical.get(str(value), str(value)))

    def subject(self, row):
        if row.get("focus_index") in (0, 1):
            return "focus:" + str(row["focus_index"])
        if row.get("event") in ("spawn_observed", "spawn_link"):
            return "focus:" + str(row.get("index", 0))
        local = row.get("id") or row.get("actor_id")
        return (
            self.aliases.get(str(local))
            or self.resolve(row.get("team"))
            or self.resolve(local)
            or row.get("type")
            or "encounter"
        )

    def target(self, row):
        target = row.get("victim") or row.get("target")
        actor = row.get("victim_id") or row.get("target_id")
        return self.aliases.get(str(actor)) or self.resolve(target) or self.resolve(actor)

    def lines(self, name):
        path = self.path / (name + ".jsonl")
        out = []
        if not path.is_file():
            self.report.gap(self.label, name + "_missing", {"file": self.rel(path)})
            return out
        with path.open("rb") as f:
            for n, data in enumerate(f, 1):
                src = {"file": self.rel(path), "line": n}
                try:
                    row = parse(data)
                    if (
                        row.get("role", self.role) != self.role
                        or not number(row.get("t_ms"))
                        or not isinstance(row.get("event"), str)
                    ):
                        raise ValueError()
                except ValueError:
                    self.report.flag(self.label, name + "_invalid_record", src, gap=True)
                    continue
                row.update(src)
                out.append(row)
        return sorted(out, key=time_of)

    def census(self):
        # Reuse unchanged static actor records within one case. Large runs
        # fall back to streaming instead of pinning whole worlds in memory.
        start = self.stats.get("start_clock_ms")
        prior = {}
        budget = 5000
        self.stats["warmup_native_ai_samples"] = 0
        phases = {r.get("frame"): r["run_phase"] for r in self.by_event["capture"] if r.get("run_phase") in PHASES}
        for path in sorted((self.path / "snapshots").glob("*.json")):
            witness = {"file": self.rel(path)}
            try:
                snap = meta(path)
                if (
                    not number(snap.get("t_ms"))
                    or snap.get("role") != self.role
                    or not isinstance(snap.get("entities"), list)
                    or snap.get("frame") != path.stem
                    or not KEY.fullmatch(path.stem)
                ):
                    raise ValueError()
            except (ValueError, OSError):
                self.report.flag(self.label, "snapshot_invalid", witness, gap=True)
                continue
            image = self.path / "frames" / (path.stem + ".png")
            phase = (
                snap.get("run_phase")
                or phases.get(path.stem)
                or ("postcombat" if snap["t_ms"] > self.case.get("duration_ms", math.inf) else "active")
            )
            witness.update(t_ms=snap["t_ms"], frame=path.stem, clock_ms=snap.get("clock_ms"), run_phase=phase)
            if not self.telemetry and png_ok(image):
                witness["image"] = self.rel(image)
                self.screens.add(path.stem)
            elif not self.telemetry:
                self.report.flag(self.label, "capture_missing_or_invalid", witness, values=self.rel(image), gap=True)
            if not isinstance(snap.get("effects"), list):
                self.report.gap(self.label, "effects_snapshot_missing", witness)
            else:
                for effect in snap["effects"]:
                    if not isinstance(effect, dict) or not effect.get("id"):
                        self.report.gap(self.label, "effect_snapshot_invalid", witness)
                        continue
                    self.snapshot_effects.add(str(effect["id"]))
            if not snap["entities"]:
                self.report.gap(self.label, "empty_world", witness)
            if snap.get("truncated") or snap.get("dropped"):
                self.report.gap(self.label, "snapshot_truncated", witness)
            seen = set()
            active = not start or (snap.get("clock_ms") or start) >= start
            retained = {}
            for entity in snap["entities"]:
                if not isinstance(entity, dict) or not isinstance(entity.get("id"), str) or not entity.get("type"):
                    self.report.gap(self.label, "unknown_entity", witness)
                    continue
                ident = entity["id"]
                if active and (
                    entity.get("focus_index") in (0, 1)
                    or entity.get("type") == "player"
                    and entity.get("source") == "native"
                ):
                    # Index raw readings even if the other side never produced a corresponding actor.
                    subject = "focus:" + str(entity["focus_index"]) if entity.get("focus_index") in (0, 1) else "player"
                    category = self.stats.setdefault("fields", {}).setdefault(phase + "/" + subject, {})
                    for field in SURFACE if subject != "player" else SUPPORT:
                        if field not in entity:
                            continue
                        counts = category.setdefault(field, Counter())
                        value = entity[field]
                        counts[
                            str(value).lower()
                            if isinstance(value, bool)
                            else "unmeasured"
                            if value is None
                            else "recorded"
                        ] += 1
                if budget > 0 and active:
                    if prior.get(ident) == entity:
                        retained[ident] = prior[ident]
                    else:
                        retained[ident] = entity
                        budget -= 1
                if ident in seen:
                    self.report.flag(self.label, "duplicate_entity_id", witness, subject=ident)
                seen.add(ident)
                if entity.get("focus_index") in (0, 1):
                    self.bind(ident, "focus:" + str(entity["focus_index"]))
                if (
                    self.role == "client"
                    and entity.get("type") == "enemy"
                    and entity.get("source") == "native"
                    and entity.get("controller")
                    and entity.get("tick")
                    and not entity.get("hidden")
                ):
                    if active:
                        self.report.flag(
                            self.label, "authority_client_ai_candidate", dict(entity, **witness), subject=ident, once=True
                        )
                    else:
                        self.stats["warmup_native_ai_samples"] += 1
                if ident in self.aliases and self.aliases[ident].startswith("focus:"):
                    continue
                team = entity.get("team")
                if team in TARGETS:
                    self.bind(ident, self.physical.get(team, team))
                elif entity.get("stock_id") or entity.get("spawn_site"):
                    self.bind(
                        ident,
                        f"{entity['type']}:{entity.get('stock_id') or entity.get('class')}:{entity.get('spawn_site') or ''}",
                    )
            self.world.append(witness)
            if budget > 0 and len(retained) == len(snap["entities"]) and active:
                prior = retained
                self.scenes[path.stem] = retained.values()
        self.world.sort(key=time_of)
        self.stats["snapshots"] = len(self.world)
        if not self.world:
            self.report.gap(self.label, "snapshots_missing", {"file": self.rel(self.path / "snapshots")})

    def validate_frames(self, outcome):
        snapshots = {w["frame"] for w in self.world}
        if outcome.get("snapshots", len(snapshots)) != len(snapshots):
            self.report.gap(
                self.label,
                "snapshot_count",
                {"file": self.rel(self.path / "result.json")},
                values=[outcome["snapshots"], len(snapshots)],
            )
        if self.telemetry:
            self.report.gap(self.label, "visuals_unmeasured", {"file": self.rel(self.path / "result.json")})
        for name in () if self.telemetry else ("frames_saved", "frames_requested"):
            if outcome.get(name) != len(self.screens):
                self.report.gap(
                    self.label,
                    "capture_count",
                    {"file": self.rel(self.path / "result.json")},
                    subject=name,
                    values=[outcome.get(name), len(self.screens)],
                )
        for img in sorted((self.path / "frames").glob("*.png")):
            if img.stem not in self.screens and not (self.path / "snapshots" / (img.stem + ".json")).is_file():
                self.report.flag(self.label, "snapshot_missing", {"image": self.rel(img)}, gap=True)
        for c in self.by_event["capture"]:
            if c.get("frame") not in snapshots:
                self.report.flag(self.label, "snapshot_missing", c, gap=True)
            elif not self.telemetry and (not c.get("requested") or c.get("frame") not in self.screens):
                self.report.flag(self.label, "capture_unconfirmed", c, gap=True, values=c.get("reason"))
        for ev in REQUIRED:
            for row in self.by_event[ev]:
                if ev in ("attack", "aggro") and row.get("subject") == "participant":
                    continue
                if not any(
                    abs(time_of(row) - time_of(s)) <= LIMIT["frame_ms"] and (self.telemetry or s.get("image"))
                    for s in self.world
                ):
                    self.report.flag(self.label, "event_capture_missing", row, gap=True, subject=ev)
        interval = self.case.get("interval_ms")
        if number(interval) and interval > 0:
            if self.world:
                first, last = self.world[0], self.world[-1]
                limit = interval + LIMIT["frame_ms"]
                if time_of(first) > limit or self.case.get("duration_ms", 0) - time_of(last) > limit:
                    self.report.flag(self.label, "timeline_incomplete", first, last, gap=True)
            for a, b in zip(self.world, self.world[1:]):
                if time_of(b) - time_of(a) > interval + LIMIT["frame_ms"]:
                    self.report.flag(self.label, "interval_gap", a, b, gap=True, values=time_of(b) - time_of(a))
        self.validate_encounter()

    def validate_encounter(self):
        rows = self.by_event
        file = {"file": self.rel(self.path / "events.jsonl")}
        self.stats["acquisitions"] = [
            dict(t_ms=r["t_ms"], target=self.target(r), range_cm=r.get("target_distance_cm"), line=r["line"])
            for r in rows["aggro"]
            if self.subject(r).startswith("focus:")
        ][:12]
        for r in rows["spawn_observed"]:
            if r.get("source") == "resident":
                self.report.gap(self.label, "existing_resident_not_spawn_proof", r, subject=self.subject(r))
            if vec(r.get("reference")) and vec(r.get("position")):
                d = dist(r["position"], r["reference"])
                if d > LIMIT["spawn_cm"]:
                    self.report.flag(
                        self.label, "spawn_reference_offset_cm", r, subject=self.subject(r), values=round(d, 3)
                    )
        if self.role != "baseline":
            live = [r for r in rows["network"] if r.get("run_phase") == "active"]
            if not live or not any(r.get("peers", 0) > 0 for r in live):
                self.report.gap(self.label, "no_live_peer_evidence", file)
            for r in live:
                if not r.get("host_authority"):
                    self.report.flag(self.label, "authority_network", r)
        if not rows["motion"]:
            self.report.gap(self.label, "motion_unobserved", file)
        target = self.case["scenario"]
        if self.role != "client" and target in TARGETS and any(r.get("type") == "enemy" for r in rows["motion"]):
            if not any(self.subject(r).startswith("focus:") and self.target(r) == target for r in rows["motion"]):
                self.report.gap(self.label, "requested_target_unobserved", file, subject=target)
        if self.role == "baseline" and self.stats.get("engine_seed") == 0:
            self.report.gap(self.label, "engine_seed_unverified", file)
        self.stats["observation"] = {}
        for index in range(2 if self.case["group"] == "mixed" else 1):
            key = "focus:" + str(index)
            records = [r for r in rows["motion"] if r.get("run_phase", "active") == "active" and self.subject(r) == key]
            target = any(r.get("target") is not None and r.get("source") == "native" for r in records)
            visual = any(r.get("mesh_position") is not None for r in records)
            wire = any(r.get("wire_class") or r.get("net_id") for r in records)
            self.stats["observation"][key] = dict(
                target="native" if target else "unobserved",
                evidence="local_mesh" if visual else "wire_only" if wire else "unknown",
                motion_samples=len(records),
                mesh_visible=sum(bool(r.get("mesh_visible")) for r in records),
            )
        # UE clocks count from process start; only compare frames taken after
        # the synchronized epoch. Capture integrity still covers setup images.
        start = self.stats.get("start_clock_ms")
        if start:
            self.world = [f for f in self.world if (f.get("clock_ms") or start) >= start]
        self.stats["active_frames"] = sum(f["run_phase"] == "active" for f in self.world)
        self.stats["postcombat_frames"] = sum(f["run_phase"] == "postcombat" for f in self.world)
        self.stats["postcombat_events"] = dict(
            Counter(r["event"] for r in self.events if r.get("run_phase") == "postcombat")
        )
        self.stats["effect_events"] = dict(
            Counter(
                "/".join((r.get("run_phase") or "active", r.get("kind") or "unknown", r["event"]))
                for r in self.effects
                if r["event"] != "coverage"
            )
        )
        self.platform, self.death = self.terminal_checks()
        if self.stats["postcombat_events"] and not self.stats["postcombat_frames"]:
            self.report.gap(self.label, "postcombat_snapshot_missing", file)
        if not self.world:
            self.report.gap(self.label, "no_active_frames", file)
        if self.case.get("primary") and self.role != "baseline":
            for i, site in enumerate((self.case["primary"], self.case.get("secondary"))):
                if not site or site.get("spawn") != "ordinary":
                    continue
                if self.role == "client" and self.case["origin"] == "client":
                    requests = [r for r in rows["stock_spawn_request"] if r.get("mob") == site.get("mob")]
                    if not any(r.get("submitted") for r in requests):
                        self.report.gap(
                            self.label,
                            "stock_spawn_request_absent",
                            requests[0] if requests else file,
                            subject="focus:" + str(i),
                        )
                    else:
                        intent = next(r for r in requests if r.get("submitted"))
                        prior = next(
                            (s for s in rows["spawn_observed"] if s.get("index") == i and s["line"] < intent["line"]),
                            None,
                        )
                        if prior:
                            self.report.flag(
                                self.label,
                                "observed_before_stock_request",
                                prior,
                                intent,
                                subject="focus:" + str(i),
                                gap=True,
                            )
                if not any(r.get("index") == i and r.get("enemy_id") for r in rows["spawn_link"]):
                    self.report.gap(self.label, "spawn_link_missing", file, subject="focus:" + str(i))

    def terminal_checks(self):
        """Compare controllers by their own attempt time. The two players take turns."""
        events = self.by_event
        attempt = next(iter(events["platform_attempt"]), None)
        death = next(iter(events["death_test"] or events["death_observation"]), None)
        if not attempt and not death:
            return None, None
        samples = [r for r in events["motion"] if r.get("run_phase") == "postcombat"]
        support = []
        result = {"attempt": ref(attempt), "death_test": ref(death), "supported": None}
        if attempt and attempt.get("attempted"):
            for r in samples:
                if (
                    r.get("type") != "player"
                    or r.get("source") != "native"
                    or not 0 <= time_of(r) - time_of(attempt) < 1400
                    or not isinstance(r.get("grounded"), bool)
                ):
                    continue
                # A nearby mesh, slope or grounded flag alone is not proof of support.
                if r.get("walkable") is None and r.get("grounded"):
                    continue
                on = bool(
                    r.get("grounded")
                    and r.get("walkable")
                    and r.get("movement_base")
                    and r.get("movement_base") == r.get("floor_component")
                    and r.get("standing_on") == attempt.get("actor_id")
                    and attempt.get("actor_id")
                )
                support.append((r, on))
            if len(support) >= 2:
                result["supported"] = any(a and b for (_, a), (_, b) in zip(support, support[1:]))
            result["samples"] = len(support)
            result["supported_samples"] = sum(hit for _, hit in support)
            result["first_support"] = next((ref(r) for r, on in support if on), None)
        if attempt:
            result["attempted"] = attempt.get("attempted")
            if result["supported"] is None:
                self.report.gap(self.label, "platform_unobserved", attempt, subject="focus:0")
        clips = [r for r in samples if self.subject(r) == "focus:0" and r.get("death_clip")]
        result["death_clips"] = list(dict.fromkeys(r["death_clip"] for r in clips))
        result["first_death_clip"] = ref(clips[0]) if clips else None
        if death:
            result["applied"] = death.get("applied")
            result["hp_before"] = death.get("hp_before")
            result["hp_after"] = death.get("hp_after")
            if death["event"] == "death_test" and not death.get("applied"):
                self.report.gap(self.label, "death_test_not_applied", death, subject="focus:0")
            if not clips:
                self.report.gap(self.label, "death_clip_unobserved", death, subject="focus:0")
        self.stats["postcombat"] = result
        return attempt, (clips[0] if clips else death)


def angles(a, b):
    return max(abs(math.remainder(x - y, 360)) for x, y in zip(a, b))


def cosine_angle(a, b):
    length = math.hypot(*a) * math.hypot(*b)
    if length:
        return math.degrees(math.acos(max(-1, min(1, sum(x * y for x, y in zip(a, b)) / length))))
    return 0 if a == b else 180


def gauge_value(field, row):
    value = row.get(field)
    if field == "gauge_binding":
        # A native component and an independently matched UI entry can be
        # equally conclusive. The raw binding paths remain in role metadata.
        if value in ("component", "initialize_parameters", "widget_field"):
            return "identified"
        return None if value == "unresolved" else value
    if field == "gauge_widget" and isinstance(value, str):
        # Ignore transient package prefixes and UE's local instance counter.
        return re.sub(r"_\d+$", "", value.rsplit(".", 1)[-1].rsplit("/", 1)[-1])
    return value


def compare_scene(run, frame):
    """Use the observed mesh for visual drift. Never assign host AI fields to a replica."""
    if not frame:
        return {}
    rows = defaultdict(list)
    entities = run.scenes.get(frame["frame"])
    if entities is None:
        entities = meta(run.root / frame["file"])["entities"]
    for row in entities:
        if not isinstance(row, dict) or not row.get("id"):
            continue
        subject = run.subject(row)
        typ = row.get("type")
        if typ == "proxy" or row.get("source") == "proxy":
            continue
        if row.get("hidden") and row.get("collision") is False and not subject.startswith("focus:"):
            continue
        if subject in TARGETS:
            key = subject
        elif subject.startswith("focus:"):
            key = subject
        elif typ in ("actor", "gimmick"):
            key = f"world:{row.get('class')}"
        else:
            key = f"{typ}:{row.get('stock_id') or row.get('wire_class') or row.get('class')}"
        rows[key].append(dict(row, **frame))
    return rows


def delta(a, b):
    if a.get("source") == "replica" or b.get("source") == "replica":
        return dist(a.get("mesh_position") or a.get("position"), b.get("mesh_position") or b.get("position"))
    return dist(a.get("position"), b.get("position"))


def assignments(left, right, cost):
    """Prefer shared identifiers, then the closest observation, consuming each at most once."""
    if not right or not left:
        return [], left, right
    if len(left) * len(right) <= 4096:
        # Resolve the closest pairs first. A missing first emitter must not steal
        # the next launch and make every subsequent attack look late.
        candidates = sorted((cost(x, y), i, j) for i, x in enumerate(left) for j, y in enumerate(right))
        a, b = set(), set()
        pairs = []
        for _, i, j in candidates:
            if i not in a and j not in b:
                a.add(i)
                b.add(j)
                pairs.append((left[i], right[j]))
        return pairs, [x for i, x in enumerate(left) if i not in a], [y for j, y in enumerate(right) if j not in b]
    pairs = []
    remaining = set(range(len(right)))
    missing = []
    for i, a in enumerate(left):
        if not remaining:
            missing.extend(left[i:])
            break
        j = min(remaining, key=lambda j: (cost(a, right[j]), j))
        remaining.remove(j)
        pairs.append((a, right[j]))
    return pairs, missing, [right[j] for j in sorted(remaining)]


class Diff:
    def __init__(self, a, b, report):
        self.a, self.b, self.r = a, b, report
        self.tag = a.label + " vs " + b.label
        self.same_run = a.case["key"] == b.case["key"] and a.role != "baseline"
        self.stats = Counter()
        self.readings = {}

    def flag(self, kind, x=None, y=None, values=None, *, subject=None, gap=False):
        subject = subject or (self.a.subject(x) if x else self.b.subject(y))
        self.r.flag(self.tag, kind, x, y, subject=subject, values=values, gap=gap, once=gap)
        self.stats["gaps" if gap else "differences"] += 1

    def check(self, kind, x, y, v, w, tol=None, *, required=False, subject=None):
        if v is None or w is None:
            if required or v != w:
                self.flag(kind + "_unobserved", x, y, [v, w], subject=subject, gap=True)
            return
        if tol is not None:
            if not (number(v) and number(w)):
                self.flag(kind + "_invalid", x, y, [v, w], subject=subject, gap=True)
                return
            if abs(w - v) <= tol:
                return
        if v != w:
            self.flag(kind, x, y, [v, w], subject=subject)

    def xy(self, x, y, cm, field, subject):
        if math.isfinite(cm):
            self.stats["max_" + field + "_cm"] = max(self.stats["max_" + field + "_cm"], round(cm, 3))
            if cm > LIMIT["spawn_cm" if field == "spawn" else "effect_cm" if field.startswith("effect") else "drift_cm"]:
                self.flag(field + "_drift_cm", x, y, round(cm, 3), subject=subject)

    def facets(self, subject, x, y):
        """Keep matched and unknown readings visible even when no discrepancy was emitted."""
        scope = x["run_phase"] + "/" + subject
        scope_stats = self.readings.setdefault(scope, {"first_frames": [x.get("frame"), y.get("frame")], "checks": {}})
        checks = scope_stats["checks"]
        fields = SURFACE if subject.startswith("focus:") else SUPPORT
        for field in fields:
            if field not in x and field not in y:
                continue
            a, b = x.get(field), y.get(field)
            # Dynamic components differ across representations. Landing is witnessed
            # by the owning actor on both sides, not generated component names.
            if field == "standing_on":
                a, b = self.a.resolve(a), self.b.resolve(b)
            elif field in ("gauge_binding", "gauge_widget"):
                if field == "gauge_binding":
                    for side, row in (("left", x), ("right", y)):
                        counts = scope_stats.setdefault("gauge_sources", {}).setdefault(side, Counter())
                        counts[row.get(field) or "unknown"] += 1
                a, b = gauge_value(field, x), gauge_value(field, y)
            elif field in ("movement_base", "floor_component"):
                a, b = (a is not None if field in x else None), (b is not None if field in y else None)
            elif field == "textures":
                # Slot:parameter entries are unordered; material slots are ordered.
                a, b = [sorted(v, key=str) if isinstance(v, list) else v for v in (a, b)]
            unknown = a is None or b is None
            equal = a == b
            if field == "clip_seconds" and number(a) and number(b):
                equal = abs(a - b) <= LIMIT["clip_seconds"]
            if field in ("gauge_alpha", "gauge_root_alpha") and number(a) and number(b):
                equal = abs(a - b) <= LIMIT["gauge_alpha"] and (a <= 0.01) == (b <= 0.01)
            result = "unmeasured" if unknown else "matched" if equal else "different"
            checks.setdefault(field, Counter())[result] += 1
            if not equal:
                # A recorded death clip on only one side is actionable even
                # when its peer's montage slot has already been released.
                if field in ("death_clip", "standing_on") and field in x and field in y:
                    self.flag(field + "_one_sided" if unknown else field, x, y, [a, b], subject=subject)
                else:
                    self.check(field, x, y, a, b, subject=subject)

    def entities(self, phase):
        previous = {}
        wa = [f for f in self.a.world if f["run_phase"] == phase]
        wb = [f for f in self.b.world if f["run_phase"] == phase]
        times = [time_of(s) for s in wb]
        matched = set()
        frame_pairs = []
        for f in wa:
            other = nearest(wb, times, time_of(f))
            if not other or abs(time_of(other) - time_of(f)) > LIMIT["frame_ms"]:
                self.flag("frame_unpaired", f, other, subject="world", gap=True)
                continue
            matched.add(other["frame"])
            frame_pairs.append((f, other))
        # Event-driven captures may be present on only one side. Compare the
        # additional viewer frames too, without replaying a long gap as drift.
        reverse = [time_of(f) for f in wa]
        for other in wb:
            if other["frame"] in matched:
                continue
            f = nearest(wa, reverse, time_of(other))
            if f and abs(time_of(f) - time_of(other)) <= LIMIT["frame_ms"]:
                frame_pairs.append((f, other))
            else:
                self.flag("frame_unpaired", f, other, subject="world", gap=True)
        for f, other in sorted(frame_pairs, key=lambda p: (time_of(p[0]), time_of(p[1]))):
            self.stats["frame_pairs"] += 1
            left = compare_scene(self.a, f)
            right = compare_scene(self.b, other)
            for key in sorted(left.keys() | right.keys()):
                a, b = left.get(key, []), right.get(key, [])

                def cost(x, y):
                    return (
                        self.same_run and bool(x.get("net_id")) and x.get("net_id") != y.get("net_id"),
                        bool(x.get("spawn_site")) and x.get("spawn_site") != y.get("spawn_site"),
                        delta(x, y),
                    )

                # Match identical static objects first to keep large scenes linear.
                by_id = {r["id"]: r for r in b} if key.startswith("world:") else {}
                exact = [(x, by_id.pop(x["id"])) for x in a if x["id"] in by_id]
                if exact:
                    used = {e["id"] for e, _ in exact}
                    a = [e for e in a if e["id"] not in used]
                    b = list(by_id.values())
                pairs, missing, extra = assignments(a, b, cost)
                for x in missing:
                    self.flag("entity_missing", x, other, subject=key)
                for y in extra:
                    duplicate = key.startswith("focus:") or (
                        y.get("net_id") and sum(z.get("net_id") == y["net_id"] for z in b) > 1
                    )
                    self.flag("duplicate_entity" if duplicate else "extra_entity", f, y, subject=key)
                for x, y in exact + pairs:
                    self.stats["entity_pairs"] += 1
                    visual = key.startswith("focus:") or key in TARGETS
                    drift = delta(x, y)
                    self.xy(x, y, drift, "position", key)
                    if not math.isfinite(drift) and visual:
                        self.flag("position_unobserved", x, y, gap=True, subject=key)
                    if self.same_run and x.get("net_id") and y.get("net_id"):
                        self.check("identity", x, y, x["net_id"], y["net_id"], subject=key)
                    if visual or key.startswith(("projectile:", "item:")):
                        self.check(
                            "owner", x, y, self.a.resolve(x.get("owner")), self.b.resolve(y.get("owner")), subject=key
                        )
                    ra, rb = x.get("rotation"), y.get("rotation")
                    if vec(x.get("mesh_rotation")) and vec(y.get("mesh_rotation")):
                        ra, rb = x["mesh_rotation"], y["mesh_rotation"]
                    if vec(ra) and vec(rb):
                        d = angles(ra, rb)
                        if d > LIMIT["angle_deg"]:
                            self.flag("rotation_deg", x, y, round(d, 2), subject=key)
                    for field in ("hidden", "collision", "stock_id", "mesh_visible"):
                        if field == "stock_id" and not visual:
                            continue
                        if x.get(field) is not None or y.get(field) is not None:
                            self.check(field, x, y, x.get(field), y.get(field), subject=key)
                    if key.startswith("world:"):
                        continue
                    self.check(
                        "health", x, y, x.get("health"), y.get("health"), LIMIT["hp"], required=visual, subject=key
                    )
                    if self.same_run and number(y.get("received_health")):
                        self.check("wire_health", x, y, x.get("health"), y["received_health"], LIMIT["hp"], subject=key)
                    if not visual:
                        continue
                    self.facets(key, x, y)
                    for field in (
                        "attack",
                        "statuses",
                        "ai_state",
                        "spawn_site",
                        "path",
                        "stagger",
                        "knockback",
                        "condition_index",
                        "mesh",
                    ):
                        self.check(field, x, y, x.get(field), y.get(field), subject=key)
                    self.check(
                        "target", x, y, self.a.target(x), self.b.target(y), required=key.startswith("focus:"), subject=key
                    )
                    if key.startswith("focus:") and all(vec(e.get("position")) for e in (x, y)):
                        for role, run, r in (("left", self.a, x), ("right", self.b, y)):
                            trail = previous.setdefault((role, key), [])
                            p = r["position"]
                            if len(trail) == 2:
                                u, v = trail
                                if dist(u, p) < LIMIT["drift_cm"] and min(dist(u, v), dist(v, p)) > 150:
                                    self.flag(
                                        "rubber_band_candidate", x, y, dict(role=run.label, path=[u, v, p]), subject=key
                                    )
                            trail[:] = trail[-1:] + [p]
        if len(matched) < len(wb):
            self.stats["extra_observation_frames"] += len(wb) - len(matched)

    def transitions(self):
        def groups(run):
            result = defaultdict(list)
            damage = {}
            for r in run.events:
                phase = r.get("run_phase", "active")
                if (
                    r["event"] not in TRANSITIONS
                    or phase not in PHASES
                    or r["event"] in ("platform_attempt", "death_test")
                ):
                    continue
                if r["event"] == "damage_callback" and r.get("method") == "BP_OnPostTakeDamage":
                    damage[r.get("id")] = r
                # An exhausted stand-in may have less HP than the hit. Keep the
                # loss in raw evidence, compare only the verified SDK amount.
                if r["event"] == "hit" and r.get("source") == "proxy" and r.get("after") == 0:
                    callback = damage.pop(r.get("id"), None)
                    if callback and 0 <= time_of(r) - time_of(callback) <= 250 and number(callback.get("damage")):
                        self.stats["proxy_depletions"] += 1
                        r = dict(r, damage=callback["damage"], callback_line=callback["line"])
                    else:
                        self.flag("proxy_damage_unverified", r, subject=run.subject(r), gap=True)
                result[phase, run.subject(r), r["event"]].append(r)
            return result

        left, right = groups(self.a), groups(self.b)
        for key in sorted(left.keys() | right.keys()):
            phase, subject, event = key
            l, r = left[key], right[key]
            for row in l[len(r) :]:
                self.flag(event + "_missing", row, subject=subject)
            for row in r[len(l) :]:
                self.flag("extra_" + event, None, row, subject=subject)
            for i, (x, y) in enumerate(zip(l, r)):
                self.stats[event + "_pairs"] += 1
                self.check(event + "_timing_ms", x, y, time_of(x), time_of(y), LIMIT["event_ms"], subject=subject)
                if event == "spawn_observed":
                    # The visual role records mesh coordinates, the native role
                    # a capsule pivot. Only compare equal origins directly.
                    if vec(x.get("mesh_position")) and vec(y.get("mesh_position")):
                        self.xy(x, y, dist(x["mesh_position"], y["mesh_position"]), "spawn", subject)
                    elif (x.get("source") == "visual") == (y.get("source") == "visual"):
                        self.xy(x, y, delta(x, y), "spawn", subject)
                    self.check("spawn_site", x, y, x.get("placement"), y.get("placement"), subject=subject)
                if event == "attack" and i:
                    self.check(
                        "cooldown_ms",
                        x,
                        y,
                        time_of(x) - time_of(l[i - 1]),
                        time_of(y) - time_of(r[i - 1]),
                        LIMIT["event_ms"],
                        subject=subject,
                    )
                if event in ("aggro", "switch", "attack", "hit", "damage"):
                    self.check(
                        event + "_target", x, y, self.a.target(x), self.b.target(y), required=True, subject=subject
                    )
                if event in ("aggro", "switch", "disengage"):
                    self.check(
                        "previous_target",
                        x,
                        y,
                        self.a.resolve(x.get("previous_target")),
                        self.b.resolve(y.get("previous_target")),
                        subject=subject,
                    )
                if event in ("hit", "damage", "damage_callback"):
                    self.check(
                        "causer", x, y, self.a.resolve(x.get("causer")), self.b.resolve(y.get("causer")), subject=subject
                    )
                if event in ("target_placed", "native_begin"):
                    self.xy(x, y, delta(x, y), "spawn", subject)
                for k in ("range", "distance", "range_cm", "aggro_cm", "target_distance_cm"):
                    self.check(k, x, y, x.get(k), y.get(k), LIMIT["drift_cm"], subject=subject)
                for k in (
                    "damage",
                    "attack",
                    "clip",
                    "status",
                    "statuses",
                    "method",
                    "reaction",
                    "ai_state",
                    "stage",
                    "pressed",
                    "death_clip",
                    "montage",
                ):
                    self.check(
                        k,
                        x,
                        y,
                        x.get(k),
                        y.get(k),
                        LIMIT["hp"] if k == "damage" else None,
                        required=k == "damage" and event in ("hit", "damage"),
                        subject=subject,
                    )

    def motion(self):
        def series(trace):
            table = defaultdict(list)
            for row in trace.by_event["motion"]:
                who = trace.subject(row)
                if (
                    row.get("run_phase", "active") in PHASES
                    and row.get("source") != "proxy"
                    and (who in TARGETS or who.startswith("focus:"))
                ):
                    table[(row.get("run_phase", "active"), who)].append(row)
            return table

        left, right = series(self.a), series(self.b)
        for key in sorted(left.keys() | right.keys()):
            phase, subject = key
            a, b = left[key], right[key]
            times = [time_of(row) for row in b]
            drift = []
            for x in a:
                y = nearest(b, times, time_of(x))
                if not y or abs(time_of(x) - time_of(y)) > LIMIT["event_ms"]:
                    self.flag("motion_unpaired", x, y, subject=subject, gap=True)
                    continue
                d = delta(x, y)
                if math.isfinite(d):
                    drift.append(d)
                    self.xy(x, y, d, "motion", subject)
                if subject.startswith("focus:"):
                    self.check("motion_target", x, y, self.a.target(x), self.b.target(y), required=True, subject=subject)
                    self.check(
                        "motion_range",
                        x,
                        y,
                        x.get("target_distance_cm"),
                        y.get("target_distance_cm"),
                        LIMIT["drift_cm"],
                        subject=subject,
                    )
            if drift:
                self.stats["motion_pairs"] += len(drift)
                prefix = "" if phase == "active" else "postcombat_"
                self.stats[prefix + subject + "_p95_cm"] = round(sorted(drift)[math.ceil(len(drift) * 0.95) - 1], 3)

    def compare(self):
        if not self.a.valid or not self.b.valid:
            self.r.gap(self.tag, "comparison_unavailable", values=[self.a.label, self.b.label])
            return
        for phase in PHASES:
            self.entities(phase)
        self.transitions()
        self.motion()
        for key in ("platform", "death"):
            x, y = getattr(self.a, key), getattr(self.b, key)
            if not (x or y):
                continue
            left, right = (run.stats.get("postcombat", {}) for run in (self.a, self.b))
            fields = ("attempted", "supported") if key == "platform" else ("death_clips",)
            for field in fields:
                p, q = left.get(field), right.get(field)
                if p != q:
                    self.flag(
                        key + "_" + field if key == "platform" else field,
                        x,
                        y,
                        [p, q],
                        subject="focus:0",
                        gap=p is None or q is None,
                    )
            if key == "death" and x and y and x.get("death_clip") and y.get("death_clip"):
                self.check("death_clip_start_ms", x, y, time_of(x), time_of(y), LIMIT["event_ms"], subject="focus:0")
            if key == "death" and left.get("applied") is not None and right.get("applied") is not None:
                for field in ("applied", "hp_before", "hp_after"):
                    self.check(
                        "death_" + field,
                        x,
                        y,
                        left.get(field),
                        right.get(field),
                        None if field == "applied" else LIMIT["hp"],
                        subject="focus:0",
                        required=True,
                    )
        self.effect_lifecycle()
        self.r.metrics[self.tag] = dict(self.stats, readings=self.readings)

    def effect_lifecycle(self):
        left, right = self.a.groups, self.b.groups
        for key in sorted(left.keys() | right.keys()):
            l, r = left[key], right[key]

            def cost(x, y):
                a, b = x[0], y[0]
                # Do not use component identities to correlate different processes.
                return (abs(time_of(a) - time_of(b)), dist(a.get("pos"), b.get("pos")))

            def scope(run, row):
                who = run.resolve(row.get("source"))
                if who and who.startswith("focus:") and not key[0].startswith("warmup:"):
                    return who + "/"
                return ""

            description = "/".join(key)
            pairs, missing, extra = assignments(l, r, cost)
            for prefix, work, all_tracks in (("left", missing, l), ("right", extra, r)):
                for track in work:
                    x = track[0]
                    subject = scope(self.a if prefix == "left" else self.b, x) + description
                    dup = bool(
                        x["event"] == "spawn"
                        and any(
                            c is not track
                            and (c[0].get("source") or c[0].get("component")) == (x.get("source") or x.get("component"))
                            and abs(time_of(c[0]) - time_of(x)) <= LIMIT["duplicate_ms"]
                            and dist(c[0].get("pos"), x.get("pos")) <= LIMIT["effect_cm"]
                            for c in all_tracks
                        )
                    )
                    self.flag(
                        "duplicate_effect" if dup else "effect_one_sided",
                        x if prefix == "left" else None,
                        x if prefix == "right" else None,
                        values=prefix,
                        subject=subject,
                    )
            for a, b in pairs:
                self.stats["effect_pairs"] += 1
                x, y = a[0], b[0]
                subject = (scope(self.a, x) or scope(self.b, y)) + description
                self.check("effect_socket", x, y, x.get("socket"), y.get("socket"), subject=subject)
                for k in ("source", "owner", "target"):
                    # Normalize instance paths from the two world observations.
                    u, v = x.get(k), y.get(k)
                    p = self.a.aliases.get(str(u)) or x.get(k + "_type") or self.a.resolve(u)
                    q = self.b.aliases.get(str(v)) or y.get(k + "_type") or self.b.resolve(v)
                    self.check("effect_" + k, x, y, p, q, subject=subject)
                if x.get("source") is None and y.get("source") is None:
                    self.flag("effect_provenance_unknown", x, y, gap=True, subject=subject)

                def when(row):
                    return row.get("spawn_ms", row["t_ms"])

                self.check("effect_spawn_ms", x, y, when(x), when(y), LIMIT["effect_ms"], required=True, subject=subject)
                for k in ("direction", "velocity"):
                    if vec(x.get(k)) and vec(y.get(k)):
                        angle = cosine_angle(x[k], y[k])
                        if angle > LIMIT["direction_deg"]:
                            self.flag("effect_" + k + "_deg", x, y, round(angle, 2), subject=subject)
                        if k == "velocity":
                            self.check(
                                "effect_speed",
                                x,
                                y,
                                math.hypot(*x[k]),
                                math.hypot(*y[k]),
                                LIMIT["effect_cm"],
                                subject=subject,
                            )
                start = dist(x.get("pos"), y.get("pos"))
                if not math.isfinite(start):
                    self.flag("effect_position_unknown", x, y, gap=True, subject=subject)
                self.xy(x, y, start, "effect_spawn", subject)
                if x["event"] == "dispatch" and y["event"] == "dispatch":
                    continue
                ax, bx = a[-1], b[-1]
                if ax["event"] == "stop" and bx["event"] == "stop":
                    self.check(
                        "effect_duration_ms",
                        ax,
                        bx,
                        ax.get("duration_ms"),
                        bx.get("duration_ms"),
                        LIMIT["effect_ms"],
                        required=True,
                        subject=subject,
                    )
                    self.check("effect_stop_reason", ax, bx, ax.get("reason"), bx.get("reason"), subject=subject)
                    self.xy(ax, bx, dist(ax.get("pos"), bx.get("pos")), "effect_end", subject)
                else:
                    self.flag("effect_lifetime_incomplete", ax, bx, gap=True, subject=subject)

                def hits(run, seq):
                    return [(run.resolve(row.get("hit")), row) for row in seq if row["event"] == "hit"]

                first, second = hits(self.a, a), hits(self.b, b)
                if len(first) != len(second):
                    self.flag(
                        "effect_hit_count",
                        first[-1][1] if first else ax,
                        second[-1][1] if second else bx,
                        [len(first), len(second)],
                        subject=subject,
                    )
                for (u, p), (v, q) in zip(first, second):
                    self.check("effect_hit", p, q, u, v, required=True, subject=subject)
                    self.check("effect_hit_ms", p, q, time_of(p), time_of(q), LIMIT["effect_ms"], subject=subject)
                    self.xy(
                        p,
                        q,
                        dist(p.get("impact_pos") or p.get("pos"), q.get("impact_pos") or q.get("pos")),
                        "effect_hit",
                        subject,
                    )
                if not first and not second:
                    self.check(
                        "effect_hit",
                        ax,
                        bx,
                        self.a.resolve(ax.get("hit")),
                        self.b.resolve(bx.get("hit")),
                        subject=subject,
                    )
                times = [time_of(row) for row in b]
                for p in a:
                    if p["event"] != "sample":
                        continue
                    q = nearest(b, times, time_of(p))
                    if q and abs(time_of(p) - time_of(q)) <= LIMIT["effect_ms"]:
                        self.xy(p, q, dist(p.get("pos"), q.get("pos")), "effect_path", subject)


def effect_groups(run):
    groups = defaultdict(list)
    active = {}
    for row in run.effects:
        event = row["event"]
        if event == "coverage":
            run.stats["effects_coverage"] = row
            if row.get("overflow") or row.get("dropped") or row.get("truncated") or row.get("incomplete"):
                run.report.gap(run.label, "effect_events_dropped", row)
            if not row.get("scans"):
                run.report.gap(run.label, "effect_census_unavailable", row)
            continue
        if not row.get("kind") or not row.get("type") or not row.get("id"):
            run.report.gap(run.label, "effect_identity_missing", row)
            continue
        key = str(row["kind"]), str(row["type"]), ("dispatch" if event == "dispatch" else "instance")
        ident = key[0], str(row["id"])
        if event in ("present", "spawn", "dispatch"):
            if event != "dispatch" and ident in active:
                run.report.flag(run.label, "duplicate_effect_spawn", active[ident][0], row)
            track = [row]
            groups[key].append(track)
            if event != "dispatch":
                active[ident] = track
        elif ident not in active:
            run.report.gap(run.label, "effect_without_start", row)
        else:
            active[ident].append(row)
            if event in ("stop", "censored"):
                del active[ident]
    for track in active.values():
        run.report.gap(run.label, "effect_without_end", track[-1])
    if run.valid and not run.effects:
        run.report.gap(run.label, "effect_coverage_unknown", {"file": run.rel(run.path / "effects.jsonl")})
    for missing in sorted(run.snapshot_effects - {str(r.get("id")) for r in run.effects}):
        run.report.gap(
            run.label, "effect_log_missing_instance", {"file": run.rel(run.path / "effects.jsonl")}, subject=missing
        )
    divided = defaultdict(list)
    for key, tracks in groups.items():
        for track in tracks:
            row = track[0]
            first = key[0]
            if row.get("run_phase") == "postcombat":
                first = "postcombat:" + first
            elif row.get("run_phase", "active") != "active":
                first = "warmup:" + first
            divided[first, key[1], key[2]].append(track)
    return divided


def validate_authority(host, client, report):
    case = host.case
    origin = case.get("origin")
    expected = 1 if origin == "client" else 0
    link = [
        (host, "spawn_authorized", 1),
        (client, "spawn_approved", 1),
        (client, "spawn_request", expected),
        (host, "request_received", expected),
    ]
    ids = set()
    for run, event, n in link:
        rows = run.by_event[event]
        if len(rows) != n:
            report.flag(run.label, event + "_count", rows[0] if rows else None, values=[n, len(rows)], gap=not rows)
        for r in rows:
            request = r.get("request_id")
            if not request:
                report.gap(run.label, "spawn_request_id_missing", r)
            else:
                ids.add(str(request))
            if r.get("origin") and r["origin"] != origin:
                report.flag(run.label, "spawn_request_origin", r, values=[origin, r["origin"]])
            for k, field in (("mob", "mob"), ("map", "level"), ("seed", "seed"), ("request_id", "request_id")):
                if field in case and k in r and str(r[k]) != str(case[field]):
                    report.flag(run.label, "spawn_request_payload", r, values=[field, case[field], r[k]])
    if len(ids) > 1:
        report.flag("host vs client", "spawn_request_id_mismatch", values=sorted(ids))
    for row in client.by_event["spawn_authorized"]:
        report.flag(client.label, "unauthorized_client_spawn", row)
    if host.by_event["spawn_authorized"]:
        decision = host.by_event["spawn_authorized"][0]
        for row in host.by_event["spawn_observed"]:
            if row["line"] < decision["line"]:
                report.flag(host.label, "unauthorized_early_spawn", row, decision)
        if (
            expected
            and host.by_event["request_received"]
            and host.by_event["request_received"][0]["line"] > decision["line"]
        ):
            report.flag(host.label, "authority_decision_before_request", decision)
    for field in ("start_clock_ms", "plan_sha256"):
        a, b = host.stats.get(field), client.stats.get(field)
        if a and b and a != b:
            report.flag("host vs client", "run_" + field + "_mismatch", values=[a, b])
    for r in client.by_event["spawn_link"]:
        other = next((v for v in host.by_event["spawn_link"] if v.get("index") == r.get("index")), None)
        if other and (r.get("enemy_id") != other.get("enemy_id") or r.get("placement") != other.get("placement")):
            report.flag(
                "host vs client", "spawn_link_identity", other, r, values=[other.get("enemy_id"), r.get("enemy_id")]
            )
    chain = [
        client.by_event["spawn_request"],
        host.by_event["request_received"],
        host.by_event["spawn_authorized"],
        client.by_event["spawn_approved"],
    ]
    times = [events[0] for events in chain if events and number(events[0].get("clock_ms"))]
    for a, b in zip(times, times[1:]):
        if a["clock_ms"] > b["clock_ms"]:
            report.flag("host vs client", "authority_order", a, b, values=[a["clock_ms"], b["clock_ms"]])


def case_path(root, case):
    key = case["key"]
    if not KEY.fullmatch(key) or (root / key).resolve().parent != root.resolve():
        raise ValueError(f"Unsafe case key {key!r}")
    return root / key


def load_plan(root):
    rows = meta(root / "manifest.json")["cases"]
    if not isinstance(rows, list) or not rows:
        raise ValueError("Nonempty cases array required")
    by_key = {}
    for row in rows:
        case_path(root, row)
        if row["key"] in by_key:
            raise ValueError(f"Duplicate case {row['key']}")
        by_key[row["key"]] = row
    return by_key


def compare_case(case_dir: Path, *, plan=None, ranks=None):
    case_dir = Path(case_dir).resolve()
    root = case_dir.parent
    if plan is None:
        plan = load_plan(root)
    data = plan[case_dir.name]
    counterpart = data if data.get("origin") == "host" else plan.get(data.get("baseline_key"))
    for entry in (data, counterpart):
        if entry and (case_path(root, entry) / "telemetry.zip").is_file():
            import archive

            archive.unpack(root / entry["key"])
        if counterpart is data:
            break
    tmp = case_dir / "mismatches.jsonl.tmp"
    with tmp.open("w", encoding="utf-8", newline="\n") as out:
        report = Report(data, out)
        if data.get("blocked"):
            report.gap("manifest", "blocked", {"file": "manifest.json"}, values=data["blocked"])
        runs = {}
        try:
            actual = meta(case_dir / "case.json")
        except (OSError, ValueError):
            actual = {}
        changed = [k for k in data if actual.get(k) != data.get(k)]
        if changed:
            report.gap("manifest", "case_identity", {"file": case_dir.name + "/case.json"}, values=changed)

        def add(label, role, src):
            run = Trace(root, src, role, report, label)
            runs[label] = run
            run.groups = effect_groups(run)
            return run

        host = add("host", "host", data)
        client = add("client", "client", data)
        if host.valid and client.valid:
            validate_authority(host, client, report)
        Diff(host, client, report).compare()
        same = (
            "mob",
            "evidence",
            "scenario",
            "group",
            "seed",
            "level",
            "site",
            "duration_ms",
            "interval_ms",
            "primary",
            "secondary",
            "request_id",
        )
        if not counterpart or counterpart.get("origin") != "host" or any(data.get(k) != counterpart.get(k) for k in same):
            report.gap("manifest", "baseline_or_pair_mismatch", {"file": "manifest.json"})
        else:
            baseline = add("baseline", "baseline", counterpart)
            Diff(baseline, host, report).compare()
            Diff(baseline, client, report).compare()
            if data["scenario"] == "mixed":
                report.gap("baseline", "singleplayer_mixed_limit", {"file": baseline.rel(baseline.path / "events.jsonl")})
            if data["origin"] == "client":
                for role, row in (("host", host), ("client", client)):
                    first = add("host_origin_" + role, role, counterpart)
                    if first.stats.get("seed_sha256") != row.stats.get("seed_sha256"):
                        report.gap("manifest", "seed_profile_changed", {"file": "manifest.json"}, subject=role)
                    Diff(first, row, report).compare()
            else:
                matches = [
                    c for c in plan.values() if c.get("baseline_key") == data["key"] and c.get("origin") == "client"
                ]
                if len(matches) != 1 or not (root / matches[0]["key"] / "client" / "result.json").is_file():
                    report.gap("manifest", "client_origin_missing", {"file": "manifest.json"})
        summary = report.summary(runs)
    details = case_dir / "mismatches.jsonl"
    if (case_dir / "telemetry.zip").is_file() and details.is_file() and not filecmp.cmp(tmp, details, shallow=False):
        summary["details"] = "reanalyzed-mismatches.jsonl"
    os.replace(tmp, case_dir / summary["details"])
    save(case_dir / "summary.json", summary)
    _rank(data,summary,ranks)
    return summary


def _rank(data,summary,ranks):
    if ranks is not None:
        for entry in summary["findings"]:
            ranks.append(
                dict(
                    key=data["key"],
                    mob=data["mob"],
                    scenario=data["scenario"],
                    group=data["group"],
                    origin=data["origin"],
                    file=data["key"] + "/" + summary["details"],
                    **entry,
                )
            )


def compare_round(round_dir: Path, *, reuse_archived=False):
    root = Path(round_dir).resolve()
    plan = load_plan(root)
    rows = []
    ranked = []
    counts = Counter()
    for key, data in plan.items():
        path = case_path(root, data)
        info = {k: data.get(k) for k in ("key", "mob", "name", "scenario", "group", "origin", "blocked")}
        if path.is_dir() and any((path / role).is_dir() for role in ("baseline", "host", "client")):
            if reuse_archived and (path/"telemetry.zip").is_file() and (path/"summary.json").is_file():
                summary = meta(path/"summary.json")
                _rank(data,summary,ranked)
            else:
                summary = compare_case(path, plan=plan, ranks=ranked)
            status = summary["status"]
            counts.update(summary["counts"])
            rows.append(
                dict(
                    info,
                    status=status,
                    summary=key + "/summary.json",
                    differences=summary["counts"].get("difference", 0),
                    gaps=summary["counts"].get("gap", 0),
                )
            )
        else:
            rows.append(dict(info, status="blocked" if data.get("blocked") else "unrun"))
    ranked.sort(key=priority)
    tmp = root / "ranked.jsonl.tmp"
    with tmp.open("w", encoding="utf-8", newline="\n") as f:
        for item in ranked:
            f.write(json.dumps(item, ensure_ascii=False, separators=(",", ":")) + "\n")
    os.replace(tmp, root / "ranked.jsonl")
    result = dict(
        planned=len(plan),
        status_counts=dict(Counter(x["status"] for x in rows)),
        counts=dict(sorted(counts.items())),
        tolerances=LIMIT,
        ranked="ranked.jsonl",
        cases=rows,
    )
    save(root / "index.json", result)
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("path", type=Path)
    p.add_argument("--case", action="store_true", help="Compare just one case directory")
    args = p.parse_args()
    if args.case:
        out = compare_case(args.path)
        print(out["status"], args.path / "summary.json")
    else:
        out = compare_round(args.path)
        print(out["status_counts"], args.path / "index.json")


if __name__ == "__main__":
    main()
