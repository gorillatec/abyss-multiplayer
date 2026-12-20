"""Stack saved arena runs. Each clean, observed field gets one vote per run."""
import argparse
import hashlib
import json
import math
import re
from collections import Counter, defaultdict
from datetime import UTC, datetime
from pathlib import Path
from statistics import fmean


MODES = {"separate": ("arena", "mixed"), "join": ("arena", "solo"),
         "companion": ("arena_party", "mixed"), "join-companion": ("arena_party", "solo")}
SIDES = ("host", "client")


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def load(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def build_info(manifest):
    build = manifest.get("build", {})
    source = digest(manifest["sources"]) if manifest.get("sources") else build.get("source_sha256")
    driver = manifest.get("driver") or build.get("driver_sha256")
    for field, value in (("source_sha256", source), ("driver_sha256", driver)):
        if not re.fullmatch("[0-9a-f]{64}", value or "") or build.get(field, value) != value:
            raise ValueError(f"Missing or inconsistent {field}")
    cases = manifest["cases"]
    stamp = cases[0]["key"].partition("_")[0]
    when = (datetime.fromisoformat(build["started_utc"]) if build.get("started_utc")
            else datetime.strptime(stamp, "%Y%m%dT%H%M%SZ").replace(tzinfo=UTC))
    if when.tzinfo is None:
        raise ValueError("The run timestamp must include its UTC offset")
    return dict(date=when.astimezone(UTC).isoformat(), version=build.get("version"),
                commit=build.get("git_commit"), source=source, driver=driver,
                seed=manifest.get("seed"), capture=manifest.get("capture"), pak=manifest.get("pak"),
                batch=manifest.get("batch"))


def inputs(root, case, build):
    # Selection seeds, timestamps and request IDs vary between repetitions.
    plan = {k:v for k,v in case.items() if k not in ("key", "baseline_key", "request_id", "name", "seed", "blocked")}
    plan["spectators"] = case.get("spectators", False)
    fields = {k:build[k] for k in ("source", "version", "commit", "capture", "batch")}
    fields.update(plan=digest(plan), pak=build["pak"] or "stock")
    for side in SIDES:
        path = root / case["key"] / side / "events.jsonl"
        if path.is_file() and path.stat().st_size:
            with path.open(encoding="utf-8-sig") as stream:
                header = json.loads(stream.readline())
            if header.get("event") != "case" or header.get("key") != case["key"] or header.get("role") != side:
                raise ValueError(f"{case['key']} has a mismatched {side} log")
            fields[side+"_fixture"] = header.get("seed_sha256")
    return fields


def observations(row):
    """Incomplete windows establish positive observations, never absence."""
    if (row.get("contaminated") is not False or row.get("pvp_enabled")
            or type(row.get("complete")) is not bool or not (row["complete"] or row.get("partial") is True)
            or "unverified_pair" in row.get("media", {}).get("flags", [])):
        return
    if any("setup" in flag or flag.endswith(("_mismatch", "missing_initial_census", "missing_or_ambiguous_enemy_link",
                          "authority_violation", "pvp_enabled")) for flag in row.get("flags", [])):
        return
    def valid(n, limit=10):
        return type(n) in (int, float) and 0 <= n <= limit and math.isfinite(n)

    verified = row.get("companion_outcomes", {}) if row.get("spectators") else None
    indexes = ("0", "0" if row["group"] == "solo" else "1")
    for side, index in zip(SIDES, indexes):
        if verified is not None and index not in verified:
            continue
        for key, value in row.get(side, {}).get("checks", {}).items():
            if type(value) is bool and (row["complete"] or verified or value):
                yield side, key, value
    if verified is None or all(i in verified for i in indexes):
        for key, score in row.get("similarity_10", {}).items():
            if valid(score) and all(valid(row.get(s, {}).get("metrics", {}).get(key), math.inf) for s in SIDES):
                yield "scores", key, score
    for group in ("focus", "participants"):
        for who, subject in row.get("media", {}).get(group, {}).items():
            if group == "focus" and verified is not None and who not in verified:
                continue
            for channel in ("animation", "audio", "particle"):
                data = subject.get(channel, {})
                counts = [data.get(side) for side in SIDES]
                if not all(valid(n, math.inf) for n in counts) or not any(counts):
                    continue
                for key, score in data.get("similarity_10", {}).items():
                    if valid(score):
                        yield "scores", f"{group}.{who}.{channel}.{key}", score


def average(directories):
    runs, cases = {}, {}
    for directory in directories:
        root = Path(directory)
        manifest = load(root / "manifest.json")
        if not manifest.get("cases"):
            raise ValueError("Empty arena manifest")
        # Older runs can have a separately verified identity alongside their
        # original frozen manifest. The source and driver hashes must still agree.
        stamp = root / "build.json"
        if "build" not in manifest and stamp.is_file():
            manifest = dict(manifest,build=load(stamp))
        build = build_info(manifest)
        run = manifest.get("run_id") or build["date"]
        fingerprint = digest(manifest)
        if runs.setdefault(run, (fingerprint, build))[0] != fingerprint:
            raise ValueError(f"Conflicting manifests for run {run}")
        index = load(root / "index.json") if (root / "index.json").is_file() else {}
        for case in manifest["cases"]:
            key, mode, mob = case["key"], case["mode"], case["mob"]
            if not re.fullmatch(r"[A-Za-z0-9_-]{1,78}", key) or mode not in MODES:
                raise ValueError("Invalid arena case key or mode")
            if not case.get("blocked") and (case["scenario"], case["group"]) != MODES[mode]:
                raise ValueError(f"{key} mode and scenario disagree")
            path = root / key / "summary.json"
            row = load(path) if path.is_file() else index.get(key)
            uid = run, mob, mode
            if uid in cases:
                _, other, previous = cases[uid]
                if case != other or (row and previous and row != previous):
                    raise ValueError(f"Conflicting copies of {key}")
                if previous:
                    continue
            cases[uid] = root, case, row

    cells = {}
    for (run, mob, mode), (root, case, row) in sorted(cases.items()):
        cell = cells.setdefault((mob, mode), dict(name=case["name"], counts=Counter(), inputs={},
                              host=defaultdict(list), client=defaultdict(list), scores=defaultdict(list)))
        counts = cell["counts"]
        if case.get("blocked") or not row:
            counts["blocked" if case.get("blocked") else "unrun"] += 1
            continue
        if not isinstance(row, dict) or not row.get("scenario") or not row.get("group"):
            counts["excluded"] += 1
            continue
        if ((row.get("scenario"), row.get("group")) != MODES[mode]
                or row.get("spectators", False) is not case.get("spectators", False)):
            raise ValueError(f"{case['key']} summary and manifest disagree")
        values = list(observations(row))
        if not values:
            counts["excluded"] += 1
            continue
        for field, value in inputs(root, case, runs[run][1]).items():
            if value is not None and cell["inputs"].setdefault(field, value) != value:
                raise ValueError(f"Incompatible {field} for {mob} {mode}. Compare these runs separately.")
        counts["partial" if row.get("partial") or not row["complete"] else "complete"] += 1
        for group, field, value in values:
            cell[group][field].append(value)

    for cell in cells.values():
        for side in SIDES:
            cell[side] = {k:(sum(v), len(v)) for k,v in cell[side].items()}
        cell["scores"] = {k:(fmean(v), len(v)) for k,v in cell["scores"].items()}
    return dict(runs=[b for _, b in sorted(runs.values(), key=lambda r: r[1]["date"])], cells=cells)


def render(result):
    n = len(result['runs'])
    lines = [f"Arena averages across {n} distinct {'run' if n==1 else 'runs'}",
             "Checks show yes/observed. Scores give equal weight to each observed run.",
             "Missing fields and contaminated or invalid trials are excluded.", ""]
    binaries = defaultdict(set)
    for build in result["runs"]:
        binaries[build["source"]].add(build["driver"])
        capture = build["capture"]
        display = f"show={capture['show']} record={capture['record']}" if capture else "capture unknown"
        lines += [f"{build['date']}  Version {build['version'] or 'unknown'}  Commit {build['commit'] or 'unknown'}",
                  f"  Source SHA-256 {build['source']}", f"  Driver SHA-256 {build['driver']}",
                  f"  Seed {build['seed']}  {display}  PAK {build['pak'] or 'stock'}"]
    if any(len(ids) > 1 for ids in binaries.values()):
        lines.append("Same source was rebuilt with different driver hashes, listed above.")
    for (mob, mode), cell in sorted(result["cells"].items()):
        counts = cell["counts"]
        lines += ["", f"{mob} {cell['name']} | {mode}",
                  "  " + "  ".join(f"{k} {counts[k]}" for k in ("complete", "partial", "excluded", "blocked", "unrun"))]
        if cell["inputs"]:
            lines.append(f"  Source {cell['inputs']['source']}  Plan {cell['inputs']['plan']}")
        if cell["host"] or cell["client"]:
            lines.append("  Check | Host | Guest")
            for key in sorted(cell["host"].keys() | cell["client"].keys()):
                values = ["%s/%s" % cell[s][key] if key in cell[s] else "-" for s in SIDES]
                lines.append("  " + " | ".join([key, *values]))
        if cell["scores"]:
            lines.append("  Mean similarity /10 | n")
            for key, (mean, n) in sorted(cell["scores"].items()):
                lines.append(f"  {key} {mean:.2f} | {n}")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", nargs="+", type=Path, help="Arena result directories with manifest.json")
    parser.add_argument("-o", "--output", type=Path, help="Write a local UTF-8 text report")
    args = parser.parse_args()
    try:
        text = render(average(args.runs))
        if args.output:
            args.output.write_text(text, encoding="utf-8-sig")
        else:
            print(text, end="")
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
