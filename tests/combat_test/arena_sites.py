"""Plan shared and independent fights from the combat and spawner catalogues.

catalog_dir, if supplied, contains roster.csv, sites.csv and map-spawners.csv.
A plan is a candidate. The driver must confirm native readiness, floor,
ownership, actor identity and separation on the loaded map.
"""
from collections import defaultdict
import hashlib
from itertools import combinations
import math
from pathlib import Path
import random
import re

import plan
from make_roster import SITE, map_key


ENEMIES = r"/Game/MadeInAbyss/Enemies/(?:[A-Za-z0-9_]+/)*"
# Positive slots across all rows of the three production SpawnTableData
# schedules. In DT_FrogSpawn3, slot 0 has quotas 0, 0 and 0.
TABLE_SLOTS = {"DT_FrogSpawn3": (1, 2), "DT_ChouSpawn": (0,), "DT_ChouSpawnForMap33": (0,)}


def _route(mob, site, audit):
    """Return the native prerequisite. A resident never authorizes a queue."""
    if not audit or not (
        mob["kind"] in ("enemy_fauna", "plant_hazard") and mob["scope"] == "gameplay"
        and not mob["supporter_id"]
        and re.fullmatch(ENEMIES + r"([A-Za-z0-9_]+)\.\1_C", mob["class_path"])
        and len(mob["mesh"]) <= 128 and "/Meshes/" in mob["mesh"]
        and re.fullmatch(ENEMIES + r"([A-Za-z0-9_]+)\.\1", mob["mesh"], re.ASCII | re.I)
        and site["authority"] == audit["authority"] in ("ordinary", "resident", "encounter")
        and site["campaign"] == audit["campaign"] in ("same", "Deep")
        and site["level"] == audit["map_id"] and audit["path_kind"] == "ambient"
        and audit["battle"] == "0" and not audit["event_no"]
    ):
        return
    cls, parent = audit["stock_class"], audit["parent"]
    simple = cls == "BP_SpawnSimple_C" and parent == "MIASpawnSimple"
    reinforce = (cls == "BP_SpawnReinforce_C" and parent == "MIASpawnReinforce"
                 and audit["refill_conditions"] == audit["refill_num"] == "0")
    choices = audit["creature_classes"].split("|")
    if str(len(choices)) != audit["slots"]:
        return
    if site["channel"] == "RareEnemy":
        # The rare replacement lives beside SpawnEnemies, outside its slots.
        # Never treat the common enemy as a successful rare roll.
        if not (reinforce and site["authority"] == "ordinary" and audit["source"] == "SpawnEnemies"
                and len(choices) == 1 and choices[0].endswith(".BP_1180Fuchiitachi_C")
                and mob["class_path"].endswith(".BP_1250Fuchiitachi_C")):
            return
    else:
        if not (site["channel"] == audit["source"] in ("SpawnEnemies", "Blueprint default")
                and site["slot"].isdigit() and int(site["slot"]) < len(choices)
                and choices[int(site["slot"])] == mob["class_path"]):
            return

    if site["authority"] == "resident":
        kind = audit["resident_kind"]
        if len(choices) != 1 or kind not in ("simple", "reinforcement", "blueprint", "kassho", "qte"):
            return
        if kind == "qte":
            if site["campaign"] == "Deep" and audit["qte"]:
                return "Tracked roaming resident outside a QTE"
        elif not audit["qte"]:
            return "Existing covered resident only" if kind == "kassho" else "Existing native resident only"
        return
    if site["authority"] == "encounter":
        if (simple and len(choices) == 1 and site["campaign"] == "Deep" and audit["qte"]
                and audit["invoke"] == "1" and mob["class_path"].endswith(".BP_1070Gokouge_C")):
            return "Natural Deep encounter outside a QTE"
        return
    if (mob["event"] or audit["path_flags_match"] != "1" or audit["invoke"] != "0"
            or audit["stop_random"] not in ("", "0") or audit["qte"]):
        return
    if cls == "BP_SpawnFromTable_C" and parent == "MIASpawnFromTable" and audit["row_struct"] == "SpawnTableData":
        table = audit["table"].rsplit(".", 1)[-1]
        if (audit["table"] == f"/Game/MadeInAbyss/Core/AI/Spawner/{table}.{table}"
                and int(site["slot"]) in TABLE_SLOTS.get(table, ())):
            return f"Natural {table} slot {site['slot']}"
        return
    if len(choices) != 1:
        return
    if cls.startswith("BP_SpawnRaid_") and parent == "BP_SpawnRaidEnemyBase_C":
        return "Natural raid schedule and ground check"
    if site["channel"] == "RareEnemy":
        return "Natural RareEnemy replacement"
    if site["channel"] == "SpawnEnemies" and (simple or reinforce or (
            cls == "BP_SpawnBakuhaShokubutu_C" and parent == "BP_SpawnSimple_C" and site["level"] == "8")):
        return "Native queue"


def _xyz(site, prefix):
    return tuple(float(site[f"{prefix}_{axis}"]) for axis in "xyz")


def _prepare(mob, site, audit):
    route = _route(mob, site, audit)
    if not route or not site["gate"]:
        return
    level = int(site["level"])
    if not (1 <= level <= 50 and level not in (27, 36)
            and site["map_key"] == map_key(f"{level:02d}/Map{level:02d}", level)
            and site["placement"].startswith(f"/Game/MadeInAbyss/Maps/{level:02d}/")
            and ":PersistentLevel." in site["placement"]):
        return
    radius, height = float(site["radius"]), float(site["height"])
    if not (135 <= radius < math.inf and 0 < height < math.inf):
        return
    observed = site["spawn_verified"] == site["approach_verified"] == "1"
    if observed:
        spawn, approach = _xyz(site, "spawn"), _xyz(site, "approach")
        distance = math.dist(spawn, approach)
        if not (site["proof"].startswith(("field:", "pair:")) and 1 <= distance <= 1e5
                and abs(distance - float(site["gap_cm"])) <= .01
                and all(abs(float(site[k])) <= 360 for k in ("yaw", "approach_yaw"))):
            return
    elif not (site["proof"] == "placement" and site["spawn_verified"] == site["approach_verified"] == "0"):
        return
    point = "spawner"
    if not site["spawner_x"]:
        if not (observed and site["authority"] == "resident"):
            return
        point = "spawn"  # Some wall crawlers lack an authored pivot in the export.
    center = _xyz(site, point)
    if not all(map(math.isfinite, center)):
        return
    row = {key: site[key] for key in SITE}
    row.update(spawn=site["authority"], spawner_type=audit["stock_class"], requirement=route,
               reference=point, projection_required=False)
    if not (observed and point == "spawner" and distance <= 550
            and math.dist(spawn[:2], approach[:2]) >= 135
            and all(math.dist(p[:2], center[:2]) <= radius and abs(p[2] - center[2]) <= height
                    for p in (spawn, approach))):
        # A zero approach tells the probe to require projection and a live
        # landing check. The reference center is never a measured player pose.
        if not any(center):
            return
        row.update(projection_required=True, observed_gap_cm=row["gap_cm"], gap_cm="",
                   spawn_verified="0" if point == "spawner" else "1", approach_verified="0",
                   yaw="0", yaw_source="projection", approach_yaw="")
        for axis in "xyz":
            row["spawn_" + axis] = site[point + "_" + axis]
            row["approach_" + axis] = ""
    return {**mob, **row}


def _spacing(a, b):
    # A measured wall-crawler position can only estimate its territory.
    def positions(site):
        return ("spawn",) if site["projection_required"] else ("spawn", "approach")
    centers = math.dist(_xyz(a, a["reference"])[:2], _xyz(b, b["reference"])[:2])
    cross = min(math.dist(_xyz(a, p)[:2], _xyz(b, q)[:2]) for p in positions(a) for q in positions(b))
    return centers - float(a["radius"]) - float(b["radius"]), cross


def _score(*sites):
    # Prefer observed approaches and conventional queues over conditional routes.
    return (sum(not s["projection_required"] for s in sites),
            sum(s["requirement"] == "Native queue" for s in sites),
            sum(s["proof"].startswith("pair:") for s in sites),
            sum(s["proof"].startswith("field:") for s in sites),
            sum(bool(s["remote_gate"]) for s in sites),
            -max(float(s["gap_cm"] or s.get("observed_gap_cm") or 1e6) for s in sites))


def _blocked(item, locations, audits):
    if not locations:
        return item["reason"] or "No independent placement"
    if item["spawn"] == "local":
        return "Campaign-only sublevel outside multiplayer ownership"
    if item["scope"] == "scripted":
        return "Scripted world actor without an independent spawner"
    if item["spawn"] == "encounter" and item["kind"] == "non_animal":
        return item["reason"] + " requires a live event resident"
    if any(x["slot"] == "0" and audits.get(x["placement"], {}).get("table", "").endswith(".DT_FrogSpawn3")
           for x in locations):
        return "DT_FrogSpawn3 slot 0 has zero quota in every row"
    return "No supported stock source with a usable position and gate"


def _catalog(catalog_dir):
    root = plan.ROOT if catalog_dir is None else Path(catalog_dir).resolve()
    audit = root.parent / "animal-audit" if catalog_dir is None else root
    roster = plan.read(root / "roster.csv", "mob")
    sites = plan.read(root / "sites.csv", "site")
    spawners = plan.read(audit / "map-spawners.csv", "placement")
    locations = defaultdict(list)
    for site in sites.values():
        locations[site["mob"]].append(site)
    shared, separate, report = {}, {}, {}
    for mob, item in sorted(roster.items()):
        if item["role"] != "enemy":
            continue
        rows = locations[mob]
        usable = [s for x in rows if (s := _prepare(item, x, spawners.get(x["placement"])))]
        usable.sort(key=lambda s: s["site"])
        best = None
        widest = None
        for a, b in combinations(usable, 2):
            if a["map_key"] != b["map_key"] or a["placement"] == b["placement"]:
                continue
            gap, cross = _spacing(a, b)
            if widest is None or gap > widest[0]:
                widest = (gap, cross)
            if gap < 1000 or cross < 2000:
                continue
            wide = gap >= 3000 and cross >= 4000
            score = (wide, 0 if wide else gap, _score(a, b), gap)
            if best is None or score > best:
                if a["projection_required"] and not b["projection_required"]:
                    a, b = b, a
                best, separate[mob] = score, (a, b)
        if usable:
            # Preserve the same primary when comparing both arrangements.
            primary = separate[mob][0] if mob in separate else max(usable, key=_score)
            shared[mob] = (primary, {})
        joined_reason = "" if usable else _blocked(item, rows, spawners)
        separate_reason = joined_reason
        if usable and mob not in separate:
            if widest is None:
                separate_reason = "No second eligible placement on the same map"
            else:
                gap, cross = widest
                separate_reason = (f"Best territory clearance {gap:.0f} cm, contact spacing {cross:.0f} cm"
                                   " (minimum 1000 and 2000 cm)")
        selected = separate.get(mob) or shared.get(mob, ())
        report[mob] = dict(name=item["name"], class_path=item["class_path"], sites=len(rows),
                           observed=sum(s["spawn_verified"] == "1" for s in rows), eligible=len(usable),
                           joined=[shared[mob][0]["site"]] if usable else [],
                           separate=[s["site"] for s in separate.get(mob, ())],
                           requirements=[s["requirement"] for s in selected if s],
                           projected=[s["site"] for s in selected if s and s["projection_required"]],
                           reduced_spacing=bool(best and not best[0]), joined_reason=joined_reason,
                           separate_reason=separate_reason, reason=joined_reason or separate_reason)
    return shared, separate, report


def coverage(catalog_dir=None):
    """Account for every enemy, including unsupported layouts and their reasons."""
    return _catalog(catalog_dir)[2]


def available(catalog_dir=None, *, joined=False):
    """Return {mob: (primary, secondary)}. Joined cases have an empty secondary."""
    shared, separate, _ = _catalog(catalog_dir)
    return shared if joined else separate


def _select(pairs, mobs, count, seed):
    if count is not None:
        if mobs is not None or not 1 <= count <= len(pairs):
            raise ValueError(f"Choose explicit enemies or a random count of 1 to {len(pairs)}")
        return random.Random(seed).sample(list(pairs), count)
    if mobs is None:
        return list(pairs)
    selected = []
    for query in mobs:
        matches = []
        for key, (site, _) in pairs.items():
            path = site["class_path"]
            name = path.rsplit(".", 1)[-1]
            if query in (key, path, name, name.removesuffix("_C"), site["name"]):
                matches.append(key)
        if len(matches) != 1:
            raise ValueError(f"{query!r} must match one eligible enemy with native placements for this mode")
        if matches[0] not in selected:
            selected.append(matches[0])
    return selected


def build(stamp, mobs=None, *, count=None, seed=145, party=False, joined=False,
          duration_ms=15000, interval_ms=1000, catalog_dir=None):
    """Build one paired test per requested class, or sample classes without replacement."""
    if not (0 <= seed <= 0xffffffff and 3000 <= duration_ms <= 180000 and 125 <= interval_ms <= 10000):
        raise ValueError("Invalid arena seed, duration or sample interval")
    pairs = available(catalog_dir, joined=joined)
    scenario = "arena_party" if party else "arena"
    group = "solo" if joined else "mixed"
    cases = []
    for mob in _select(pairs, mobs, count, seed):
        a, b = pairs[mob]
        key = f"{stamp}_{mob}_{scenario}_{group}_host"
        if not re.fullmatch("[A-Za-z0-9][A-Za-z0-9_-]{0,77}", key):
            raise ValueError("Invalid arena case basename")
        stable = f"{mob}:{scenario}:{group}:{seed}:{a['site']}:{b.get('site', '')}"
        request = int(hashlib.sha256(stable.encode()).hexdigest()[:8], 16) or 1
        case = dict(key=key, baseline_key=key, mob=mob, name=a["name"], stock_id=int(a["stock_id"] or 0),
                    scenario=scenario, group=group, origin="host", level=int(a["level"]),
                    seed=seed, engine_seed=0, duration_ms=duration_ms, interval_ms=interval_ms,
                    site=a["site"], evidence="telemetry", request_id=request, blocked="",
                    primary=a, secondary=b)
        if b:
            gap, cross = _spacing(a, b)
            case.update(territory_gap_cm=round(gap, 2), min_cross_cm=round(cross, 2),
                        reduced_spacing=gap < 3000 or cross < 4000)
        plan.line(case)
        cases.append(case)
    if not cases:
        raise ValueError("No eligible arena encounters")
    return cases
