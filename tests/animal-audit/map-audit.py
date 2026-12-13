"""Static retail spawner audit. Run with Python 3.10+ and VS 2022.

Inputs: game.sqlite, SDK C++ defaults, and effective retail CUE4Parse JSONs
for all placed spawner maps and Core/AI/Spawner/BP_Spawn*. Use --cooked to
select the folder containing Maps and Core. No game or runtime is required.
Use --check to re-evaluate the committed rows without SDK or cooked files.
The placement, event and special resident guards execute native code. Reflected fields are
modeled from SDK constructors, cooked Blueprint defaults and placed overrides.
A route is conditional on actual world, campaign, owner, live state and class.
"""
import argparse
import csv
import json
import re
import sqlite3
import subprocess
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TEMP = ROOT / "tests/temp/map-audit-129"
GAME = "/Game/MadeInAbyss/"
MAPS = GAME + "Maps/"
AI = GAME + "Core/AI/Spawner/"


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def save(path, rows):
    with path.open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=rows[0], lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def placement_checks(rows, vs):
    """Compile the production path and event guards for every placed object."""
    TEMP.mkdir(parents=True, exist_ok=True)
    types = (ROOT / "src/types.hpp").read_text(encoding="utf-8")
    kinds = re.search(r"enum class StockSpawnerPlacement\s*{([^}]+)}", types)[1]
    names = [kind.strip() for kind in kinds.split(",") if kind.strip()]
    variants = re.search(r"enum class ResidentSpawner\s*{([^}]+)}", types)[1]
    residents = [kind.strip() for kind in variants.split(",") if kind.strip()]
    source = (ROOT / "src/guest_enemy_view.inc").read_text(encoding="utf-8")
    normalize = re.search(r"std::wstring_view stock_blueprint_package\(.*?\n}", source, re.S)[0]
    bridge = (ROOT / "src/game_bridge.cpp").read_text(encoding="utf-8")
    executor = (ROOT / "src/guest_spawn_executor.inc").read_text(encoding="utf-8")
    helpers = [normalize, re.search(r"constexpr std::wstring_view MapDirectory = [^;]+;", bridge)[0],
               re.search(r"std::uint32_t travel_level\(.*?\n}", bridge, re.S)[0],
               re.search(r"std::uint32_t cooked_spawn_level\(.*?\n}", executor, re.S)[0],
               re.search(r"std::uint64_t placement_key\(.*?\n}", executor, re.S)[0]]
    program = r'''
#include "server_save_game.hpp"
#include <set>
#include <iostream>
using namespace abyss;
// RESOLVE
int main() {
    std::wstring path, type, enemy;
    std::set<std::uint64_t> keys;
    int invoke, battle;
    while (std::wcin >> path >> type >> enemy >> invoke >> battle) {
        auto kind = abyss::stock_spawner_placement(path);
        const auto full = std::wstring(MapDirectory) + path;
        if (!keys.insert(placement_key(full)).second) return 2;
        if (kind != StockSpawnerPlacement::unsupported) {
            const auto digits = path.substr(0, 2);
            const auto root = std::wstring(MapDirectory) + digits + L"/Map" + digits;
            if (!cooked_spawn_level(full) || cooked_spawn_level(full) != travel_level(root)) return 3;
        }
        std::cout << static_cast<int>(kind) << ' '
                  << static_cast<int>(abyss::stock_resident_spawner(path,
                      stock_blueprint_package(type, L"/Game/MadeInAbyss/Core/AI/Spawner/"),
                      stock_blueprint_package(enemy, L"/Game/MadeInAbyss/Enemies/"), invoke != 0)) << ' '
                  << abyss::stock_spawner_event_flags(kind, invoke != 0, battle != 0) << '\n';
    }
}
'''
    (TEMP / "paths.cpp").write_text(program.replace("// RESOLVE", "\n".join(helpers)), encoding="utf-8")
    (TEMP / "build.cmd").write_text(
        (f'@call "{vs}/VC/Auxiliary/Build/vcvars64.bat" >nul || exit /b 1\n' if vs else '') +
        f'@cl /nologo /EHsc /std:c++20 /I"{ROOT / "src"}" paths.cpp\n')
    subprocess.run(["cmd", "/c", "build.cmd"], cwd=TEMP, check=True)
    inputs = []
    for r in rows:
        path = r["placement"].removeprefix(MAPS)
        cls = AI + r["stock_class"].removesuffix("_C") + "." + r["stock_class"]
        enemy = r["creature_classes"] if r["slots"] == 1 else "-"
        inputs.append(f"{path} {cls} {enemy} {r['invoke'] or 0} {r['battle'] or 0}\n")
    result = subprocess.run([TEMP / "paths.exe"], input=''.join(inputs), capture_output=True, text=True, check=True)
    for row, line in zip(rows, result.stdout.splitlines(), strict=True):
        kind, special, valid = map(int, line.split())
        row.update(path_kind=names[kind], path_flags_match=valid, resident_kind=residents[special])


def object_name(ref):
    return ref["ObjectName"].split("'")[1]


def actor_class(ref):
    package = ref["ObjectPath"].split(".")[0].replace("MadeInAbyss-BSFD/Content/", "/Game/")
    return package + "." + object_name(ref)


def defaults(cooked, sdk):
    native = {}
    for cls in ("Base", "Simple", "Reinforce"):
        body = (sdk / f"Private/MIASpawn{cls}.cpp").read_text()
        for key, value in re.findall(r"this->(\w+) = (true|false|-?\d+);", body):
            native[key] = json.loads(value)
    assert all(key in native for key in ("bInvokeEvent", "bEventBattle", "bCheckStopRandomSpawn",
                                         "RefillConditions", "RefillNum"))
    parents, props = {}, {}
    for file in sorted((cooked / "Core/AI/Spawner").glob("BP_Spawn*.uasset.json")):
        for obj in read(file):
            if obj["Type"] == "BlueprintGeneratedClass":
                parents[obj["Name"]] = object_name(obj["SuperStruct"])
            if obj["Name"] == "Default__" + obj["Type"]:
                props[obj["Type"]] = obj.get("Properties", {})
    assert parents["BP_SpawnSimple_C"] == "MIASpawnSimple"
    assert parents["BP_SpawnRaidEnemyBase_C"] == "MIASpawnRaidEnemy"
    assert "public AMIASpawnSimple" in (sdk / "Public/MIASpawnKassho.h").read_text()
    for cls in parents:
        chain = []
        node = cls
        while node in parents:
            chain.append(node)
            node = parents[node]
        fields = native.copy()
        for level in reversed(chain):
            fields.update(props[level])
        yield cls, (parents[cls], fields)


def inventory(db):
    worlds = dict(db.execute("""select world_asset, parse_status from maps join assets
        on assets.asset_path=maps.world_asset where record_kind='packaged_world' order by 1"""))
    assert worlds and set(worlds.values()) == {"parsed"}, "Unparsed world in catalog"
    assert set(worlds) == {row[0] for row in db.execute("select asset_path from assets where source_file like '%.umap'")}
    # Start from all persistent levels, including roots, gimmick and story packages.
    placed = defaultdict(dict)
    for package, name, cls in db.execute("""select asset_path,name,class from export_objects
        where outer_name like '%:PersistentLevel%' and class like '%spawn%'
        order by asset_path,name"""):
        assert cls.startswith("BP_Spawn"), f"Review unexpected spawn class {cls}"
        assert package in worlds and name not in placed[package]
        placed[package][name] = cls
    records = list(db.execute("""select game_id,sub_id,name,world_asset from maps
        where record_kind='database_row' order by game_id,sub_id"""))
    roots = {world: (int(num), name) for num, sub, name, world in records if world and not int(sub)}
    links = {}
    for root in roots:
        for source, asset in db.execute("""select source_export,target_asset from asset_references
            where source_asset=? and field_path='Properties.WorldAsset.AssetPathName'""", (root,)):
            links[root, asset] = source
    references = defaultdict(list)
    for package in placed:
        for name, target in db.execute("""select source_export,target_path from asset_references
            where source_asset=? and (field_path like 'Properties.SpawnEnemies%.ObjectPath'
                or field_path like 'Properties.FishSpawnInfos%.Fish.ObjectPath')""", (package,)):
            references[package, name].append(target)
    return worlds, placed, records, roots, links, references


def placements(cooked, placed, classes, roots, links, references):
    names = {}
    with (HERE / "animals.csv").open(encoding="utf-8-sig") as source:
        for entry in csv.DictReader(source):
            names[entry["actor_blueprint"]] = entry["name"]
    by_folder = {root.rsplit("/", 1)[0]: root for root in roots}
    tables = {}
    for package, catalog in placed.items():
        file = cooked / (package.removeprefix(GAME) + ".umap.json")
        root = by_folder.get(MAPS + package.removeprefix(MAPS).split("/")[0], "")
        number, title = roots.get(root, ("", "Template"))
        level = package.split("/")[-1]
        stream = "root" if package == root else links.get((root, package), "no root reference")
        objects = [o for o in read(file) if o["Type"].startswith("BP_Spawn")
                   and ":PersistentLevel'" in o.get("Outer", {}).get("ObjectName", "")]
        assert len(objects) == len(catalog) and {o["Name"]: o["Type"] for o in objects} == catalog, package
        for obj in sorted(objects, key=lambda o: o["Name"]):
            name, cls = obj["Name"], obj["Type"]
            assert "RF_WasLoaded" in obj["Flags"] and "RF_ArchetypeObject" not in obj["Flags"]
            assert obj["Class"].split("'")[1].replace("MadeInAbyss-BSFD/Content/", "/Game/") == AI + cls[:-2] + "." + cls
            parent, default = classes[cls]
            overrides = obj.get("Properties", {})
            fields = default | overrides
            fish = cls == "BP_SpawnFish_C"
            explorer = cls == "BP_SpawnExplorer_C"
            reinforce = cls == "BP_SpawnReinforce_C"
            key = "FishSpawnInfos" if fish else "SpawnEnemies"
            species = [actor_class(v["Fish"] if fish else v) if v else "null" for v in fields.get(key, [])]
            direct = [(v["Fish"] if fish else v)["ObjectPath"] for v in overrides.get(key, []) if v]
            assert sorted(direct) == sorted(references[package, name]), (package, name)
            table = fields.get("DataTable")
            table = actor_class(table) if table else ""
            if table and table not in tables:
                asset = table.split(".")[0].removeprefix(GAME)
                data = read(cooked / (asset + ".uasset.json"))[0]
                tables[table] = object_name(data["Properties"]["RowStruct"])
            qte = [k for k in ("QTE_PlayLocation", "QTE_PlayerLocation", "QTE_EnemyLocation") if fields.get(k)]
            supporters = fields.get("QTE_SupporterLocations", [])
            if any(supporters) or len(supporters) > 16:
                qte.append("QTE_SupporterLocations")
            unique = list(dict.fromkeys(species))
            assert all(v in names for v in unique), (package, name, unique)
            yield dict(map_id=number, map=title, sublevel=level, streaming=stream,
                       actor=name, stock_class=cls, parent=parent,
                       creature="|".join(names.get(v, v.split(".")[-1]) for v in unique)
                       or ("Explorer event" if explorer else "no class reference"),
                       source=key if key in overrides else ("Blueprint default" if species else "event"),
                       slots=len(species), creature_classes="|".join(unique),
                       placement=f"{package}.{level}:PersistentLevel.{name}",
                       invoke=int(fields["bInvokeEvent"]), battle=int(fields["bEventBattle"]),
                       stop_random=int(fields["bCheckStopRandomSpawn"]) if parent in (
                           "MIASpawnSimple", "BP_SpawnSimple_C", "MIASpawnKassho", "ASSpawnExplorer") else "",
                       flag_overrides="|".join(k for k in ("bInvokeEvent", "bEventBattle", "bCheckStopRandomSpawn")
                                               if k in overrides),
                       qte="|".join(qte), event_no=fields.get("EventNo", ""),
                       refill_conditions=fields["RefillConditions"] if reinforce else "",
                       refill_num=fields["RefillNum"] if reinforce else "", table=table,
                       row_struct=tables.get(table, ""))


def counts(group):
    values = Counter(r["authority"] for r in group)
    return dict(placed=len(group), ordinary=values["ordinary"], residents=values["resident"],
                encounters=values["encounter"], local=values["local"], fish=values["fish"], explorer=values["explorer"])


def report(records, worlds, rows):
    grouped = defaultdict(list)
    for row in rows:
        grouped[row["placement"].split(".")[0]].append(row)

    packages = []
    for world in worlds:
        packages.append(dict(package=world, **counts(grouped[world])))
    summary = []
    for number, sub, name, world in records:
        if int(sub):
            state, group = "shares parent world; see sub_id 0", []
        elif not world:
            state, group = "no assigned world", []
        else:
            assert world in worlds
            group = [r for r in rows if r["map_id"] == int(number)]
            state = "root and sublevels" if group else "no placed spawners"
        summary.append(dict(map_id=number, sub_id=sub, map=name, root=world or "", scope=state, **counts(group)))
    assert sum(p["placed"] for p in packages) == len(rows)
    assert sum(s["placed"] for s in summary) == sum(bool(r["map_id"]) for r in rows)
    save(HERE / "map-summary.csv", summary)
    save(TEMP / "map-packages.csv", packages)
    save(HERE / "map-spawners.csv", rows)
    print(len(records), "map records,", len(worlds), "packages,", len(rows), "placements", counts(rows))
    print(Counter(r["reason"] for r in rows))


def evaluate(rows, vs):
    placement_checks(rows, vs)
    source = (ROOT / "src/guest_enemy_view.inc").read_text(encoding="utf-8")
    for row in rows:
        row["authority"], row["campaign"], row["reason"] = classify(row, source)
        if row["authority"] == "fish":
            for field in ("invoke", "battle", "stop_random", "path_flags_match"):
                row[field] = ""


def check(vs):
    """Regression check against saved inputs; no independent retail verification."""
    with (HERE / "map-spawners.csv").open(encoding="utf-8") as stream:
        expected = list(csv.DictReader(stream))
    rows = [row.copy() for row in expected]
    for row in rows:
        for key in ("map_id", "slots", "invoke", "battle", "stop_random", "refill_conditions", "refill_num"):
            if row[key]:
                row[key] = int(row[key])
    evaluate(rows, vs)
    for row, old in zip(rows, expected, strict=True):
        changed = {k: (old[k], v) for k, v in row.items() if str(v) != old[k]}
        if changed:
            raise ValueError(f"{row['placement']} route changed: {changed}")
    with (HERE / "map-summary.csv").open(encoding="utf-8") as stream:
        summary = list(csv.DictReader(stream))
    for entry in summary:
        group = [] if int(entry["sub_id"]) else [r for r in rows if r["map_id"] == int(entry["map_id"])]
        assert all(int(entry[k]) == n for k, n in counts(group).items()), entry
    assert sum(int(entry["placed"]) for entry in summary) == sum(bool(row["map_id"]) for row in rows)
    print(f"{len(rows)} saved spawner checks and {len(summary)} map counts passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--outputs", type=Path, help="Folder with the SDK and Data Toolkit")
    parser.add_argument("--cooked", type=Path, default=ROOT / "tests/temp/creatures-129/cooked/MadeInAbyss-BSFD/Content/MadeInAbyss")
    parser.add_argument("--vs", type=Path, help="VS 2022 root if outside an x64 developer shell")
    parser.add_argument("--check", action="store_true", help="Recheck native routes against saved CSV fields")
    args = parser.parse_args()
    if args.check:
        return check(args.vs)
    if not args.outputs:
        parser.error("--outputs is required to regenerate the placement inventory")
    catalog = args.outputs / "MadeInAbyssDataToolkit/exports/game.sqlite"
    db = sqlite3.connect(catalog.resolve().as_uri() + "?mode=ro", uri=True)
    db.execute("pragma temp_store=memory")
    worlds, placed, records, roots, links, references = inventory(db)
    db.close()
    classes = dict(defaults(args.cooked, args.outputs / "MadeInAbyssModdingKit/Source/MadeInAbyss"))
    rows = list(placements(args.cooked, placed, classes, roots, links, references))
    evaluate(rows, args.vs)
    report(records, worlds, rows)


def classify(row, source):
    """Model class and property predicates after the compiled placement guards.

    'same' requires matching live campaign. Dynamic level names alone cannot
    prove when the game loads them. Deep exceptions have explicit guards.
    """
    cls, parent = row["stock_class"], row["parent"]
    path, actor = row["placement"], row["creature_classes"]
    level = row["sublevel"]
    if not row["map_id"]:
        return "local", "none", "template outside playable maps"
    if cls == "BP_SpawnFish_C":
        return "fish", "stock", "MIAFishSpawn is separate from enemy authority"
    if cls == "BP_SpawnExplorer_C":
        return "explorer", "stock", "ASSpawnExplorer EventNo; no static SpawnEnemies"
    if (f'L"{path}"' in source and f'L"{actor}"' in source and row["slots"] == 1
            and cls == "BP_SpawnSimple_C" and parent == "MIASpawnSimple"):
        if actor.endswith(".BP_1070Gokouge_C"):
            return "encounter", "Deep", "exact Silkfang; wait for active QTE to finish"
        if actor.endswith(".BP_1650Ozen_C") and row["invoke"] and row["battle"]:
            return "encounter", "Deep", "S4024 Ozen; live tracked event resident only"
    if row["path_kind"] == "unsupported":
        return "local", "stock", "sublevel outside placement allowlist"
    if row["battle"]:
        return "local", "stock", "event battle"
    if row["resident_kind"] == "qte" and parent == "MIASpawnSimple" and "ResidentSpawner::qte" in source:
        return "resident", "Deep", "existing tracked resident only; QTE must be inactive"
    if row["qte"]:
        return "local", "stock", "QTE locations configured"
    if row["resident_kind"] != "none" and not (cls == "BP_SpawnBakuhaShokubutu_C" and level == "M08_Enemies"):
        if row["resident_kind"] == "reinforcement":
            expected = 2 if row["actor"] == "Spawn_Fuchiitachi_F_1" else 3
            if (parent == "MIASpawnReinforce" and row["refill_conditions"] == expected and
                    row["refill_num"] == 3 and "ResidentSpawner::reinforcement" in source):
                return "resident", "same", "existing Map08 Man-toyer; stock refill only"
            return "local", "stock", "reinforcement class or refill mismatch"
        bases = {"simple": "MIASpawnSimple", "blueprint": "BP_SpawnSimple_C", "kassho": "MIASpawnKassho"}
        if bases[row["resident_kind"]] == parent:
            return "resident", "same", "existing stock resident only; QTE must be inactive"
        return "local", "stock", "resident parent mismatch"
    if not row["path_flags_match"]:
        return "local", "stock", "event callback without resident exception"
    if row["path_kind"] == "forest_bird":
        if (cls == "BP_SpawnSimple_C" and parent == "MIASpawnSimple" and row["stop_random"]
                and row["slots"] == 1 and actor.endswith(".BP_1100Nakikabane_C") and f'L"{actor}"' in source):
            return "resident", "same", "stock Forest bird; existing resident only"
        return "local", "stock", "Forest bird guard mismatch"
    if cls == "BP_SpawnSimple_C" and parent == "MIASpawnSimple":
        return "ordinary", "same", "simple without QTE"
    if cls == "BP_SpawnReinforce_C" and parent == "MIASpawnReinforce":
        if row["refill_conditions"] or row["refill_num"]:
            return "local", "stock", "nonzero refill condition or quota"
        return "ordinary", "same", "zero refill condition and quota"
    if cls.startswith("BP_SpawnRaid_") and parent == "BP_SpawnRaidEnemyBase_C":
        return "ordinary", "same", "stock raid family"
    if cls == "BP_SpawnFromTable_C" and parent == "MIASpawnFromTable":
        if f'L"{row["table"]}"' in source and row["row_struct"] == "SpawnTableData":
            return "ordinary", "same", "allowed SpawnTableData"
        return "local", "stock", "table outside native allowlist"
    if (cls == "BP_SpawnBakuhaShokubutu_C" and parent == "BP_SpawnSimple_C" and level == "M08_Enemies"
            and re.fullmatch("Spawn_Houdai_[ABDEFG]", row["actor"]) and row["slots"] == 1
            and actor.endswith(".BP_1370Houdai_C") and f'L"{actor}"' in source):
        return "ordinary", "same", "exact Map08 Vine-stopper"
    return "local", "stock", "no native class route"


if __name__ == "__main__":
    main()
