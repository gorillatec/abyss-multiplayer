"""Run same-map, host-authoritative combat tests without an AI service."""
import argparse
import datetime as dt
import hashlib
import json
import re
import secrets
import subprocess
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
    p.add_argument("--full",action="store_true",help="Also record world snapshots, projectiles and decals")
    p.add_argument("--show",action="store_true",help="Watch both private game views live, side by side")
    p.add_argument("--record","--video",action="store_true",help="Save silent host/client video per encounter")
    p.add_argument("--batch",type=int,default=256,metavar="N",
                   help="Maximum tests per game pair across all creatures (1-256, default 256)")
    p.add_argument("--list",action="store_true",help="List eligible enemies without launching")
    p.add_argument("--plan-only",action="store_true",help="Show selected cases without launching")
    p.set_defaults(reserve_gib=20,until=None)
    args = p.parse_args(argv)
    if not 1<=args.batch<=256:
        p.error("--batch must be between 1 and 256")
    if args.seed is None:
        args.seed = secrets.randbits(32) if args.qty is not None else 145
    return args


def cases(args, stamp):
    # Draw once against the most restrictive mode. Every mode uses the same class list.
    joined_only = all(MODES[m][1] for m in args.modes)
    opts = dict(seed=args.seed, duration_ms=args.seconds*1000, catalog_dir=args.catalog)
    evidence = ("telemetry" if args.full else "summary") + ("-video" if args.show or args.record else "")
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
                row.update(mode=name,evidence=evidence,spectators=MODES[name][0])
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
            row.update(mode=name, evidence=evidence,spectators=party)
        groups.append(rows)
    return [row for group in zip(*groups, strict=True) for row in group]


def build_info(stamp,sources,driver):
    def digest(files):
        return hashlib.sha256(json.dumps(files,sort_keys=True,separators=(",",":")).encode()).hexdigest()
    source=(run.REPO/"src/mod.cpp").read_text(encoding="utf-8")
    version=re.search(r'ModVersion\s*=\s*STR\("([0-9.]+)"\)',source)
    commit=None
    if (run.REPO/".git").exists():
        try:
            revision=subprocess.check_output(["git","rev-parse","HEAD"],cwd=run.REPO,stderr=subprocess.DEVNULL,
                                             text=True,timeout=5).strip()
            if re.fullmatch(r"[0-9a-f]{40,64}",revision):
                commit=revision
        except (OSError,subprocess.SubprocessError):
            pass
    return dict(version=version[1] if version else "unknown",git_commit=commit,
                started_utc=dt.datetime.strptime(stamp,"%Y%m%dT%H%M%SZ").isoformat()+"Z",
                mod_sha256=digest({k:v for k,v in sources.items() if k.startswith("src/")}),
                source_sha256=digest(sources),driver_sha256=driver)


def build_header(build):
    return (f"Abyss Multiplayer v{build['version']} | {build['started_utc']}  \n"
            f"Git base {build['git_commit'] or 'unavailable'}  \n"
            f"Mod source SHA-256 {build['mod_sha256']}  \n"
            f"Mod and test source SHA-256 {build['source_sha256']}  \n"
            f"Loaded test DLL SHA-256 {build['driver_sha256']}")


def progress_file(root,rows,header):
    """Update one text file at case boundaries, without a background process."""
    status={r["key"]:"Blocked" if r["blocked"] else "Pending" for r in rows}
    groups={}
    for r in rows:
        groups.setdefault((r["mob"],r["name"]),{})[r["mode"]]=r["key"]
    modes=list(dict.fromkeys(r["mode"] for r in rows))
    file=root/"progress.txt"
    def update(key=None,value=None):
        if key in status:
            status[key]=value
        done=sum(s in ("Done","Incomplete","Partial") for s in status.values())
        planned=sum(s!="Blocked" for s in status.values())
        recorded=sum(s=="Recorded" for s in status.values())
        lines=[header.rstrip(), "", f"{done}/{planned} processed. {recorded} recorded, awaiting comparison. Done means measured.",
               "Creature | "+" | ".join(modes)]
        for (mob,name),ids in groups.items():
            lines.append(f"{mob} {name} | "+" | ".join(status[ids[m]] for m in modes))
        try:
            tmp=file.with_suffix(".writing")
            tmp.write_text("\n".join(lines)+"\n",encoding="utf-8-sig")
            tmp.replace(file)
        except PermissionError:
            pass  # Some readers hold an exclusive handle. The next update retries.
    update()
    return update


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
        if manifest.get("capture",{}) != dict(show=args.show,record=args.record) or manifest.get("batch")!=args.batch:
            raise ValueError("Use the original --batch, --show and --record settings when resuming")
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
    if args.show:
        try:
            import tkinter
        except ImportError as exc:
            raise RuntimeError("--show requires Python with Tcl/Tk installed") from exc
        from arena_preview import Preview
    if args.record:
        from arena_video import preflight
        preflight()
    cfg=run.config(args.config)
    if args.mod_pak:
        pak=args.mod_pak.resolve(strict=True)
        if pak.suffix.lower()!=".pak" or not pak.is_file():
            raise ValueError("Use a local content .pak")
        cfg.update(arena_pak=str(pak),arena_pak_sha256=sha(pak))
    root.mkdir(parents=True, exist_ok=bool(args.resume))
    print("Results",root,flush=True)
    sources=run.inventory()
    dll=run.OUTPUT/".build"/"Release"/"main.dll" if args.resume else run.compile_driver(cfg)
    if args.resume:
        if manifest["pak"]!=cfg.get("arena_pak_sha256") or sha(dll)!=manifest["driver"]:
            raise ValueError("Arena driver or PAK changed")
    else:
        if run.inventory()!=sources:
            raise ValueError("Sources changed during compilation")
        driver=sha(dll)
        manifest=dict(format=2,cases=rows,seed=args.seed,batch=args.batch,sources=sources,pak=cfg.get("arena_pak_sha256"),driver=driver,
                      build=build_info(stamp,sources,driver),capture=dict(show=args.show,record=args.record))
        for row in pending:
            save(root/row["key"]/"case.json",row)
        save(root/"manifest.json",manifest)
        save(root/"blocked.json",[r for r in rows if r["blocked"]])
    header=build_header(manifest["build"])+f"  \nSeed {args.seed} | {seconds:g} s | Batch {args.batch} | Preview {args.show} | Recording {args.record}"
    print(header,flush=True)
    cfg["on_case"]=progress_file(root,rows,header)
    preview=Preview(rows) if args.show else None
    try:
        return execute(root,pending,cfg,dll,args,header,preview)
    finally:
        if preview:
            preview.close()


def execute(root,pending,cfg,dll,args,header,preview):
    if preview:
        cfg["preview"]=preview
    launch=run.launcher(root,cfg,dll,args)
    results={}
    names={row["key"]:row["name"] for row in pending}
    capture_failed=False
    for start in range(0,len(pending),args.batch):
        batch=pending[start:start+args.batch]
        if not all((root/row["key"]/"summary.json").is_file() for row in batch):
            cfg["on_case"](batch[0]["key"],"Loading")
            launch(batch,False)
        for row in batch:
            case=root/row["key"]
            result=report(case)
            if args.show or args.record:
                from arena_video import collect
                clip=case/"video.json"
                if not clip.exists():
                    save(clip,collect(case,row["duration_ms"],args.record))
                result["capture"]=json.loads(clip.read_bytes())
                if result["complete"] and any(result["capture"][role]["missed"] for role in ("host","client")):
                    print("Missed viewport samples",row["key"],"see video.json",flush=True)
                if result["complete"] and args.record and not result["capture"]["saved"]:
                    capture_failed=True
                    print("Recording unavailable",row["key"],result["capture"].get("error"),flush=True)
            save(case/"summary.json",result)
            results[row["key"]]=result
            state="Incomplete" if not result["complete"] else "Partial" if result.get("partial") else "Done"
            cfg["on_case"](row["key"],state)
            print(row["mob"],row["mode"],state,", ".join(result["flags"]),flush=True)
        save(root/"index.json",results)
        (root/"summary.md").write_text(header+"\n\n"+markdown(results,names),encoding="utf-8")
    print("Saved",root)
    return int(capture_failed or any(not v["complete"] or v["contaminated"] for v in results.values()))


if __name__=="__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError, RuntimeError, KeyError) as ex:
        sys.exit(str(ex))
