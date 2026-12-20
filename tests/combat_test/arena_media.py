"""Compare independent engine observations in two arena processes.

An alignment is one-to-one by bound actor, exact asset and observed time.
No shared action serial, audible output or pixels are inferred. Scores compare
counts, matched events, and timing separately. Missing evidence stays null.
"""
import json
import math
from bisect import bisect_left, bisect_right
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from statistics import fmean


TOLERANCE = 150
ALIGN_MS = 1000


def number(v):
    return type(v) in (int, float) and math.isfinite(v) and v >= 0


def read(path, role, flags):
    try:
        with path.open(encoding="utf-8-sig") as stream:
            for line in stream:
                row = json.loads(line)
                if row["role"] != role or not number(row["t_ms"]):
                    raise ValueError
                yield row
    except (OSError, KeyError, TypeError, ValueError):
        flags.add(f"{role}.{path.stem}_incomplete")


class Recording:
    def __init__(self, root, role, flags):
        self.role = role
        self.key = self.digest = self.start = self.end = None
        self.links = defaultdict(set)
        self.motion = defaultdict(list)
        self.effects = defaultdict(list)
        self.coverage = {}
        self.unattributed = defaultdict(int)
        for r in read(root / role / "events.jsonl", role, flags):
            ev = r.get("event")
            if ev == "case":
                self.key, self.digest = r.get("key"), r.get("plan_sha256")
            elif ev == "start":
                self.start = r.get("scheduled_ms")
            elif ev == "end":
                self.end = r["t_ms"]
            elif ev == "spawn_link" and r.get("index") in (0, 1):
                self.links[r["index"]].add((r.get("actor_id"), r.get("enemy_id")))
            elif ev == "motion" and r.get("run_phase") == "active" and r.get("id"):
                self.motion[r["id"]].append(r)
            elif ev in ("host_authority_violation", "incomplete"):
                flags.add(role + "." + ev)
        for r in read(root / role / "effects.jsonl", role, flags):
            if r.get("event") == "coverage":
                self.coverage = r
            elif (r.get("run_phase") == "active" and r.get("kind") in ("audio", "particle")
                  and r.get("event") in ("present", "spawn", "sample", "stop") and r.get("basis") != "dispatch_only"):
                if r.get("source") in self.motion:
                    self.effects[r["source"], r["kind"]].append(r)
                elif not r.get("source") and r["event"] == "spawn":
                    self.unattributed[r["kind"]] += 1
        self.finished = number(self.end) and not any(role + "." + s in flags for s in
                                                    ("events_incomplete", "incomplete", "host_authority_violation"))
        self.fx_finished = self.finished and role + ".effects_incomplete" not in flags

    def enemy(self, i):
        if len(self.links[i]) != 1:
            return None
        actor, net = next(iter(self.links[i]))
        if not actor or not net or not self.motion.get(actor):
            return None
        if any(a == actor or n == net for j, links in self.links.items() if j != i for a, n in links):
            return None
        guest = self.role == "client"
        for r in self.motion[actor]:
            if (r.get("focus_index") != i or r.get("net_id") != net or r.get("team") != "enemy"
                    or r.get("source") != ("replica" if guest else "native")
                    or (guest and r.get("actor_bound") is not True)):
                return None
        return actor, net

    def participant(self, team):
        kind = "companion" if team.endswith("_companion") else "player"
        # In combat both supporters run on the host. The guest's original
        # companion is suspended while its loan is displayed as a replica.
        authority = "host" if kind == "companion" else team
        source = "native" if authority == self.role else "replica"
        matches = {(actor, r.get("stock_id")) for actor, rows in self.motion.items() for r in rows
                   if r.get("team") == team and r.get("type") == kind and r.get("source") == source
                   and r.get("hidden") is False and r.get("mesh_visible") is True}
        return next(iter(matches)) if len(matches) == 1 else None


@dataclass
class Track:
    asset: str
    start: int
    onset: bool = True
    duration: int | None = None
    rendered: bool | None = None
    visible: bool | None = None
    playing: bool | None = None
    emitting: bool | None = None
    switches: tuple = ()
    phases: list = field(default_factory=list)

    def observe(self, row):
        if isinstance(row.get("rendered"), bool):
            self.rendered = self.rendered or row["rendered"]
        if isinstance(row.get("hidden"), bool) and isinstance(row.get("mesh_visible"), bool):
            self.visible = self.visible or (not row["hidden"] and row["mesh_visible"])
        if number(row.get("particle_count")):
            self.emitting = self.emitting or row["particle_count"] > 0
        if isinstance(row.get("anim_playing"), bool):
            self.playing = self.playing or row["anim_playing"]
        if number(row.get("sequence_seconds")):
            self.phases.append((row["t_ms"], row["sequence_seconds"]))

    @property
    def advancing(self):
        if len(self.phases) >= 2:
            return any(b > a + .001 for (_, a), (_, b) in zip(self.phases, self.phases[1:]))


def animation(rec, actor):
    tracks, current = [], None
    previous, previous_id = 0, None
    covered = rec.finished
    for row in rec.motion[actor]:
        t, asset, instance = row["t_ms"], row.get("sequence_path"), row.get("anim_instance")
        bound = instance and row.get("anim_bound") is True
        if not bound or t - previous > TOLERANCE or (not asset and row.get("anim_playing") is not False):
            covered = False
        if not bound:
            asset = None
        phase = row.get("sequence_seconds")
        reset = current and current.phases and number(phase) and phase + .08 < current.phases[-1][1]
        if current and (current.asset != asset or reset or instance != previous_id):
            if bound and current.onset and t - previous <= TOLERANCE:
                current.duration = t - current.start
            current = None
        if asset:
            if current is None:
                current = Track(asset, t, onset=previous_id is not None)
                tracks.append(current)
            current.observe(row)
        previous, previous_id = t, instance
    # A replica can be driven by explicit seeks while IsPlaying is false.
    # A selected but frozen sequence, by itself, does not prove animation.
    if any(x.playing is None and x.advancing is None for x in tracks):
        covered = False
    return [x for x in tracks if x.playing or x.advancing], bool(covered and rec.end - previous <= TOLERANCE)


def effects(rec, actor, kind, focus):
    cov = rec.coverage
    first, last, gap = (cov.get(k) for k in ("first_active_ms", "last_active_ms", "max_active_gap_ms"))
    covered = (rec.fx_finished and cov.get("scope") == "world" and (cov.get("active_scans") or 0) > 1
               and all(number(v) for v in (first, last, gap)) and first <= last
               and max(first, rec.end - last, gap) <= TOLERANCE
               and all(cov.get(k) == 0 for k in ("dropped", "overflow", kind + "_unknown")))
    tracks = {}
    for row in rec.effects[actor, kind]:
        uid, component, asset = row.get("id"), row.get("component"), row.get("type")
        if (not uid or not component or not asset or row.get("focus_index") != focus
                or row.get("source_basis") not in ("attachment", "owner", "instigator", "ref_enemy")):
            covered = False
            continue
        key = uid, component, asset
        if row["event"] == "stop":
            if key in tracks and tracks[key].onset and number(row.get("duration_ms")):
                tracks[key].duration = row["duration_ms"]
            continue
        live = row.get("playing" if kind == "audio" else "active")
        if live is None:
            covered = False
        if live is not True:
            continue
        if key not in tracks:
            tracks[key] = Track(asset, row["t_ms"], onset=row["event"] == "spawn")
        if kind == "audio" and row.get("audio_int_params"):
            params = tuple(sorted((name, value) for name, value in row["audio_int_params"]))
            if tracks[key].switches and tracks[key].switches != params:
                covered = False
            tracks[key].switches = params
        tracks[key].observe(row)
    return list(tracks.values()), bool(covered)


def align(left, right, limit):
    """Nearest eligible observation first. Never reuse a client or host event."""
    times = [t for t, _ in right]
    candidates = [(abs(t-times[j]), i, j) for i, (t, key) in enumerate(left)
                  for j in range(bisect_left(times, t-limit), bisect_right(times, t+limit)) if key == right[j][1]]
    used_a, used_b = set(), set()
    for _, i, j in sorted(candidates):
        if i not in used_a and j not in used_b:
            used_a.add(i)
            used_b.add(j)
            yield i, j


def compare(kind, a, b):
    (host, hc), (client, cc) = a, b
    # One SoundCue bank can select many clips. An unreadable switch for a
    # known bank leaves that event unverified. Other assets remain comparable.
    unknown = 0
    if kind == "audio":
        banks = {x.asset for x in host + client if x.switches}
        def known(rows):
            return [x for x in rows if x.switches or x.asset not in banks]
        filtered = known(host), known(client)
        unknown = len(host)+len(client)-sum(map(len, filtered))
        hc, cc = hc and len(host)==len(filtered[0]), cc and len(client)==len(filtered[1])
        host, client = filtered
    full = hc and cc
    def keys(rows):
        return [(x.start, (x.asset, x.switches, x.onset)) for x in rows]
    links = list(align(keys(host), keys(client), ALIGN_MS))
    pairs = [(host[i], client[j]) for i, j in links]
    drift = [abs(x.start - y.start) for x, y in pairs if x.onset and y.onset]
    def score(values):
        return round(10 * fmean(TOLERANCE / max(TOLERANCE, v) for v in values), 2) if values else None
    n, m, k = len(host), len(client), len(pairs)
    # An incomplete trace may still have paired positive observations. An
    # apparent zero in an incomplete trace cannot establish asymmetry.
    comparable = (full and n+m) or (n and m)
    scores = dict(count=round(10 * min(n, m) / max(n, m), 2) if comparable else None,
                  events=round(20 * k / (n+m), 2) if comparable else None,
                  timing=score(drift),
                  duration=score([abs(x.duration-y.duration) for x, y in pairs
                                  if number(x.duration) and number(y.duration)]))
    out = dict(host=n if n or hc else None, client=m if m or cc else None, covered=[hc, cc],
               matched=k, missing=n-k if full else None, extra=m-k if full else None,
               late=sum(d > TOLERANCE for d in drift), max_drift_ms=max(drift, default=None),
               similarity_10=scores)
    if unknown:
        out["unknown_cue_events"] = unknown
    examples = []
    for side, rows in enumerate((host, client)):
        matched = {pair[side] for pair in links}
        unmatched = [r for i, r in enumerate(rows) if i not in matched]
        out.setdefault("duplicate_candidates", []).append(sum(
            any(other.asset == r.asset and abs(other.start-r.start) <= 50 and other is not r for other in rows)
            for r in unmatched))
        for r in unmatched[:2]:
            examples.append(dict(asset=r.asset, host_ms=None if side else r.start,
                                 client_ms=r.start if side else None))
    examples.extend(dict(asset=x.asset, host_ms=x.start, client_ms=y.start)
                    for x, y in pairs if abs(x.start-y.start) > TOLERANCE)
    if examples:
        out["examples"] = examples[:4]
    fields = {"animation": ("playing", "advancing", "visible", "rendered"), "particle": ("emitting", "rendered")}
    for key in fields.get(kind, ()):
        values = [(getattr(x, key), getattr(y, key)) for x, y in pairs]
        known = [(x, y) for x, y in values if x is not None and y is not None and (x or y)]
        out[key] = [sum(getattr(x, key) is True for x in rows) if any(getattr(x, key) is not None for x in rows)
                    else None for rows in (host, client)]
        scores[key] = round(10 * fmean(x == y for x, y in known), 2) if known else None
    if kind == "animation":
        phase = []
        for x, y in pairs:
            stamps = [[(t, None) for t, _ in r.phases] for r in (x, y)]
            for i, j in align(*stamps, TOLERANCE):
                phase.append(1000 * abs(x.phases[i][1] - y.phases[j][1]))
        out["phase_samples"] = len(phase)
        scores["phase"] = score(phase)
    return out


def report(case_dir):
    flags = set()
    host, client = [Recording(Path(case_dir), role, flags) for role in ("host", "client")]
    result = dict(basis="Actor and asset alignment within 1 s. Engine readbacks only.",
                  focus={}, participants={}, unattributed=[dict(r.unattributed) for r in (host, client)])
    def subject(left, right, index):
        data = {}
        for kind in ("animation", "audio", "particle"):
            evidence = [animation(rec, actor) if kind == "animation" else effects(rec, actor, kind, index)
                        for rec, actor in ((host, left), (client, right))]
            data[kind] = compare(kind, *evidence)
            for role, complete in zip(("host", "client"), data[kind]["covered"]):
                if not complete:
                    flags.add(f"{role}.{kind}_partial")
        return data
    if (not host.key or not number(host.start)
            or (host.key, host.digest, host.start) != (client.key, client.digest, client.start)):
        flags.add("pair_identity_mismatch")
    else:
        for i in sorted(host.links.keys() | client.links.keys()):
            a, b = host.enemy(i), client.enemy(i)
            if not a or not b or a[1] != b[1]:
                flags.add(f"focus{i}.identity_unverified")
            else:
                result["focus"][str(i)] = dict(net_id=a[1], **subject(a[0], b[0], i))
        for role in ("host", "client", "host_companion", "client_companion"):
            a, b = host.participant(role), client.participant(role)
            if a and b and (not role.endswith("_companion") or (a[1] and a[1] == b[1])):
                result["participants"][role] = subject(a[0], b[0], None)
    if not result["focus"]:
        flags.add("no_bound_enemies")
    return dict(flags=sorted(flags), **result)
