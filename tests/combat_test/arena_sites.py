"""Select a shared encounter or two observed encounters of one class on one map.

The default roster and sites use the adjacent animal-audit/map-spawners.csv.
A local catalogue is a directory containing all three CSVs in those formats.
The native driver must still check both live spawners, floors and targets.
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


def _ordinary(mob, site, audit):
    if not audit or not mob or not (
        mob["kind"] == "enemy_fauna" and mob["role"] == "enemy" and mob["scope"] == "gameplay"
        and not mob["event"] and not mob["supporter_id"]
        and re.fullmatch(ENEMIES + r"([A-Za-z0-9_]+)\.\1_C", mob["class_path"])
        and len(mob["mesh"]) <= 128 and "/Meshes/" in mob["mesh"]
        and re.fullmatch(ENEMIES + r"([A-Za-z0-9_]+)\.\1", mob["mesh"], re.ASCII | re.I)
        and site["authority"] == audit["authority"] == "ordinary"
        and site["campaign"] == audit["campaign"] in ("same", "deep")
        and site["level"] == audit["map_id"] and site["slot"] == "0"
        and site["channel"] == audit["source"] == "SpawnEnemies" and audit["slots"] == "1"
        and audit["creature_classes"] == mob["class_path"]
        and audit["path_kind"] == "ambient" and audit["path_flags_match"] == "1"
        and audit["invoke"] == audit["battle"] == "0" and audit["stop_random"] in ("", "0")
        and not audit["qte"] and not audit["event_no"]
    ):
        return False
    if audit["stock_class"] == "BP_SpawnSimple_C":
        return audit["parent"] == "MIASpawnSimple"
    return (audit["stock_class"] == "BP_SpawnReinforce_C" and audit["parent"] == "MIASpawnReinforce"
            and audit["refill_conditions"] == audit["refill_num"] == "0")


def _xyz(site, prefix):
    return tuple(float(site[f"{prefix}_{axis}"]) for axis in "xyz")


def _observed(site):
    if not (site["spawn_verified"] == site["approach_verified"] == "1"
            and site["proof"].startswith(("field:", "pair:")) and site["gate"]):
        return False
    level = int(site["level"])
    if not (1 <= level <= 50 and level not in (27, 36)
            and site["map_key"] == map_key(f"{level:02d}/Map{level:02d}", level)
            and site["placement"].startswith(f"/Game/MadeInAbyss/Maps/{level:02d}/")
            and ":PersistentLevel." in site["placement"]):
        return False
    pivot, spawn, approach = (_xyz(site, k) for k in ("spawner", "spawn", "approach"))
    radius, height = float(site["radius"]), float(site["height"])
    if not (0 < radius < math.inf and 0 < height < math.inf
            and all(abs(float(site[k])) <= 360 for k in ("yaw", "approach_yaw"))):
        return False
    # Avoid projecting a distant field census onto unknown ground. Both
    # observed poses must lie inside the placement's estimated territory.
    return (math.dist(spawn[:2], approach[:2]) >= 135 and math.dist(spawn, approach) <= 550
            and all(math.dist(p[:2], pivot[:2]) <= radius and abs(p[2] - pivot[2]) <= height
                    for p in (spawn, approach)))


def _spacing(a, b):
    # Vertical separation alone cannot establish independent encounters.
    gap = math.dist(_xyz(a, "spawner")[:2], _xyz(b, "spawner")[:2]) - float(a["radius"]) - float(b["radius"])
    positions = ("spawn", "approach")
    cross = min(math.dist(_xyz(a, p)[:2], _xyz(b, q)[:2]) for p in positions for q in positions)
    return gap, cross


def _score(*sites):
    # Prefer paired evidence, separate arrival gates and short approaches.
    return (sum(s["proof"].startswith("pair:") for s in sites),
            sum(bool(s["remote_gate"]) for s in sites),
            -max(math.dist(_xyz(s, "spawn"), _xyz(s, "approach")) for s in sites),
            tuple(s["site"] for s in sites))


def available(catalog_dir=None, *, joined=False):
    """Return {mob: (primary, secondary)}. Joined cases have an empty secondary."""
    root = plan.ROOT if catalog_dir is None else Path(catalog_dir).resolve()
    audit = root.parent / "animal-audit" if catalog_dir is None else root
    roster = plan.read(root / "roster.csv", "mob")
    sites = plan.read(root / "sites.csv", "site")
    spawners = plan.read(audit / "map-spawners.csv", "placement")
    groups = defaultdict(list)
    for site in sites.values():
        item = roster.get(site["mob"])
        placement = spawners.get(site["placement"])
        if not _ordinary(item, site, placement) or not _observed(site):
            continue
        observed = {key: site[key] for key in SITE}
        groups[site["mob"], site["map_key"]].append(
            dict(item, **observed, spawn="ordinary", spawner_type=placement["stock_class"]))

    result, singles = {}, {}
    for (mob, _), group in groups.items():
        if joined:
            best = max(group, key=_score)
            if mob not in singles or _score(best) > _score(singles[mob]):
                singles[mob] = best
        for a, b in combinations(sorted(group, key=lambda s: s["site"]), 2):
            gap, cross = _spacing(a, b)
            if a["placement"] == b["placement"] or gap < 3000 or cross < 4000:
                continue
            if mob not in result or _score(a, b) > _score(*result[mob]):
                result[mob] = (a, b)
    if joined:
        # Preserve the primary for comparisons across modes.
        result = {mob: (result[mob][0] if mob in result else site, {}) for mob, site in singles.items()}
    return dict(sorted(result.items()))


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
            raise ValueError(f"{query!r} must match one eligible enemy with verified placements for this mode")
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
            case.update(territory_gap_cm=round(gap, 2), min_cross_cm=round(cross, 2))
        plan.line(case)
        cases.append(case)
    if not cases:
        raise ValueError("No eligible arena encounters")
    return cases
