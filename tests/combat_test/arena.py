"""Run same-map, host-authoritative combat tests without an AI service."""
import argparse
import datetime as dt
import secrets
import sys
from pathlib import Path

import arena_sites
import run
from arena_report import markdown, report
from plan import ROOT, save, sha

MODES = {"separate": (False, False), "companion": (True, False),
         "join": (False, True), "join-companion": (True, True)}


def modes(value):
    aliases = {"companian": "companion", "seperate": "separate"}
    names = [name.strip().lower() for name in value.split(",")]
    out = list(dict.fromkeys(aliases.get(name, name) for name in names))
    if not set(out) <= MODES.keys():
        raise argparse.ArgumentTypeError("Choose " + ", ".join(MODES))
    return out


def arguments(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    choice = p.add_mutually_exclusive_group()
    choice.add_argument("-e","--enemy", action="append", help="Roster key, name or generated class. Repeat for several.")
    choice.add_argument("-q","--qty","--quantity", type=int, help="Draw this many distinct eligible classes")
    p.add_argument("-m","--modes","--manual", type=modes, default="separate,companion",
                   help="Comma-separated separate, companion, join or join-companion")
    p.add_argument("-t","--seconds","--duration","--time", type=int, default=15, help="Active seconds per test (3–180)")
    p.add_argument("--seed", type=int, help="Reproduce the selection and input schedule")
    p.add_argument("--catalog", type=Path, help="Compatible roster, sites and map-spawners CSV directory")
    p.add_argument("--mod-pak", type=Path, help="Additional local content package for both test copies")
    p.add_argument("--config", type=Path, default=ROOT/"local.json")
    p.add_argument("--full",action="store_true",help="Also record world snapshots and effects")
    p.add_argument("--list",action="store_true",help="List eligible enemies without launching")
    p.add_argument("--plan-only",action="store_true",help="Show selected cases without launching")
    p.set_defaults(reserve_gib=20,until=None)
    args = p.parse_args(argv)
    if args.seed is None:
        args.seed = secrets.randbits(32) if args.qty is not None else 145
    return args


def cases(args, stamp):
    # Draw once against the most restrictive mode. Every mode uses the same class list.
    joined_only = all(MODES[m][1] for m in args.modes)
    opts = dict(seed=args.seed, duration_ms=args.seconds*1000, catalog_dir=args.catalog)
    selected = arena_sites.build(stamp, args.enemy, count=args.qty if args.qty is not None else
                                 (None if args.enemy else 1), joined=joined_only, **opts)
    mobs = [item["mob"] for item in selected]
    groups = []
    for name in args.modes:
        party, joined = MODES[name]
        rows = arena_sites.build(stamp, mobs, party=party, joined=joined, **opts)
        for row in rows:
            row.update(mode=name, evidence="telemetry" if args.full else "summary")
        groups.append(rows)
    return [row for group in zip(*groups, strict=True) for row in group]


def main(argv=None):
    args=arguments(argv)
    if args.list:
        pairs=arena_sites.available(args.catalog)
        for key,(site,_) in arena_sites.available(args.catalog,joined=True).items():
            print(key,site["name"],"all modes" if key in pairs else "join only",sep="\t")
        return 0
    stamp=dt.datetime.now(dt.UTC).strftime("%Y%m%dT%H%M%SZ")
    rows=cases(args,stamp)
    names=list(dict.fromkeys(row["mob"] for row in rows))
    print(f"Seed {args.seed}, {args.seconds}s each, {len(rows)} tests. Enemies {', '.join(names)}", flush=True)
    if args.plan_only:
        for row in rows:
            print(row["mode"], row["mob"], row["level"], row["site"], row["secondary"].get("site","-"))
        return 0
    cfg=run.config(args.config)
    if args.mod_pak:
        pak=args.mod_pak.resolve(strict=True)
        if pak.suffix.lower()!=".pak" or not pak.is_file():
            raise ValueError("Use a local content .pak")
        cfg.update(arena_pak=str(pak),arena_pak_sha256=sha(pak))
    root=run.OUTPUT/(stamp+"_arena")
    root.mkdir(parents=True, exist_ok=False)
    print("Results",root,flush=True)
    manifest=dict(format=1,cases=rows,seed=args.seed,sources=run.inventory(),pak=cfg.get("arena_pak_sha256"))
    for row in rows:
        save(root/row["key"]/"case.json",row)
    dll=run.compile_driver(cfg)
    manifest["driver"]=sha(dll)
    save(root/"manifest.json",manifest)
    launch=run.launcher(root,cfg,dll,args)
    results={}
    for row in rows:
        # Same-map travel can carry poison, equipment wear or injury into the next mode.
        launch([row],False)
        case=root/row["key"]
        result=report(case)
        save(case/"summary.json",result)
        results[row["key"]]=result
        state = "measured" if result["complete"] and not result["contaminated"] else "invalid"
        print(row["mob"],row["mode"],state, ", ".join(result["flags"]),flush=True)
        save(root/"index.json",results)
        (root/"summary.md").write_text(markdown(results),encoding="utf-8")
    print("Saved",root)
    return int(any(not v["complete"] or v["contaminated"] for v in results.values()))


if __name__=="__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError, RuntimeError, KeyError) as ex:
        sys.exit(str(ex))
