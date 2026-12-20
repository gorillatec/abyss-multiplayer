"""Run same-map, host-authoritative combat tests without an AI service."""
import argparse
import datetime as dt
import itertools
import json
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
    choice.add_argument("--all",action="store_true",help="Include every catalogue enemy and report unsupported layouts")
    choice.add_argument("--resume",type=Path,help="Continue a saved arena manifest without repeating recorded cases")
    p.add_argument("-m","--modes","--manual", type=modes, default="separate,companion",
                   help="Comma-separated separate, companion, join or join-companion")
    p.add_argument("-t","--seconds","--duration","--time", type=int, default=15, help="Active seconds per test (3–180)")
    p.add_argument("--seed", type=int, help="Reproduce the selection and input schedule")
    p.add_argument("--catalog", type=Path, help="Compatible roster, sites and map-spawners CSV directory")
    p.add_argument("--mod-pak", type=Path, help="Additional local content package for both test copies")
    p.add_argument("--config", type=Path, default=ROOT/"local.json")
    p.add_argument("--full",action="store_true",help="Also record world snapshots and effects")
    p.add_argument("--batch",type=int,choices=range(1,5),default=1,
                   help="Modes per paired launch for the same enemy. Each mode loads a new copied slot.")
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
    if args.all:
        roster=arena_sites.coverage(args.catalog)
        layouts={}
        for name in args.modes:
            party, joined=MODES[name]
            entries=arena_sites.build(stamp,party=party,joined=joined,**opts)
            layouts[name]={r["mob"]:r for r in entries}
        result=[]
        for mob, item in roster.items():
            for name, entries in layouts.items():
                row=entries.get(mob)
                if row is None:
                    why="joined_reason" if MODES[name][1] else "separate_reason"
                    row=dict(key=f"{stamp}_{mob}_{name}_blocked", mob=mob, name=item["name"], blocked=item[why])
                row.update(mode=name,evidence="telemetry" if args.full else "summary")
                result.append(row)
        return result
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
    if args.resume:
        root=args.resume.resolve()
        if root.parent!=run.OUTPUT.resolve() or not root.name.endswith("_arena"):
            raise ValueError("Resume only a local arena directory")
        manifest=json.loads((root/"manifest.json").read_bytes())
        if manifest["sources"]!=run.inventory():
            raise ValueError("Source files changed since this run")
        rows=manifest["cases"]
        args.seed=manifest["seed"]
    else:
        root=run.OUTPUT/(stamp+"_arena")
        rows=cases(args,stamp)
    pending=[r for r in rows if not r["blocked"]]
    if not pending or len({r["key"] for r in rows})!=len(rows):
        raise ValueError("No runnable cases or duplicate case keys")
    for row in pending:
        key=row["key"]
        if len(key)>78 or not key.isascii() or not key.replace("-","").replace("_","").isalnum():
            raise ValueError("Invalid case identifier")
        run.line(row)
    names=list(dict.fromkeys(row["mob"] for row in rows))
    seconds=pending[0]["duration_ms"]/1000
    print(f"Seed {args.seed}, {seconds:g}s each, {len(names)} enemies, {len(pending)} tests, "
          f"{len(rows)-len(pending)} blocked.",flush=True)
    if args.plan_only:
        for row in rows:
            print(row["mode"],row["mob"],row["blocked"] or (row["level"],row["site"],row["secondary"].get("site","-")))
        return 0
    cfg=run.config(args.config)
    if args.mod_pak:
        pak=args.mod_pak.resolve(strict=True)
        if pak.suffix.lower()!=".pak" or not pak.is_file():
            raise ValueError("Use a local content .pak")
        cfg.update(arena_pak=str(pak),arena_pak_sha256=sha(pak))
    root.mkdir(parents=True, exist_ok=bool(args.resume))
    print("Results",root,flush=True)
    dll=run.OUTPUT/".build"/"Release"/"main.dll" if args.resume else run.compile_driver(cfg)
    if args.resume:
        if manifest["pak"]!=cfg.get("arena_pak_sha256") or sha(dll)!=manifest["driver"]:
            raise ValueError("Arena driver or PAK changed")
    else:
        manifest=dict(format=1,cases=rows,seed=args.seed,sources=run.inventory(),pak=cfg.get("arena_pak_sha256"),driver=sha(dll))
        for row in pending:
            save(root/row["key"]/"case.json",row)
        save(root/"manifest.json",manifest)
        save(root/"blocked.json",[r for r in rows if r["blocked"]])
    launch=run.launcher(root,cfg,dll,args)
    results={}
    for _,group in itertools.groupby(pending,key=lambda row: row["mob"]):
        for batch in itertools.batched(group,args.batch):
            if not all((root/row["key"]/"summary.json").is_file() for row in batch):
                launch(batch,False)
            for row in batch:
                case=root/row["key"]
                result=report(case)
                save(case/"summary.json",result)
                results[row["key"]]=result
                state="partial" if result.get("partial") else "measured"
                print(row["mob"],row["mode"],state,", ".join(result["flags"]),flush=True)
            save(root/"index.json",results)
            (root/"summary.md").write_text(markdown(results),encoding="utf-8")
    print("Saved",root)
    return int(any(not v["complete"] or v["contaminated"] for v in results.values()))


if __name__=="__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError, RuntimeError, KeyError) as ex:
        sys.exit(str(ex))
