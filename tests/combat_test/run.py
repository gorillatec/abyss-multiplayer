"""Build and run the local, repeatable combat matrix. No AI services or network accounts required."""
import argparse
import collections
import datetime as dt
import json
import os
import re
from pathlib import Path
import shutil
import subprocess as sp
import sys

from plan import ROOT, SCENARIOS, GROUPS, ORIGINS, build, catalog, line, save, sha

REPO = ROOT.parents[1]
OUTPUT = ROOT / "results"


def config(path):
    cfg = json.loads(path.read_text(encoding="utf-8-sig"))
    for key in ("game","originals","fixtures","lock","reference","scratch","pacing_dll"):
        if cfg.get(key):
            cfg[key] = str(Path(cfg[key]).resolve())
    cfg.setdefault("scratch",str(OUTPUT/".scratch"))
    return cfg


def compile_driver(cfg):
    ref = Path(cfg["reference"])
    cache = (ref/"CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    def setting(name):
        return next(v.partition("=")[2] for v in cache if v.startswith(name+":"))
    cmake = setting("CMAKE_COMMAND")
    out = OUTPUT/".build"
    out.mkdir(parents=True,exist_ok=True)
    env = dict(os.environ, VSLANG="1033", TMP=str(out), TEMP=str(out))
    with (out/"build.log").open("w") as log:
        for args in (
            ["-S",ROOT/"native","-B",out,"-G",setting("CMAKE_GENERATOR"),"-A","x64",
             "-Dreference="+ref.as_posix(),"-Dscratch="+Path(cfg["scratch"]).as_posix()],
            ["--build",out,"--config","Release","--","/nologo","/verbosity:minimal","/m:2"]):
            if sp.run([cmake,*args],cwd=REPO,stdout=log,stderr=sp.STDOUT,env=env).returncode:
                raise RuntimeError(f"Combat probe build failed. Read {log.name}")
    return out/"Release/main.dll"


def inventory():
    return {p.relative_to(REPO).as_posix():sha(p) for folder in [REPO/"src",ROOT/"native",ROOT]
            for p in sorted(folder.iterdir()) if p.is_file() and p.suffix in (".py",".inc",".cpp",".hpp",".csv",".txt",".cmake")}


def create_plan(args, stamp):
    if args.replay:
        prior=json.loads((args.replay/"manifest.json").read_text(encoding="utf-8"))
        return prior["cases"]
    roster,_=catalog()
    mobs=list(roster) if args.all else args.mob
    cases=build(stamp, mobs, args.scenario or SCENARIOS, args.group or GROUPS,
                args.seed,args.duration_ms,args.interval_ms)
    if args.scenario_group:
        cases=[c for c in cases if c["scenario"]+"/"+c["group"] in args.scenario_group]
    return cases


def launcher(root, cfg, dll, args):
    from launch import run
    file_hash=sha(dll)
    def launch(rows, baseline):
        if not rows:
            return
        subset="baseline" if baseline else rows[0]["origin"]
        roles=("baseline",) if baseline else ("host","client")
        todo=[]
        for case in rows:
            directory=root/case["key"]
            if all((directory/r/"result.json").is_file() for r in roles):
                continue
            if any((directory/r).exists() for r in roles):
                raise RuntimeError(f"Partial run retained at {directory}. Use --replay for a fresh attempt.")
            todo.append(case)
        if not todo:
            return
        if (root/"STOP").exists():
            raise InterruptedError("STOP requested between launches")
        timeout=180+sum(145+c["duration_ms"]//1000 for c in todo)
        if args.until:
            remaining=(dt.datetime.fromisoformat(args.until)-dt.datetime.now(dt.UTC)).total_seconds()
            if remaining < 130 + sum(c["duration_ms"]//1000 for c in todo):
                raise InterruptedError("Time budget reached before next launch")
            timeout=min(timeout,int(remaining)-60)
        if sha(dll)!=file_hash:
            raise RuntimeError("Test DLL changed in the middle of a round")
        free=shutil.disk_usage(cfg["scratch"] if Path(cfg["scratch"]).exists() else root).free
        # Two 800x450 private viewports at 8 Hz plus headroom for encoding.
        video=sum((c["duration_ms"]+124)//125*4*1024**2 for c in todo if c.get("evidence","").endswith("-video"))
        # Compact arena cases store sampled logs and copied slots. Full world
        # snapshots retain the original 1 GiB allowance per encounter.
        logs=sum((64+2*(c["duration_ms"]//1000)) if c.get("evidence","").startswith("summary")
                 else 1024 for c in todo)*1024**2
        if free < args.reserve_gib*1024**3+logs+video:
            raise RuntimeError("Disk headroom reached; preserve results and resume after making space")
        path=root/"_plans"/(todo[0]["key"]+"_"+subset+".tsv")
        path.parent.mkdir(exist_ok=True)
        path.write_text("".join(map(line,todo)),encoding="ascii")
        print(f"{subset}: {len(todo)} case(s) starting with {todo[0]['key']}",flush=True)
        run(cfg,path,root,dll,baseline,timeout)
    return launch


def execute(root, manifest, cfg, dll, args):
    from compare import compare_case, compare_round
    from archive import pack as compress
    plan={c["key"]:c for c in manifest["cases"]}
    pending=[c for c in plan.values() if not c["blocked"]]
    launch=launcher(root,cfg,dll,args)
    # Each launch starts with a clean profile. A batch defaults to one trial.
    primary=[c for c in pending if c["origin"]=="host"]
    if args.focus:
        primary.sort(key=lambda c: (c["mob"] not in args.focus,c["scenario"]!="client"))
    try:
        for start in range(0,len(primary),args.batch):
            pack=primary[start:start+args.batch]
            if args.limit and start>=args.limit:
                break
            if args.limit:
                pack=pack[:args.limit-start]
            peers=[plan[c["key"].removesuffix("_host")+"_client"] for c in pack]
            launch(pack,True)
            launch(pack,False)
            launch(peers,False)
            if not args.raw:
                # Finish both origins before archiving their common baseline.
                for h,g in zip(pack,peers):
                    pair=[root/h["key"],root/g["key"]]
                    if all((p/"telemetry.zip").is_file() for p in pair):
                        continue
                    for path in pair:
                        compare_case(path,plan=plan)
                    for path in pair:
                        compress(path)
    except InterruptedError as exc:
        print("Stopped between launches.",exc)
    finally:
        report=compare_round(root,reuse_archived=True)
        print("Evidence",root,"statuses",report.get("status_counts"),flush=True)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    select=p.add_mutually_exclusive_group(required=True)
    select.add_argument("--all",action="store_true")
    select.add_argument("--mob",nargs="+",help="Roster keys, e.g. 1280 1310")
    select.add_argument("--list",action="store_true")
    select.add_argument("--build-only",action="store_true")
    select.add_argument("--replay",type=Path,help="New evidence for an earlier frozen plan")
    select.add_argument("--resume",type=Path,help="Continue an unchanged round after a clean stop")
    p.add_argument("--scenario",choices=SCENARIOS,nargs="+")
    p.add_argument("--group",choices=GROUPS,nargs="+")
    p.add_argument("--seed",type=int,default=145,help="Schedule identity. The retail -FixedSeed flag sets the engine seed to 0.")
    p.add_argument("--duration-ms",type=int,default=20000)
    p.add_argument("--interval-ms",type=int,default=1000)
    p.add_argument("--batch",type=int,default=1,help="Cases per launch. Values >1 reuse state for exploratory checks.")
    p.add_argument("--limit",type=int,default=0,help="Run only this many triplets; retain the rest as unrun")
    p.add_argument("--focus",nargs="+",help="Prioritize these mob keys, keeping the full denominator")
    p.add_argument("--reserve-gib",type=int,default=20)
    p.add_argument("--until",help="UTC game slot deadline, e.g. 2027-01-01T00:00:00Z")
    p.add_argument("--scenario-group",nargs="+",choices=[t+"/"+g for t in SCENARIOS for g in GROUPS])
    p.add_argument("--visual",action="store_true",help="Request PNGs for a targeted visual replay")
    p.add_argument("--raw",action="store_true",help="Leave JSON uncompressed for immediate inspection")
    p.add_argument("--plan-only",action="store_true")
    p.add_argument("--config",type=Path,default=ROOT/"local.json")
    p.add_argument("--dll",type=Path,help="Prebuilt test driver compiled with this scratch path")
    args=p.parse_args()
    if args.until and dt.datetime.fromisoformat(args.until).tzinfo is None:
        p.error("Use a UTC offset or Z for --until")
    if args.list:
        for key,r in catalog()[0].items():
            print(key,r["name"],r["spawn"],r["reason"],sep="\t")
        return
    if not (0<=args.seed<=0xffffffff and 1<=args.batch<=128 and args.reserve_gib>=0 and args.limit>=0):
        p.error("Invalid numeric option")
    if args.build_only:
        print(compile_driver(config(args.config)))
        return
    stamp=dt.datetime.now(dt.UTC).strftime("%Y%m%dT%H%M%SZ")
    if args.resume:
        root=args.resume.resolve()
        if root.parent!=OUTPUT.resolve():p.error("Resume only a local results directory")
        manifest=json.loads((root/"manifest.json").read_text(encoding="utf-8"))
        if manifest["sources"]!=inventory() or args.batch!=manifest["batch"]:
            p.error("Sources or batch size changed. Use --replay to keep this evidence intact.")
    else:
        rows=create_plan(args,stamp)
        for entry in rows:
            if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,77}",entry["key"]):
                p.error("Invalid case directory name")
            entry["evidence"]="visual" if args.visual else "telemetry"
        if not rows:p.error("Empty matrix")
        root=OUTPUT/stamp
        root.mkdir(exist_ok=False,parents=True)
        manifest=dict(format=1,created=stamp,sources=inventory(),cases=rows,batch=args.batch)
        save(root/"manifest.json",manifest)
        for case in rows:
            if not case["blocked"]:
                line(case)
                save(root/case["key"]/"case.json",case)
    stats=collections.Counter("blocked" if r["blocked"] else "planned" for r in manifest["cases"])
    print("Manifest",root,dict(stats),flush=True)
    if args.plan_only:return
    cfg=config(args.config)
    dll=args.dll.resolve() if args.dll else compile_driver(cfg)
    provenance=dict(dll=sha(dll),seed_files={f"{d}/{p.name}":sha(p) for d in ("SaveGames","GuestSaveGames")
                    for p in (Path(cfg["fixtures"])/d).glob("*.sav")})
    identity=root/"build.json"
    if identity.exists() and json.loads(identity.read_text(encoding="utf-8"))!=provenance:
        p.error("Test binary or fixtures changed. Use --replay.")
    save(identity,provenance)
    execute(root,manifest,cfg,dll,args)

if __name__=="__main__":
    main()
