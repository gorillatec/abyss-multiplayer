"""Audit cooked attack data and exercise the production Session. Does not run the game.

From a Visual Studio x64 developer prompt, build combat.cpp and src/session.cpp
together with /std:c++17 /EHsc /I src. Place build products under tests/temp.
Run combat.py COOKED SDK RUNNER where COOKED is the CueExporter parse directory
ending in Content/MadeInAbyss and SDK contains Source/MadeInAbyss. Include Core/AI,
Core/Characters/Enemy, Core/Database and Enemies in the cooked export.
"""

import argparse
import csv
import json
import subprocess
from collections import Counter
from functools import cache
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = "/Game/MadeInAbyss/"
KINDS = {"enemy_fauna", "plant_hazard"}


def package(ref):
    return ref["ObjectPath"].split(".")[0].replace("MadeInAbyss-BSFD/Content/", "/Game/")


def name(ref):
    return ref["ObjectName"].split("'")[1].split(":")[-1]


@cache
def exports(root, path):
    if not path.startswith(ROOT):
        raise ValueError(f"Unexpected package {path}")
    file = root / (path.removeprefix(ROOT) + ".uasset.json")
    objects = json.loads(file.read_bytes())
    return {o["Name"]: o for o in objects}


def enemy_defaults(root, actor):
    """Follow cooked SuperStruct links and apply the child's overrides last."""
    path, cls = actor.split(".")
    defaults = {}
    while path.startswith(ROOT):
        objects = exports(root, path)
        parent = objects[cls]["SuperStruct"]
        defaults = {**objects["Default__" + cls].get("Properties", {}), **defaults}
        path, cls = package(parent), name(parent)
    if (path, cls) != ("/Script/MadeInAbyss", "MIAEnemyBase"):
        raise ValueError(f"Unexpected damage base for {actor}: {path}.{cls}")
    return defaults


def montage(root, ref):
    obj = exports(root, package(ref))[name(ref)]
    if obj["Type"] != "AnimMontage":
        raise ValueError(f"Expected a montage: {ref}")
    return obj["Name"]


def death_pose(root, mesh, death):
    """Resolve the final sequence sampled by sample_presentation for the cooked normal death."""
    if not death:
        return "-", 0
    props = exports(root, package(death))[name(death)]["Properties"]
    track, = props["SlotAnimTracks"]
    segment = track["AnimTrack"]["AnimSegments"][-1]
    end = segment["StartPos"] + segment["AnimEndTime"] - segment["AnimStartTime"]
    if segment["AnimPlayRate"] != 1 or segment["LoopingCount"] != 1 or abs(end - props["SequenceLength"]) > 0.01:
        raise ValueError(f"Review terminal montage segment: {name(death)}")
    clip = segment["AnimReference"]
    sequence = exports(root, package(clip))[name(clip)]
    path, obj = mesh.split(".")
    body = exports(root, path)[obj]
    if (sequence["Type"] != "AnimSequence" or body["Type"] != "SkeletalMesh" or
            body["Properties"]["Skeleton"] != sequence["Properties"]["Skeleton"]):
        raise ValueError(f"Incorrect death asset or skeleton: {mesh} and {name(clip)}")
    return f"{package(clip)}.{name(clip)}", max(0, segment["AnimEndTime"] - 0.015)


def tree_evidence(root, tree):
    """Walk the same reachable composites as reads_party_target in enemy_guest_target.inc.

    AttackID on a task or its cooked template is evidence for one slot. Other attacks
    may be selected in native code, Blueprint graphs or another tree.
    """
    objects = exports(root, package(tree))
    pending = [objects[name(tree)]["Properties"]["RootNode"]]
    flags, attacks, montages, keys = [], set(), set(), set()
    for node in pending:
        props = objects[name(node)]["Properties"]
        services = props.get("Services", [])
        children = props.get("Children", [])
        if len(pending) > 128 or len(services) > 32 or len(children) > 64:
            raise ValueError(f"Target service traversal limit exceeded: {name(tree)}")
        for link in services:
            service = objects[name(link)]
            fields = service.get("Properties", {})
            if (service["Type"] == "MIABTS_FindTerritoryTarget" and
                    fields.get("Observed", {}).get("SelectedKeyName") == "TargetActor"):
                flags.append(fields.get("bPlayerOnly", False))  # SDK default checked below
        for child in children:
            if child.get("ChildComposite"):
                pending.append(child["ChildComposite"])
            if not child.get("ChildTask"):
                continue
            task = objects[name(child["ChildTask"])]
            template = task.get("Template")
            fields = task.get("Properties", {})
            if template and package(template).startswith((ROOT + "Core/AI/", ROOT + "Enemies/")):
                defaults = exports(root, package(template))[name(template)].get("Properties", {})
                fields = {**defaults, **fields}
            for key in ("TargetKey", "TargetActorKey"):
                target = fields.get(key)
                if isinstance(target, dict):
                    target = target.get("SelectedKeyName")
                if target and target != "None":
                    keys.add(f"{fields.get('AttackID', task['Type'])}={target}")
            if "AttackID" not in fields:
                continue
            slot = fields["AttackID"]
            attacks.add(slot)
            for key in ("Montages", "Montage", "StartLoopMontage", "AttackMontage"):
                refs = fields.get(key)
                for ref in refs if isinstance(refs, list) else [refs]:
                    if ref:
                        montages.add(f"{slot}={montage(root, ref)}")
    selector = "player only" if any(flags) else "party candidate" if flags else "no match"
    return selector, attacks, sorted(montages), sorted(keys)


def target_route(variant, fields, tree, selector):
    """Static prerequisites for guest_target_range. Spawner and live state are separate."""
    if fields.get("bSpawnSequence"):
        return "sequence excluded"
    if variant == "BP_1650Ozen":
        return "Deep challenge only"
    if variant == "BP_1070Gokouge":
        if selector != "party candidate":
            raise ValueError("Recheck Silkfang targeting")
        return "verified Silkfang outside QTE"
    special = {
        "BP_1050Tuchibashi": "BT_1160Onituchibashi",
        "BP_1160Onituchibashi": "BT_1160Onituchibashi",
        "BP_1100Nakikabane": "BT_1100Nakikabane",
        "BP_1202Chou": "BT_1202Chou",
    }
    if variant in special:
        if tree != special[variant] or (variant != "BP_1100Nakikabane" and not fields.get("bSetTargetActor")):
            raise ValueError(f"Player-zero targeting prerequisites changed: {variant}")
        return "player-zero adapter"
    if variant in ("BP_1180Fuchiitachi", "BP_1210Hachidori", "BP_1400Tsurufurisou", "BP_1410Tsurufurisou"):
        return "explicit class"
    return "party candidate" if selector == "party candidate" else "no matching admission rule"


def check_silkfang_sources():
    """Static wiring check only. The owner must verify the encounter at contact time."""
    src = HERE.parents[1] / "src"
    bridge = (src / "game_bridge.cpp").read_text(encoding="utf-8")
    contact = bridge.split("std::optional<GuestMeleeContact> melee_contact(", 1)[1].split("\n    }", 1)[0]
    if "stock_silkfang_mesh" in contact or "replica.suspended_collision" not in contact:
        raise ValueError("Recheck Silkfang guest contact filtering")
    for file, signature, check in (
        ("game_bridge.cpp", "AActor* live_enemy(", "authoritative_spawn_source(target, world)"),
        ("enemy_guest_target.inc", "bool stock_ambient_guest_damage_source(", "authoritative_spawn_source(enemy, world)"),
        ("guest_enemy_view.inc", "AActor* authoritative_spawn_source(", "silkfang && enemy_has_no_qte(enemy)"),
        ("guest_enemy_view.inc", "bool verified_event_resident(", "view_only_silkfang(enemy, world)"),
        ("enemy_damage.inc", "bool ordinary_enemy_damage_target(", "verified_event_resident(enemy, spawner)"),
    ):
        body = (src / file).read_text(encoding="utf-8").split(signature, 1)[1].split("\n}", 1)[0]
        if check not in body:
            raise ValueError(f"Recheck native contact path in {file}: {signature}")


def build(root, catalog):
    monsters = exports(root, ROOT + "Core/Database/DT_MonsterInfomation")["DT_MonsterInfomation"]["Rows"]
    routes = exports(root, ROOT + "Core/Database/DT_EnemyGameoverInfo")["DT_EnemyGameoverInfo"]["Rows"]
    if {str(m["Id"]) for m in monsters.values()} != {r["stock_id"] for r in catalog if r["stock_id"] and r["kind"] != "fish"}:
        raise ValueError("Inventory and monster table IDs differ")
    records, cases = [], {}
    for r in catalog:
        species, variant = r["stock_id"], r["stock_variant"]
        monster = monsters.get("Mons_" + species, {})
        slots, effects = {}, []
        for slot, hit in enumerate(monster.get("AttackInfomations", []), 1):
            if hit["AttackPower"] > 0:
                slots[slot] = hit["AttackPower"]
            for field, chance in (("FractureSite", "FractureProbability"), ("AbnormalState", "OccurAbnormal")):
                if hit[chance] > 0:
                    effects.append(f"{slot}={hit[field].split('_')[-1]}({hit[chance]:g}%)")
        row = {k: r[k] for k in ("kind", "stock_id", "name", "stock_variant", "retail_status")}
        row.update(stock_slot_power=" ".join(f"{i}={p:g}" for i, p in slots.items()),
                   stock_effects=" ".join(effects), behavior_tree="", territory_target="", task_attack_ids="",
                   task_attack_montages="", task_target_keys="", death_montages="", death_terminal="",
                   mesh_corpse_fallback="",
                   player_death_rows=" ".join(key for key in routes if key.startswith("EG_" + species + "_")),
                   guest_target_candidate="", melee_class_check="", session_melee_both="", session_damage_count="",
                   session_hp_death_retire="", live_gameplay="not run")
        records.append(row)
        if r["kind"] not in KINDS and variant != "BP_1650Ozen":
            continue
        if not r["actor_blueprint"]:
            row.update(guest_target_candidate="unmapped", melee_class_check="unmapped")
            continue
        fields = enemy_defaults(root, r["actor_blueprint"])
        if str(fields.get("EnemyID", 1010)) != species:
            raise ValueError(f"Stock species mismatch: {variant}")
        tree = fields.get("BTAsset")
        if tree:
            selector, attacks, montages, keys = tree_evidence(root, tree)
            if missing := attacks - slots.keys():
                raise ValueError(f"{variant} has AttackID values with no positive table power: {missing}")
            row.update(behavior_tree=name(tree), territory_target=selector,
                       task_attack_ids=" ".join(map(str, sorted(attacks))), task_attack_montages=" ".join(montages),
                       task_target_keys=" ".join(keys))
        row["death_montages"] = " ".join(montage(root, fields[k]) for k in
            ("DeadAsset", "DeadAssetQTE", "NumbnessDeadAsset") if fields.get(k))
        row["guest_target_candidate"] = target_route(variant, fields, row["behavior_tree"], row["territory_target"])
        row["melee_class_check"] = ("sequence excluded" if fields.get("bSpawnSequence") else
                                    "damage disabled" if fields.get("bCanBeDamaged") is False else
                                    "MIAEnemyBase with live guards")
        # Even sequence-only classes exercise the packet codec. This bypasses native actor admission.
        if variant in cases or not r["mesh"]:
            raise ValueError(f"Invalid combat fixture: {variant}")
        terminal, position = death_pose(root, r["mesh"], fields.get("DeadAsset"))
        # The viewer of loose loot has the mesh only. Yellow and Blue Croakers share that mesh.
        fallback = terminal
        if variant == "BP_1192YellowFrog":
            blue = cases["BP_1190BlueFrog"]
            if blue[2] != r["mesh"]:
                raise ValueError("Recheck the Yellow Croaker's mesh-only fallback")
            fallback = blue[4]
        row.update(death_terminal=terminal.split(".")[-1], mesh_corpse_fallback=fallback.split(".")[-1])
        cases[variant] = [variant, species, r["mesh"], monster["PhysicalStrength"],
                          terminal, position, fallback, *slots.values()]
    return records, cases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cooked", type=Path)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("runner", type=Path)
    parser.add_argument("--output", type=Path, default=HERE / "combat.csv")
    args = parser.parse_args()
    check_silkfang_sources()
    source = args.sdk / "Source/MadeInAbyss/Private"
    for file, field in (("MIABTS_FindTerritoryTarget", "bPlayerOnly = false"), ("MIAEnemyBase", "EnemyId = 1010"),
                        ("MIAAICharacterBase", "bSpawnSequence = false")):
        if field not in (source / (file + ".cpp")).read_text(encoding="utf-8-sig"):
            raise ValueError(f"Recheck SDK fallback {field}")
    with (HERE / "animals.csv").open(encoding="utf-8-sig", newline="") as stream:
        rows, cases = build(args.cooked, list(csv.DictReader(stream)))
    fixtures = "".join(" ".join(map(str, case)) + "\n" for case in cases.values())
    result = subprocess.run([args.runner.resolve()], input=fixtures, text=True, stdout=subprocess.PIPE, timeout=60)
    if result.returncode or not cases or result.stdout.splitlines() != [f"{key}\tpass" for key in cases]:
        raise RuntimeError(f"Combat regression failed: {result.stdout[-200:]}")
    for row in rows:
        if case := cases.get(row["stock_variant"]):
            row.update(session_melee_both="pass", session_damage_count=len(case) - 7, session_hp_death_retire="pass")
    with args.output.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=rows[0], lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    print(f"{len(rows)} inventory rows, {len(cases)} Session cases, {sum(len(c) - 7 for c in cases.values())} damage events")
    print(Counter(r["guest_target_candidate"] for r in rows if r["kind"] == "enemy_fauna"))


if __name__ == "__main__":
    main()
