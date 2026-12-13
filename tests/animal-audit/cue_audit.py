"""Audit authored enemy cues offline. Sequence counts use the full clip, once.

Each row covers assets in the actor/mesh families, including shared stock families.
Compatibility assumes an active, full-length action. A live host still has to
select that clip and segment. Idle fallback suppresses cues. Blueprint counts
identify family references without proving execution on any given variant.

Inputs are the Data Toolkit exports/catalog and CueExporter parse output for
Enemies, Fishes, Core/Characters/Enemy, Sounds/Cue and Characters/SKEL_Human.
The compact CSV counts one-shot candidates before map, timing and socket checks.
The details folder retains clip, event, Blueprint, presentation and wave evidence.
native-references.tsv lists effective fauna references for the Session runner.
The death cases include alternate authored Dead* choices. Host GetDeadMontage
selects the actual variant at runtime.
"""
import argparse
import csv
import json
import re
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
SRC = HERE.parents[1] / "src"
GAME = "/Game/MadeInAbyss/"
ENEMY = GAME + "Enemies/"
FISH = GAME + "Fishes/"
ASSET_ROOT = "MadeInAbyss-BSFD/Content/"
SOUND = GAME + "Sounds/"
EFFECT = GAME + "Effects/"
SHARED = GAME + "Core/Characters/Enemy/"
GIMMICK = GAME + "Maps/Gimmicks/064/"
AMBIENT = SOUND + "AmbientActor/"
ROOTS = (ENEMY, FISH, SHARED, AMBIENT, GIMMICK)
ANIM = {"AnimSequence", "AnimMontage"}
IMPACTS = ["DamageFrom" + suffix for suffix in ("Pickel", "Machete", "Gun", "Bow", "Reg")]
PRESENTATION = ["EnemySoundAsset", "BloodyEffectParticle", *IMPACTS]
# EEnemySeKind.h and MIAAN_PlayEnemySe.cpp supply omitted FOOTSTEP / ID 0 defaults.
KINDS = "FOOTSTEP ROAR DEAD BODY_FALL DAMAGE_BLOW DAMAGE_SHOOTING ACTION ATTACK".split()
SILK = {EFFECT + "Enemy/1070/" + name + "." + name for name in ("PS_Ene1070_Yarnshot", "PS_Ene1070_YarnCage")}
ASSAULT = EFFECT + "Character/0001/PS_Chr0001_Assault_01.PS_Chr0001_Assault_01"
BURSTS = {"AnimNotify_PlayParticleEffect", "MIAAN_PlayParticleEffect"}
TIMED = {"AnimNotifyState_TimedParticleEffect", "MIAANS_TimedParticleEffect"}
STORY_FX = {
    "Hellow/2_Help_The_Nut/PS_Bini_Smoke_Black": {"A_1110_1_002_10_Sprint_C26", "A_1110_1_002_10_Sprint_C27"},
    "QTE/1070/PS_QTE_1070_Gravel_01": {"A_1070_QTE_Failure", "A_1070_QTE_Input", "A_1070_QTE_Success"},
    "QTE/1140/PS_QTE_1140_WaterSplash": {"A_1140_QTE_Success"},
    "QTE/1140/PS_QTE_1140_Smoke": {"A_1140_QTE_Success"},
    "QTE/1260/PS_QTE_1260_DashSmoke": {"A_1260_4_QTE_Start"},
}


def read_csv(path, prefixes=None):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        if prefixes:
            # These catalogue tables use one physical line per record.
            columns = next(csv.reader(stream))
            yield from csv.DictReader((line for line in stream if line.startswith(prefixes)), fieldnames=columns)
        else:
            yield from csv.DictReader(stream)


def write_csv(path, rows):
    rows = list(rows)
    if not rows:
        raise ValueError(f"Empty table {path}")
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=rows[0], lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def path_of(reference):
    """Resolve a CUE4Parse object reference, preserving package/export case."""
    if not reference or "ObjectPath" not in reference:
        return ""
    package = reference["ObjectPath"].rsplit(".", 1)[0].replace(ASSET_ROOT, "/Game/", 1)
    name = reference["ObjectName"].split("'")[1].split(":")[-1]
    return package + "." + name


def local_object(objects, ref):
    obj = objects[int(ref["ObjectPath"].rsplit(".", 1)[1])]
    if obj["Name"] != path_of(ref).rsplit(".", 1)[1]:
        raise ValueError(f"Object index and name disagree for {ref}")
    return obj


def family(path):
    return path.split("/")[4] if path.startswith((ENEMY, FISH)) else ""


def canonical(path, root):
    package, _, name = path.partition(".")
    return (path.startswith(root) and len(path) <= 192 and "//" not in path
            and bool(re.fullmatch("[A-Za-z0-9_/]+", package)) and package.split("/")[-1] == name)


def read_catalog(catalog):
    """Read typed exports, mesh skeletons and native component references."""
    objects = {}
    targets = {"SoundCue", "ParticleSystem", "SoundWave"}
    for row in read_csv(catalog / "export_objects.csv", (EFFECT, SOUND)):
        if row["class"] in targets:
            objects[row["asset_path"]] = (row["name"], row["class"])
    skeletons, components = {}, []
    roots = (*ROOTS, GAME + "Characters/")
    for row in read_csv(catalog / "asset_references.csv", roots):
        src, obj, prop, dest = (row[key] for key in ("source_asset", "source_export", "field_path", "target_asset"))
        if prop == "Properties.Skeleton.ObjectPath" and ("/Meshes/" in src or "/Mashes/" in src):
            skeletons[src] = dest
        if not src.startswith(ROOTS) or dest not in objects:
            continue
        if prop in {"Properties.Template.ObjectPath", "Properties.Sound.ObjectPath"}:
            asset = dest + "." + objects[dest][0]
            components.append(dict(family=family(src), source=src, site=obj, operation=prop.split(".")[1], asset=asset))
    return objects, skeletons, components


def blueprint_sites(catalog):
    """Match decoded call sites to their actual parameter expressions, if constant."""
    params = defaultdict(set)
    for row in read_csv(catalog / "bytecode_constants.csv"):
        asset = row["resolved_object_reference"]
        if asset.startswith((EFFECT, SOUND)):
            params[row["function_path"], row["expression_path"].rsplit(".Parameters", 1)[0]].add(asset)
    for row in read_csv(catalog / "bytecode_calls.csv"):
        source, site = row["caller"], row["expression_path"]
        operation = row["target"].split(":")[-1]
        if (source.startswith(ROOTS)
                and operation.startswith(("PlayEnemySe", "PlaySound", "SpawnSound", "SpawnEmitter"))):
            yield dict(family=family(source), source=source, site=site, operation=operation,
                       asset="|".join(sorted(params[source, site])))


def properties(actor, cooked):
    """Read child first. Explicit null fields on BP_1272Wolf also clear BP_1273Wolf's inherited effects."""
    result, seen = {}, set()
    while actor.startswith((ENEMY, SHARED)):
        if actor in seen:
            raise ValueError(f"Class inheritance cycle at {actor}")
        seen.add(actor)
        package, cls = actor.split(".")
        rows = {obj["Name"]: obj for obj in load_package(cooked, package)}
        data = rows["Default__" + cls].get("Properties", {})
        for key, value in data.items():
            result.setdefault(key, value)
        actor = path_of(rows[cls].get("SuperStruct"))
    return result


def death_sequence(montage, clips):
    """Match the single-slot Dead* montages at sample_presentation's terminal sample."""
    phase = max(0, montage["length"] - .015)
    if montage["slots"] != 1:
        raise ValueError("Review multi-slot death montage")
    for segment in montage["segments"]:
        path = path_of(segment["AnimReference"])
        clip = clips[path.partition(".")[0]]
        speed = segment["AnimPlayRate"] * clip["rate"]
        elapsed = (phase - segment["StartPos"]) * (speed if speed >= .0001 else 1)
        length = segment["AnimEndTime"] - segment["AnimStartTime"]
        if speed >= 0 and 0 <= elapsed < length * segment["LoopingCount"]:
            return path
    raise ValueError("Death montage has no terminal sample")


def native_cases(actor, defaults, assets, skeleton, clips):
    """Reference cases from resolved defaults, independent of runtime playback restrictions."""
    for field, path in assets.items():
        role = {"EnemySoundAsset": "bank", "BloodyEffectParticle": "blood"}.get(field, "impact")
        yield actor, role, path

    for field, value in defaults.items():
        for item in value if isinstance(value, list) else [value]:
            if not isinstance(item, dict) or item.get("ObjectName", "").split("'")[0] not in ANIM:
                continue
            path = path_of(item)
            asset = clips[path.partition(".")[0]]
            if asset["source"] == "AnimSequence":
                refs = [path]
            else:
                refs = [path_of(seg.get("AnimReference")) for seg in asset["segments"]]
                if "Dead" in field and refs:
                    terminal = death_sequence(asset, clips)
                    if clips[terminal.partition(".")[0]]["skeleton"] == skeleton:
                        yield actor, "death", terminal
            for seq in refs:
                clip = clips.get(seq.partition(".")[0])
                if clip and clip["source"] == "AnimSequence" and clip["skeleton"] == skeleton:
                    yield actor, "authored_animation", seq


def particle_rejection(clip, asset, socket, data, objects, timed):
    if objects.get(asset.partition(".")[0]) != (asset.partition(".")[2], "ParticleSystem"):
        return "missing typed particle"
    silk_shot = clip == ENEMY + "1070Gokouge/Animations/A_1070_Shot"
    item = asset.startswith(EFFECT + "Item/") or asset == ASSAULT
    extra = {"1160Onituchibashi": EFFECT + "Character/Reg/PS_Reg_Atk4_02.PS_Reg_Atk4_02",
             "1680Tiare": EFFECT + "Common/Blood/PS_Blood_S.PS_Blood_S"}
    regular = item or asset.startswith(EFFECT + "Enemy/") or asset == extra.get(family(clip))
    if timed:
        story = asset.partition(".")[0].removeprefix(EFFECT + "Sequence/")
        allowed = asset.startswith(EFFECT + "Enemy/") or clip.split("/")[-1] in STORY_FX.get(story, set())
        if not socket or data.get("HideByDistance", 0) or len(data.get("HideByMaps", [])) > 128:
            return "unverified timed state"
    else:
        allowed = asset in SILK if silk_shot else regular
    if not allowed:
        return "particle whitelist"
    if not canonical(asset, EFFECT):
        return "particle path"
    if not (re.fullmatch("[A-Za-z0-9_-]{0,64}", socket) or socket == "@00"):
        return "socket"
    for key, lo, hi in (("LocationOffset", -2500, 2500), ("RotationOffset", -36000, 36000), ("Scale", 0, 10)):
        if any(not lo <= component <= hi for component in data.get(key, {}).values()):
            return key
    return ""


def cue_type(cls):
    if cls == "MIAAN_PlayEnemySe":
        return "sound"
    if cls in BURSTS:
        return "burst"
    if cls in TIMED:
        return "timed"
    if "Particle" in cls or "Trail" in cls:
        return "state_fx"
    if "FootEffect" in cls or "SpawnBP" in cls:
        return "script_fx"
    if cls.endswith(("Se", "Sound", "Voice")):
        return "other_sound"
    return "other"


def events(package, exports, clip, objects, limits):
    """Simulate the guest readers on an entire sequence, in cooked event order."""
    props = clip["Properties"]
    events = props.get("Notifies", [])
    sounds, bursts, timed = [], 0, 0
    for index, event in enumerate(events):
        ref = event.get("Notify") or event.get("NotifyStateClass")
        obj = local_object(exports, ref) if ref else {}
        cls = obj.get("Type", event.get("NotifyName", ""))
        data = obj.get("Properties", {})
        category = cue_type(cls)
        asset = path_of(data.get("PSTemplate") or data.get("PSTemplate_DEPRECATED") or data.get("Sound"))
        socket = data.get("SocketName", "")
        if socket == "None":
            socket = ""
        kind = str(data.get("Kind", "FOOTSTEP")).split("::")[-1] if category == "sound" else ""
        sound_id = data.get("ID", 0) if kind else ""
        t = event["LinkValue"]
        at = min(props["SequenceLength"], max(0, t + event.get("TriggerTimeOffset", 0)))
        reject = ""
        if clip["Type"] != "AnimSequence":
            reject = "montage event"
        elif category != "timed" and (not event.get("Notify") or category not in {"sound", "burst"}):
            reject = "state or other class"
        elif len(events) > limits["events"]:
            reject = "event count"
        elif event.get("CachedLinkMethod") != "EAnimLinkMethod::Absolute" or not 0 <= t <= props["SequenceLength"]:
            reject = "time or link"
        elif category == "sound":
            if len(sounds) >= limits["sounds"]:
                reject = "sound limit"
            elif kind not in KINDS or not 0 <= sound_id <= 63:
                reject = "kind or id"
            elif any(k == kind and i == sound_id and abs(tm - at) < .001 for k, i, tm in sounds):
                reject = "duplicate"
            else:
                sounds.append((kind, sound_id, at))
        elif category == "timed":
            stop = t + event.get("Duration", 0) + event.get("EndTriggerTimeOffset", 0)
            if event.get("Notify") or path_of(event.get("LinkedSequence")).partition(".")[0] != package:
                reject = "not a local state"
            elif not at < min(stop, props["SequenceLength"]) or timed >= limits["timed"]:
                reject = "interval or state limit"
            else:
                reject = particle_rejection(package, asset, socket, data, objects, True)
                timed += not reject
        elif bursts >= limits["bursts"]:
            reject = "burst limit"
        else:
            reject = particle_rejection(package, asset, socket, data, objects, False)
            bursts += not reject
        yield dict(family=family(package), package=package, source=clip["Type"], event=index,
                   time_s=round(at, 6), notify=cls, category=category, kind=kind, sound_id=sound_id,
                   duration_s=event.get("Duration", 0), particle=asset, socket=socket,
                   trail_begin=data.get("FirstSocketName", ""), trail_end=data.get("SecondSocketName", ""),
                   spawn_class=path_of(data.get("SpawnClass")),
                   hide_maps="|".join(map(str, data.get("HideByMaps", []))),
                   reader=reject or "candidate")


def source_limits():
    bridge = (SRC / "game_bridge.cpp").read_text(encoding="utf-8")
    types = (SRC / "types.hpp").read_text(encoding="utf-8")
    cap = int(re.search(r"MaxEnemyClipCues = (\d+)", types)[1])
    markers = ('Notifies", L"/Script/Engine.AnimNotifyEvent", 128', "stock_enemy_notify_socket(",
               "MIAAN_PlayEnemySe", "enemy_clip_burst(", "PS_Reg_Atk4_02", "PS_Blood_S", "HideByMaps",
               "enemy ? MaxEnemyClipCues", "SoundMark, MaxEnemyClipCues", "replica.timed.read(", "replica.timed.show(")
    for marker in markers:
        if marker not in bridge:
            raise ValueError(f"Review guest cue rules in game_bridge.cpp for {marker}")
    timed = (SRC / "enemy_timed_effects.inc").read_text(encoding="utf-8")
    for marker in (*TIMED, *STORY_FX, "enemy_notify_visible(", "LinkedSequence"):
        if marker not in timed:
            raise ValueError(f"Review timed particle rules for {marker}")
    return dict(sounds=cap, bursts=cap, events=128, timed=int(re.search(r"cues_.size\(\) < (\d+)", timed)[1]))


def read_packages(catalog, cooked, objects, limits):
    clips = {}
    for row in read_csv(catalog / "assets.csv"):
        package = row["asset_path"]
        if not package.startswith((ENEMY, FISH)) or not ANIM.intersection(row["class"].split(", ")):
            continue
        path = cooked / (row["source_file"] + ".json")
        exports = json.loads(path.read_text(encoding="utf-8-sig"))
        clip, = [o for o in exports if o["Type"] in ANIM]
        props = clip["Properties"]
        if len(exports) != int(row["export_count"]):
            raise ValueError(f"Incomplete export list for {package}")
        clips[package] = dict(source=clip["Type"], name=clip["Name"],
                              length=props.get("SequenceLength", 0),
                              additive=props.get("AdditiveAnimType", "").split("::")[-1],
                              skeleton=path_of(props.get("Skeleton")).partition(".")[0],
                              rate=props.get("RateScale", 1), slots=len(props.get("SlotAnimTracks", [])),
                              segments=[segment
                                        for track in props.get("SlotAnimTracks", [])
                                        for segment in track["AnimTrack"]["AnimSegments"]],
                              events=list(events(package, exports, clip, objects, limits)))
    # The SDK recovery manifest independently records the retail notify count.
    manifest = catalog.parent / "animation-recovery.jsonl"
    if manifest.exists():
        with manifest.open(encoding="utf-8-sig") as stream:
            records = (json.loads(line) for line in stream if "/Enemies/" in line or "/Fishes/" in line)
            expected = {r["package"]: r["notify_validation"]["source_events"] for r in records if r["package"] in clips}
        for path, clip in clips.items():
            if clip["source"] == "AnimSequence" and expected.get(path) != len(clip["events"]):
                raise ValueError(f"SDK notify inventory mismatch for {path}")
    return clips


def load_package(cooked, path):
    name = cooked / ASSET_ROOT / (path.removeprefix("/Game/") + ".uasset.json")
    if name.exists():
        return json.loads(name.read_text(encoding="utf-8-sig"))
    return []


def check_sockets(cooked, clips):
    skeletons = {}
    for clip in clips.values():
        name = clip["skeleton"]
        if name not in skeletons:
            names = set()
            for obj in load_package(cooked, name):
                if obj["Type"] == "Skeleton":
                    names.update(b["Name"].lower() for b in obj["ReferenceSkeleton"]["FinalRefBoneInfo"])
                if obj["Type"] == "SkeletalMeshSocket":
                    names.add(obj["Properties"]["SocketName"].lower())
            skeletons[name] = names
        for e in clip["events"]:
            e["skeleton"] = name
            e["socket_evidence"] = ""
            if e["category"] in {"burst", "timed"} and e["socket"]:
                e["socket_evidence"] = ("unverified" if not skeletons[name] else
                                        "present" if e["socket"].lower() in skeletons[name] else "not on skeleton")


def sound_waves(bank, kind, sound_id, objects):
    """Check for at least one typed stock wave through the Kind/ID switches.

    UE SoundNodeSwitch child 0 is the fallback. Random and other conditional
    branches are a union of possibilities. Nothing here establishes audibility.
    """
    switches = {"Kind": KINDS.index(kind), "ID": sound_id}

    def walk(ref):
        if not ref:
            return set()
        node = local_object(bank, ref)
        props = node.get("Properties", {})
        if node["Type"] == "SoundNodeWavePlayer":
            wave = props.get("SoundWaveAssetPtr", {}).get("AssetPathName", "")
            package, _, export = wave.partition(".")
            return {wave} if objects.get(package) == (export, "SoundWave") else set()
        children = props.get("ChildNodes", [])
        key = props.get("IntParameterName")
        if node["Type"] == "SoundNodeSwitch" and key in switches and children:
            index = switches[key] + 1
            return walk(children[index if index < len(children) else 0])
        return set().union(*(walk(child) for child in children))

    cue, = [obj for obj in bank if obj["Type"] == "SoundCue"]
    return walk(cue["Properties"].get("FirstNode"))


def families(row):
    actor = family(row["actor_blueprint"])
    mesh = family(row["mesh"])
    roots = {actor, mesh} - {"", "AI"}
    if mesh == "1250Fuchiitachi":
        roots.add("1180Fuchiitachi")
    return roots


def eligible(row, package, clip, skeletons):
    mesh = row["mesh"]
    if row["kind"] in ("fish", "special_fauna") or not mesh:
        return False
    known = {"1050Tuchibashi": "1160Onituchibashi", "1250Fuchiitachi": "1180Fuchiitachi",
             "1390HoudaiShokubutsu": "1370HoudaiShokubutsu"}
    root = family(mesh)
    allowed = {known.get(root, root)}
    if root in {"1430Kurage", "1440Kurage"}:
        allowed.add("1450Kurage")
    if mesh == GAME + "Characters/0041Ozen/Meshes/SK_0041_Body.SK_0041_Body":
        allowed = {"1650Ozen"}
    elif mesh == ENEMY + "1610Interferer2/Mashes/SK_1610_Body.SK_1610_Body":
        allowed = {"1610Interferer2"}
    elif "/Meshes/" not in mesh or not mesh.startswith(ENEMY):
        return False
    if not (clip["skeleton"] and clip["skeleton"] == skeletons.get(mesh.partition(".")[0])):
        return False
    path = package + "." + clip["name"]
    return (clip["additive"] in ("", "AAT_None") and 0 < clip["length"] <= 600
            and any(package.startswith(ENEMY + key + "/Animations/") for key in allowed)
            and len(path) <= 192 and re.fullmatch(r"[A-Za-z0-9_./-]+", path)
            and package.split("/")[-1].lower() == clip["name"].lower())


def audit(args):
    limits = source_limits()
    objects, skeletons, components = read_catalog(args.catalog)
    clips = read_packages(args.catalog, args.cooked, objects, limits)
    check_sockets(args.cooked, clips)
    bp = components + list(blueprint_sites(args.catalog))
    all_events = [e for c in clips.values() for e in c["events"]]
    write_csv(args.details / "cue-clips.csv", (
        dict(package=package, source=clip["source"], export=clip["name"], skeleton=clip["skeleton"],
             additive=clip["additive"], length=clip["length"], rate=clip["rate"], events=len(clip["events"]),
             sequences="|".join(path_of(seg.get("AnimReference")) for seg in clip["segments"]))
        for package, clip in clips.items()))
    write_csv(args.details / "cue-events.csv", all_events)
    write_csv(args.details / "cue-blueprints.csv", bp)
    results, switches, banks, defaults, cases = [], {}, {}, [], set()
    for row in read_csv(args.animals):
        actor = row["actor_blueprint"]
        roots = families(row)
        cdo = properties(actor, args.cooked)
        fields = {key: path_of(cdo[key]) for key in PRESENTATION if key in cdo}
        assets = {key: asset for key, asset in fields.items() if asset}
        actor_cases = set()
        if row["kind"] == "enemy_fauna" and actor:
            skeleton = skeletons[row["mesh"].partition(".")[0]]
            actor_cases.update(native_cases(actor, cdo, assets, skeleton, clips))
            cases.update(actor_cases)
        if fields:
            defaults.append(dict(stock_variant=row["stock_variant"], **{key: fields.get(key, "") for key in PRESENTATION}))
        bank = assets.get("EnemySoundAsset", "")
        for field, path in assets.items():
            root, cls = (EFFECT, "ParticleSystem") if field == "BloodyEffectParticle" else (SOUND, "SoundCue")
            if not canonical(path, root) or objects.get(path.partition(".")[0]) != (path.partition(".")[2], cls):
                raise ValueError(f"Unexpected {field} asset for {actor}: {path}")
        if bank and bank not in banks:
            banks[bank] = load_package(args.cooked, bank.partition(".")[0])
            if not banks[bank]:
                raise ValueError(f"Missing cooked sound bank {bank}")
        sequences = {p: c for p, c in clips.items() if family(p) in roots and c["source"] == "AnimSequence"}
        montages = [c for p, c in clips.items() if family(p) in roots and c["source"] == "AnimMontage"]
        usable = [c for p, c in sequences.items() if eligible(row, p, c, skeletons)]
        sequence_events = [e for c in sequences.values() for e in c["events"]]
        montage_events = [e for c in montages for e in c["events"]]
        matches = [e for c in usable for e in c["events"] if e["reader"] == "candidate"]
        sounds = [e for e in matches if e["category"] == "sound"]
        bursts = [e for e in matches if e["category"] == "burst"]
        timed = [e for e in matches if e["category"] == "timed"]
        waves = 0
        if banks.get(bank):
            for event in sounds:
                key = bank, event["kind"], event["sound_id"]
                if key not in switches:
                    switches[key] = sound_waves(banks[bank], *key[1:], objects)
                waves += bool(switches[key])
        seq = Counter(e["category"] for e in sequence_events)
        mnt = Counter(e["category"] for e in montage_events)
        calls = [site["operation"] for site in bp if site["family"] in roots]
        local = set()
        if row["kind"] == "special_fauna" and actor:
            local.update(site["asset"] for site in components if site["source"].startswith(GIMMICK))
        if row["kind"] == "ambient_fauna":
            local.update(site["asset"] for site in components if site["source"] == actor.partition(".")[0])
            if not actor:
                package = row["evidence"].split(";")[0]
                local.add(package + "." + objects[package][0])
        projectile = {"BP_1070Gokouge": "strand (specific placements)", "BP_1370Houdai": "seed",
                      "BP_1371Houdai": "seed"}.get(row["stock_variant"], "")
        results.append(dict(
            kind=row["kind"], stock_id=row["stock_id"], stock_variant=row["stock_variant"], name=row["name"],
            families="|".join(sorted(roots)), sequences=len(sequences), compatible_sequences=len(usable),
            montages=len(montages), sequence_events=len(sequence_events), montage_events=len(montage_events),
            fauna_cdo_sequences=sum(role == "authored_animation" for _, role, _ in actor_cases),
            fauna_death_clips="|".join(sorted(asset.partition(".")[2] for _, role, asset in actor_cases if role == "death")),
            sound_bank=bank, impact_fields=sum(k in assets for k in IMPACTS),
            cleared_fields="|".join(key for key, value in fields.items() if not value),
            blood=assets.get("BloodyEffectParticle", ""), sequence_sounds=seq["sound"],
            candidate_sounds=len(sounds) if bank else 0, sounds_with_wave=waves if banks.get(bank) else "",
            sequence_bursts=seq["burst"], candidate_bursts=len(bursts),
            unresolved_sockets=sum(e["socket_evidence"] == "not on skeleton" for e in bursts),
            unchecked_sockets=sum(e["socket_evidence"] == "unverified" for e in bursts),
            map_filtered_bursts=sum(bool(e["hide_maps"]) for e in bursts),
            sequence_timed=seq["timed"], candidate_timed=len(timed),
            timed_story=sum(e["particle"].startswith(EFFECT + "Sequence/") for e in timed),
            timed_map_filtered=sum(bool(e["hide_maps"]) for e in timed),
            timed_socket_unconfirmed=sum(e["socket_evidence"] != "present" for e in timed),
            sequence_timed_or_trail=seq["timed"] + seq["state_fx"], sequence_trails=seq["state_fx"],
            sequence_script_fx=seq["script_fx"],
            sequence_other_audio=seq["other_sound"], montage_audio=mnt["sound"] + mnt["other_sound"],
            montage_fx=mnt["burst"] + mnt["timed"] + mnt["state_fx"] + mnt["script_fx"],
            family_bp_sound_calls=sum(op.startswith(("PlayEnemySe", "PlaySound", "SpawnSound")) for op in calls),
            family_bp_emitter_calls=sum(op.startswith("SpawnEmitter") for op in calls),
            family_bp_particle_templates=calls.count("Template"), projectile_adapter=projectile,
            ambient_or_gimmick="|".join(sorted(local)), live="not tested"))
    write_csv(args.details / "cue-defaults.csv", defaults)
    write_csv(args.details / "cue-switches.csv", (
        dict(bank=key[0], kind=key[1], sound_id=key[2], waves="|".join(sorted(waves)))
        for key, waves in sorted(switches.items())))
    with (args.details / "native-references.tsv").open("w", encoding="utf-8", newline="") as stream:
        writer = csv.writer(stream, delimiter="\t", lineterminator="\n", quoting=csv.QUOTE_ALL)
        writer.writerow(("actor_blueprint", "case", "asset"))
        writer.writerows(sorted(cases))
    print("Native cases", Counter(case for actor, case, asset in cases))
    write_csv(args.output, results)
    print(f"{len(results)} variants, {len(clips)} packages, {len(all_events)} events, {limits}")
    print(Counter((e["category"], e["reader"]) for e in all_events))
    print(f"{sum(bool(waves) for waves in switches.values())}/{len(switches)} bank selections have a wave")
    roots = {key for row in results if row["kind"] == "enemy_fauna" for key in row["families"].split("|") if key}
    fauna = [event for event in all_events if event["family"] in roots]
    counts = Counter(clip["source"] for package, clip in clips.items() if family(package) in roots)
    print(f"Enemy fauna only, {len(roots)} family folders, {len(fauna)} distinct events, {counts}")
    print(Counter((e["category"], e["reader"]) for e in fauna))
    bursts = [e for e in fauna if e["category"] == "burst" and e["source"] == "AnimSequence"]
    print("Skeleton evidence", Counter(e["socket_evidence"] or "no socket" for e in bursts))
    print("Fauna Blueprint sites", Counter(site["operation"] for site in bp if site["family"] in roots))
    fauna_banks = {r["sound_bank"] for r in results if r["kind"] == "enemy_fauna" and r["sound_bank"]}
    selections = [waves for (bank, _, _), waves in switches.items() if bank in fauna_banks]
    print(f"Across {len(fauna_banks)} fauna banks, {sum(map(bool, selections))}/{len(selections)} selections reach a wave")


if __name__ == "__main__":
    csv.field_size_limit(64 * 1024 * 1024)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--catalog", required=True, type=Path, help="Data Toolkit exports/catalog")
    parser.add_argument("--cooked", required=True, type=Path, help="CueExporter parse output containing MadeInAbyss-BSFD/")
    parser.add_argument("--animals", type=Path, default=HERE / "animals.csv")
    parser.add_argument("--output", type=Path, default=HERE / "cue-results.csv")
    parser.add_argument("--details", type=Path, default=HERE.parent / "temp/creature-cues")
    audit(parser.parse_args())
