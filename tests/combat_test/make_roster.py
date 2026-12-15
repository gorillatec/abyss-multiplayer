"""Build the combat catalogue from verified retail exports. No game or network access."""
from __future__ import annotations

import argparse
import csv
import json
import math
import re
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
MAPS = "/Game/MadeInAbyss/Maps/"
POSE = ("x", "y", "z", "yaw")
CATEGORIES = {"gameplay", "candidate", "scripted"}
GATED = {"ordinary", "resident", "encounter"}
SPAWN_TYPES = GATED | {"fish", "local", "scripted", "party", "player", "unmapped"}
FIELDS = "mob stock_id name kind variant class_path mesh scope spawn site mixed_partner mixed_site reason role supporter_id rank behavior attacks event".split()
SITE = ("site mob level map map_key placement authority spawn_x spawn_y spawn_z yaw "
        "approach_x approach_y approach_z approach_yaw gate remote_gate proof "
        "spawner_x spawner_y spawner_z radius height gate_x gate_y gate_z gate_yaw "
        "remote_x remote_y remote_z remote_yaw spawn_verified approach_verified "
        "yaw_source campaign slot channel partner_site partner_proof gap_cm").split()


def table(file):
    with file.open(encoding="utf-8-sig", newline="") as f:
        return list(csv.DictReader(f))


def save(file, columns, rows):
    with file.open("w", encoding="utf-8", newline="") as f:
        w = csv.DictWriter(f, columns, lineterminator="\n", extrasaction="ignore")
        w.writeheader()
        w.writerows(rows)


def slug(text):
    return re.sub(r"[^a-z0-9_]+", "-", text.lower()).strip("-")


def map_key(package, level):
    # Same case folding and SDK map number as GameBridge::map_identity.
    h = 14695981039346656037
    for value in [*(MAPS + package).lower().encode("ascii"), level]:
        h = ((h ^ value) * 1099511628211) % (1 << 64)
    return str(h or 1)


def labels(inputs):
    audit = inputs["inventory"]
    graph = {r["actor_key"]: r for r in table(inputs["actors"])}
    catalog = {r["actor_key"]: r for r in table(inputs["creatures"] / "audit.csv")}
    events = {}
    for event in table(audit / "event-sites.csv"):
        if event["binding"] == "literal":
            events.setdefault(event["actor_key"], event["script"] + "#" + event["line"])
    result, excluded = {}, []
    for row in table(audit / "inventory.csv"):
        source, bp, role = row["actor_key"], row["class_path"], row["role"]
        detail = catalog.get(source, {})
        scope = detail.get("scope", row["scope"])
        if scope == "rare alternate":
            scope = "gameplay"
        graph_row = graph[source]
        if scope not in CATEGORIES or graph_row["abstract"] == "1" or not bp.startswith("/Game/"):
            excluded.append(row)
            continue
        if bp in result:
            # Amakagame's two body meshes belong to one runtime actor.
            if row["stock_id"] != "1030":
                raise ValueError(f"duplicate class: {bp}")
            excluded.append({**row, "reason": "Second component of the same Amakagame actor."})
            continue
        stock = row["stock_id"]
        if role in ("enemy", "fish", "wildlife"):
            mob = stock
            if scope != "gameplay" or row["variant"].endswith("Rock"):
                mob += "-" + slug(row["variant"])
        else:
            mob = slug(row["variant"])
        kind = detail.get("kind") or row["kind"] or role
        generated = bp.rsplit("/", 1)[-1].split(".")[0]
        result[bp] = dict(mob=mob, stock_id=stock, name=row["name"].strip(), kind=kind, role=role,
                          variant=generated, class_path=bp, mesh=row["mesh"], scope=scope,
                          supporter_id=row["supporter_id"], rank=row["rank"],
                          behavior=row["behavior_tree"], attacks=detail.get("attack_slots", ""),
                          event=events.get(source, ""))
    if len({r["mob"] for r in result.values()}) != len(result):
        raise ValueError("mob keys must be unique")
    return result, excluded


def cooked_actors(file):
    if not file.is_file():
        return {}
    data = json.loads(file.read_bytes())
    actors = {}
    for row in data:
        props = row.get("Properties", {})
        root = props.get("RootComponent") or {}
        path = root.get("ObjectPath", "") if isinstance(root, dict) else ""
        if not path.rsplit(".", 1)[-1].isdigit():
            continue
        transform = data[int(path.rsplit(".", 1)[-1])].get("Properties", {})
        point = transform.get("RelativeLocation")
        if not point:
            continue
        pos = tuple(round(point[k], 3) for k in "XYZ")
        yaw = round(transform.get("RelativeRotation", {}).get("Yaw", 0), 3)
        if transform.get("AttachParent"):
            # Only flat, unscaled fishing areas have a verified parent transform.
            if row["Type"] != "BP_SpawnFish_C":
                continue
            attachment = transform["AttachParent"]["ObjectPath"]
            parent = data[int(attachment.rsplit(".", 1)[1])]["Properties"]
            rot = parent.get("RelativeRotation", {})
            assert not (rot.get("Pitch") or rot.get("Roll") or parent.get("RelativeScale3D") or
                        parent.get("AttachParent") or transform.get("bAbsoluteLocation"))
            x, y, z = pos
            angle = math.radians(rot.get("Yaw", 0))
            origin = parent["RelativeLocation"]
            pos = tuple(round(v, 3) for v in (
                origin["X"] + x * math.cos(angle) - y * math.sin(angle),
                origin["Y"] + x * math.sin(angle) + y * math.cos(angle), origin["Z"] + z))
            yaw += rot.get("Yaw", 0)
        actors[row["Name"]] = (row["Type"], pos + (yaw,))
    return actors


def placements(inputs, labels):
    levels = {int(r["level"]): r for r in table(inputs["levels"])}
    maps = inputs["maps"]
    gates = {}
    for level, row in levels.items():
        starts = cooked_actors(maps / (row["package"] + ".umap.json"))
        gates[level] = {k: p for k, (t, p) in starts.items() if t == "PlayerStart"}
    pivots = {r["path"]: r for r in json.loads(inputs["pivots"].read_bytes())}
    raw = table(inputs["creatures"] / "placements.csv")
    for site in table(inputs["inventory"] / "placements.csv"):
        if site["route"] != "world class" or site["class_path"] not in labels:
            continue
        package, actor = site["source"].split(":", 1)
        placement = package + "." + package.rsplit("/", 1)[1] + ":PersistentLevel." + actor
        raw.append(dict(site, authority="scripted", channel="Class", actor=actor, placement=placement))
    by_path, positions = {}, {}
    keys = Counter()
    for r in sorted(raw, key=lambda x: (x["placement"], x.get("slot", ""))):
        bp, level = r["class_path"], int(r["map_id"] or 0)
        if bp not in labels or level not in levels:
            continue
        path = r["placement"]
        key = path, bp
        if key in by_path:
            continue  # Repeated choices in one spawn table are one placement/class.
        mob = labels[bp]["mob"]
        site = f"{level}-{slug(r['actor'])}-{mob}"
        keys[site] += 1
        if keys[site] > 1:
            site += f"-{keys[site]}"
        package = path.removeprefix(MAPS).split(".")[0]
        if package not in positions:
            positions[package] = cooked_actors(maps / (package + ".umap.json"))
        pivot = pivots.get(path, {})
        point = pivot.get("center") or positions[package].get(r["actor"], ("", ()))[1][:3]
        by_path[key] = dict(site=site, mob=mob, placement=path, level=level,
                            map=levels[level]["name"], map_key=map_key(levels[level]["package"], level),
                            authority=r["authority"], campaign=r.get("campaign", ""), channel=r["channel"],
                            slot=r.get("slot", ""), radius=pivot.get("radius"), height=pivot.get("height"),
                            spawn_verified=0, approach_verified=0, proof="placement",
                            **dict(zip(("spawner_x", "spawner_y", "spawner_z"), point)))
    # A player start is a context for a party summon, never an enemy spawner.
    for bp, mob in labels.items():
        if not (mob["role"] == "player" or mob["supporter_id"]):
            continue
        path = MAPS + "23/Map23.Map23:PersistentLevel.FromSt24_0"
        body = "player" if mob["role"] == "player" else "party"
        stage = dict(site="23-party-" + mob["mob"], mob=mob["mob"], placement=path,
                     level=23, map=levels[23]["name"], map_key=map_key(levels[23]["package"], 23),
                     authority=body, campaign="deep", channel="PlayerStart", gate="FromSt24_0",
                     spawn_verified=0, approach_verified=1, proof="gate:camera142party4/guest.log#35")
        set_pose(stage, "approach_", gates[23]["FromSt24_0"])
        by_path[path, bp] = stage
    return by_path, gates


def xyz(s):
    return tuple(float(v) for v in s.split(","))


def set_pose(row, prefix, p):
    fields = [prefix + axis for axis in POSE]
    if prefix == "spawn_":
        fields[-1] = "yaw"
    row.update(zip(fields, p))


def vector(row, prefix):
    try:
        return tuple(float(row[prefix + a]) for a in "xyz")
    except (KeyError, ValueError, TypeError):
        return ()


def bind_pose(row, actor, point, proof, preferred_gate=""):
    distance = math.dist(actor[:3], point[:3])
    if not 1 <= distance <= 1e5 or not all(map(math.isfinite, actor + point)):
        return
    yaw = math.degrees(math.atan2(point[1] - actor[1], point[0] - actor[0]))
    row.update(gap_cm=round(distance, 2), gate=preferred_gate, spawn_verified=1,
               approach_verified=1, proof=proof, yaw_source="native" if len(actor) == 4 else "face_target")
    set_pose(row, "spawn_", actor if len(actor) == 4 else (*actor, round(yaw, 3)))
    set_pose(row, "approach_", point if len(point) == 4 else (*point, round((yaw % 360) - 180, 3)))


def evidence(line):
    return dict(re.findall(r"(\w+)=(\S+)", line))


def field_samples(trials, logs, runs, sites):
    strict = defaultdict(set)
    for r in table(trials):
        if r["strict"] == "1":
            if r["profile"] not in {"desktop", "guest"}:
                raise ValueError("Unknown field trial profile")
            strict[(r["kit"], r["profile"])].add((r["actor"], r["source"], r["class_path"]))
    for (kit, role), ids in sorted(strict.items()):
        file = runs[logs[kit]] / (role + ".log")
        frames, starts = defaultdict(list), {}
        with file.open(encoding="utf-8-sig", errors="replace") as f:
            for line_no, line in enumerate(f, 1):
                if "FIELD event=" not in line or not any(k in line for k in
                        ("event=native ", "event=census ", "event=start ")):
                    continue
                e = evidence(line)
                visit = e["level"], e["gate"], e.get("visit")
                if e["event"] == "start":
                    starts[visit] = e["spot"].split(".")[-1]
                    continue
                if e["phase"] != "1":
                    continue
                frame = visit, e["elapsed"]
                if e["event"] == "native":
                    if (e["actor"], e["source"], e["class"]) in ids and e["bound"] == "1" and e["visible"] == "1":
                        frames[frame].append((e, line_no))
                elif e["ok"] == "1":
                    point = tuple(float(e[k]) for k in "xyz")
                    for found, line_id in frames.pop(frame, []):
                        row = sites.get((found["source"], found["class"]))
                        if row is None:
                            continue
                        position = xyz(found["xyz"])
                        distance = math.dist(point, position)
                        if distance > 40 and distance < row.get("gap_cm", math.inf):
                            bind_pose(row, position, point, f"field:{logs[kit]}/{role}.log#{line_id}",
                                      starts.get(visit, ""))


def paired_samples(paired, runs, sites):
    for run in paired:
        for role in ("guest", "desktop"):
            path = runs[run] / f"{role}.log"
            gates = {}
            for n, line in enumerate(path.read_text(encoding="utf8").splitlines(), 1):
                if not line.startswith("PAIR "):
                    continue
                event = evidence(line)
                if event["event"] == "gate":
                    gates[event["round"]] = event.get("gate") or event.get("start", "")
                if event["event"] != "choose" or "point" not in event:
                    continue
                variant = event.get("actor", "").split("_C_")[0]
                target = event.get("site", event.get("source"))
                # Older observations may omit the class. Only an unambiguous site can supply it.
                matches = [row for (placement, bp), row in sites.items()
                           if str(row["level"]) == event["level"] and target and placement.endswith("." + target)
                           and (not variant or bp.endswith("." + variant + "_C"))]
                if len(matches) != 1:
                    raise ValueError(f"Unresolved placement in {run}/{role} at line {n}")
                bind_pose(matches[0], xyz(event.get("center") or event["enemy"]), xyz(event["point"]),
                          f"pair:{run}/{role}.log#{n}", gates.get(event["round"], ""))


def choose(sites, gates, labels):
    by_mob, by_level = defaultdict(list), defaultdict(list)
    for row in sites.values():
        by_mob[row["mob"]].append(row)
        by_level[row["level"]].append(row)
        starts = gates[row["level"]]
        focus = vector(row, "spawn_") or vector(row, "spawner_") or vector(row, "approach_")
        if not focus and row["level"] == 1:
            # These two raids have no serialized root offset. Use a known map gate only.
            row["gate"] = "FromSt04_0"
            set_pose(row, "gate_", starts[row["gate"]])
        if not starts or not focus:
            continue
        order = sorted(starts, key=lambda k: (math.dist(starts[k][:3], focus), k))
        far = [k for k in order if math.dist(starts[k][:3], focus) >= 1000]
        recorded = row.get("gate", "")
        gate = recorded if recorded in far or row["authority"] in ("party", "player") else (far or order)[0]
        if row["authority"] == "fish":
            gate = order[0]
            row["gate_gap"] = math.dist(starts[gate][:3], focus)
            if row["level"] == 48 and gate == "FromSt49_0" and row["gate_gap"] <= 2400:
                # The two profiles visited this bank. No swimmer can be assigned a
                # specific position or spawner solely from its rendered mesh.
                row.update(approach_verified=1, proof="gate:fish142atshore1/guest.log#34")
                set_pose(row, "approach_", starts[gate])
        row["gate"] = gate
        set_pose(row, "gate_", starts[gate])
        other = [k for k in far if k != gate]
        if other:
            alt = "FromSt21_0" if row["level"] == 23 and "FromSt21_0" in other else other[-1]
            row["remote_gate"] = alt
            set_pose(row, "remote_", starts[alt])
    for level, group in by_level.items():
        eligible = [r for r in group if r["authority"] in GATED and r["spawn_verified"] and r.get("radius")]
        for row in eligible:
            approaches = []
            for other in eligible:
                if other["mob"] == row["mob"] or row["placement"] == other["placement"]:
                    continue
                p, q = vector(row, "spawner_"), vector(other, "spawner_")
                if not p or not q or math.dist(p[:2], q[:2]) > row["radius"] + other["radius"]:
                    continue
                if row["height"] and other["height"] and abs(p[2]-q[2]) > row["height"] + other["height"]:
                    continue
                d = math.dist(vector(row, "approach_"), vector(other, "spawn_"))
                if d <= 2000:
                    approaches.append((d > 800, not other["proof"].startswith("pair:"), d, other["site"], other))
            if approaches:
                best = min(approaches)[-1]
                row.update(partner_site=best["site"], partner_proof="candidate", mixed_partner=best["mob"])
    for mob in labels.values():
        ranked = by_mob[mob["mob"]]
        if ranked:
            def priority(r):
                return (not r["proof"].startswith("pair:spin142repeat"), not r["proof"].startswith("pair:"),
                        not r["approach_verified"], r["authority"] not in GATED, not r.get("gate"),
                        r.get("gap_cm", math.inf) > 900, not r.get("partner_site"),
                        r.get("gap_cm", r.get("gate_gap", math.inf)), r["site"])
            best = min(ranked, key=priority)
            reason = "Stock placement only"
            if best["spawn_verified"]:
                reason = "Native observation" if best["gap_cm"] <= 2000 else "Distant census, aggro unverified"
            if best["authority"] in ("player", "party"):
                reason = "Verified player start, SDK owns the party positions"
            if best["authority"] == "fish":
                reason = "Swimming actor, shoreline verified" if best["approach_verified"] else "Swimming actor, fishing area approach unverified"
            mob.update(site=best["site"], spawn=best["authority"], mixed_site=best.get("partner_site", ""),
                       mixed_partner=best.get("mixed_partner", ""), reason=reason)
        else:
            spawn = {"supporter": "party", "player": "player"}.get(mob["role"])
            reason = {"party": "No hired supporter ID", "scripted": "Event or owner required, no independent placement"}
            mob.update(spawn=spawn or ("scripted" if mob["scope"] == "scripted" else "unmapped"),
                       reason=reason.get(spawn or mob["scope"], "No world placement verified"))
        if mob["spawn"] == "local":
            mob["reason"] = "Campaign or local-only spawner"
        mob["reason"] = {
            "1070": "Encounter and QTE conditions",
            "1150": "Covered nest, breaking it may trigger a defeat sequence",
            "1190": "No positive stock spawn-table quota verified",
            "1202": "Timed raid, stock spawn prerequisites not met in prior runs",
            "1650": "Gated Ozen encounter on Map 19",
        }.get(mob["mob"], mob["reason"])


def check(path):
    mobs, rows, excluded = [table(path / name) for name in ("roster.csv", "sites.csv", "exclusions.csv")]
    data = {r["mob"]: r for r in mobs}
    sites = {r["site"]: r for r in rows}
    assert data and len(mobs) == len(data) == len(set(r["class_path"].lower() for r in mobs))
    assert sites and len(rows) == len(sites)
    for r in mobs:
        assert slug(r["mob"]) == r["mob"] and re.fullmatch(r"[a-z0-9][a-z0-9_-]*", r["mob"]), r
        assert r["class_path"].startswith("/Game/MadeInAbyss/")
        assert r["class_path"].endswith("_C") and r["spawn"] in SPAWN_TYPES
        if r["site"]:
            assert sites[r["site"]]["mob"] == r["mob"]
            assert sites[r["site"]]["authority"] == r["spawn"]
            assert sites[r["site"]]["partner_site"] == r["mixed_site"]
        assert bool(r["mixed_site"]) == bool(r["mixed_partner"])
        if r["mixed_site"]:
            assert sites[r["mixed_site"]]["mob"] == r["mixed_partner"]
    for row in rows:
        assert row["mob"] in data and row["placement"].startswith(MAPS) and ":PersistentLevel." in row["placement"]
        level = int(row["level"])
        assert row["placement"].startswith(MAPS + f"{level:02}/")
        assert row["map_key"] == map_key(f"{level:02}/Map{level:02}", level)
        assert row["authority"] in SPAWN_TYPES and row["proof"] and row["gate"]
        for p in ("spawn", "approach", "gate", "remote"):
            keys = [p + "_" + k for k in POSE]
            if p == "spawn":
                keys[-1] = "yaw"
            present = bool(row[keys[0]])
            assert all(bool(row[k]) == present for k in keys)
            if present:
                assert all(math.isfinite(float(row[k])) for k in keys)
            if p in ("spawn", "approach"):
                assert row[p+"_verified"] == str(int(present))
                if present:
                    assert abs(float(row[keys[-1]])) <= 360
            elif present:
                # The plan passes named starts to Unreal. Their raw asset rotators
                # include extra turns (e.g. Map 42), unlike the bounded wire poses.
                gate = row["gate" if p == "gate" else "remote_gate"]
                assert re.fullmatch(r"[a-zA-Z0-9_]+", gate), gate
        if row["spawn_verified"] == "1":
            distance = math.dist(vector(row, "spawn_"), vector(row, "approach_"))
            assert abs(distance - float(row["gap_cm"])) < .01, row["site"]
        assert bool(row["remote_gate"]) == bool(row["remote_x"])
        assert row["gate"] != row["remote_gate"]
        if row["partner_site"]:
            other = sites[row["partner_site"]]
            assert other["level"] == row["level"] and other["mob"] != row["mob"]
            assert math.dist(vector(row, "approach_"), vector(other, "spawn_")) <= 2000
    included = {r["class_path"] for r in mobs}
    assert all(r["reason"] and (r["class_path"] not in included or
               r["reason"].startswith("Second component")) for r in excluded)
    print(f"{len(mobs)} classes, {len(rows)} sites, {len(excluded)} exclusions")
    print("Primary routes", dict(Counter(r["spawn"] for r in mobs)))
    print("Classes with observed origin", len({r["mob"] for r in rows if r["spawn_verified"] == "1"}))
    print("Classes with recorded player positions", len({r["mob"] for r in rows if r["approach_verified"] == "1"}))
    print("Classes with a mixed candidate", sum(bool(r["mixed_site"]) for r in mobs))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence", type=Path, help="Private catalogue input manifest or its directory")
    parser.add_argument("--out", type=Path, default=HERE)
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run without Python optimization")
    if args.evidence:
        file = args.evidence
        if file.is_dir():
            file /= "combat-evidence.local.json"
        data = json.loads(file.read_bytes())
        inputs = {key: file.parent / data[key] for key in
                  ("inventory", "actors", "creatures", "levels", "maps", "pivots", "trials")}
        # Proof columns contain public run labels only. Actual locations stay in this manifest.
        aliases = set(data["field"].values()) | set(data["paired"])
        if not all(re.fullmatch(r"[a-zA-Z0-9_-]+", run) for run in aliases):
            parser.error("Run labels must contain only letters, digits, underscores and hyphens")
        runs = {run: file.parent / data.get("runs", {}).get(run, run) for run in aliases}
        catalog, exclusions = labels(inputs)
        sites, gates = placements(inputs, catalog)
        field_samples(inputs["trials"], data["field"], runs, sites)
        paired_samples(data["paired"], runs, sites)
        choose(sites, gates, catalog)
        args.out.mkdir(parents=True, exist_ok=True)
        save(args.out / "roster.csv", FIELDS, sorted(catalog.values(), key=lambda r:r["mob"]))
        save(args.out / "sites.csv", SITE, sorted(sites.values(), key=lambda r:r["site"]))
        save(args.out / "exclusions.csv", "role stock_id name variant class_path scope reason".split(), exclusions)
    check(args.out)
