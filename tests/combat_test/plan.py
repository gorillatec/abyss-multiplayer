"""Build the input matrix once. Replay exactly those placements in subsequent revisions."""
import csv
from pathlib import Path
import hashlib
import json
import re

ROOT = Path(__file__).resolve().parent
SCENARIOS = ("host", "client", "host_companion", "client_companion", "mixed")
GROUPS = ("solo", "mixed")
ORIGINS = ("host", "client")


def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def read(file, key):
    with (ROOT / file).open(encoding="utf-8-sig", newline="") as stream:
        rows = list(csv.DictReader(stream))
    index = {row[key]: row for row in rows}
    if len(index) != len(rows):
        raise ValueError(f"Duplicate {key} in {file}")
    return index


def catalog():
    return read("roster.csv", "mob"), read("sites.csv", "site")


def build(stamp, mobs, scenarios=SCENARIOS, groups=GROUPS, seed=145, duration_ms=20000, interval_ms=1000):
    roster, sites = catalog()
    if not 3000 <= duration_ms <= 180000 or not 125 <= interval_ms <= 10000:
        raise ValueError("Duration must be 3–180 seconds, intervals 125–10000 ms")
    if not set(scenarios) <= set(SCENARIOS) or not set(groups) <= set(GROUPS):
        raise ValueError("Unknown scenario or grouping")
    if not set(mobs) <= roster.keys():
        raise ValueError(f"Unknown mob keys {sorted(set(mobs) - roster.keys())}")
    result = []
    for mob in dict.fromkeys(mobs):
        item = roster[mob]
        site = sites.get(item["site"], {})
        for group in dict.fromkeys(groups):
            partner = item["mixed_partner"] if group == "mixed" else ""
            other = sites.get(item["mixed_site"], {}) if partner else {}
            reason = ""
            if not site or not site.get("approach_x") or not site["gate"] or not site["map_key"]:
                reason = item["reason"] or "No verified player approach"
            elif group == "mixed" and (not other or other["map_key"] != site["map_key"] or other["mob"] != partner):
                reason = "No verified partner in the same arena"
            for target in dict.fromkeys(scenarios):
                prefix = f"{stamp}_{mob}_{target}_{group}"
                stable = f"{mob}:{target}:{group}:{seed}:{item['site']}"
                request = int(hashlib.sha256(stable.encode()).hexdigest()[:8], 16) or 1
                for origin in ORIGINS:
                    row = dict(key=f"{prefix}_{origin}", baseline_key=f"{prefix}_host",
                               mob=mob, name=item["name"], stock_id=int(item["stock_id"] or 0),
                               scenario=target, group=group, origin=origin, level=int(site.get("level") or 0),
                               seed=seed, engine_seed=0, duration_ms=duration_ms, interval_ms=interval_ms,
                               site=item["site"], evidence="telemetry", request_id=request, blocked=reason,
                               primary={**item, **site}, secondary={**roster[partner], **other} if partner else {})
                    if not re.fullmatch("[A-Za-z0-9_-]{1,78}", row["key"]):
                        raise ValueError("Case ID must be an ASCII basename")
                    result.append(row)
    return result


def encode_site(site):
    fields = [site.get(k) or "-" for k in ("mob", "kind", "spawn")]
    fields += [str(int(site.get(k) or 0)) for k in ("stock_id", "supporter_id")]
    fields += [site.get(k) or "-" for k in ("class_path", "mesh", "placement", "gate", "remote_gate")]
    fields += [site.get(k) or "0" for k in ("spawn_x","spawn_y","spawn_z","yaw","approach_x","approach_y","approach_z","approach_yaw")]
    return fields


def line(case):
    if case["blocked"]:
        raise ValueError(case["blocked"])
    fields = [case[k] for k in ("key", "mob", "scenario", "origin", "group")]
    fields += [case["level"], case["primary"]["map_key"], case["seed"], case["duration_ms"], case["interval_ms"], case["request_id"]]
    fields.append(case["evidence"])
    fields += encode_site(case["primary"]) + encode_site(case["secondary"])
    if not all(re.fullmatch(r"[ -~]{1,500}", str(s)) for s in fields):
        raise ValueError("Invalid TSV field")
    return "\t".join(map(str,fields)) + "\n"


def save(file, obj):
    file.parent.mkdir(parents=True, exist_ok=True)
    tmp=file.with_suffix(file.suffix+".tmp")
    tmp.write_text(json.dumps(obj, ensure_ascii=False, indent=2, allow_nan=False)+"\n",encoding="utf-8")
    tmp.replace(file)
