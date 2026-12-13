"""Build animal reference cases from the effective retail asset catalogue."""

import argparse
import csv
import json
import subprocess
from collections import Counter, defaultdict
from pathlib import Path


HERE = Path(__file__).resolve().parent
ENEMIES = "/Game/MadeInAbyss/Enemies/"
FISH = "/Game/MadeInAbyss/Fishes/"
MOTH = ENEMIES + "1200Chou/Meshes/SK_1200_Body.SK_1200_Body"
HAMMERBEAK = ENEMIES + "1050Tuchibashi/Meshes/SK_1050_Body.SK_1050_Body"
REFERENCE_TYPES = {
    "enemy_mesh": {"SkeletalMesh"}, "fish_mesh": {"SkeletalMesh"},
    "animation": {"AnimSequence"}, "authored_animation": {"AnimSequence"}, "death": {"AnimSequence"},
    "bank": {"SoundCue"}, "impact": {"SoundCue", "SoundWave"}, "blood": {"ParticleSystem"},
}


def rows(path, delimiter=","):
    """Reads the small set of relevant columns without loading the full export graph."""
    with path.open(encoding="utf-8-sig", newline="") as stream:
        yield from csv.DictReader(stream, delimiter=delimiter)


def write_tsv(path, header, records):
    """Writes stable, tab-delimited fixtures consumed by the native session audit."""
    with path.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.writer(stream, delimiter="\t", lineterminator="\n")
        writer.writerow(header)
        writer.writerows(records)


def family(path):
    """Returns the authored creature's own asset directory, when known."""
    for root in (ENEMIES, FISH):
        if path.startswith(root) and "/" in path[len(root):]:
            return root + path[len(root):].split("/", 1)[0] + "/"
    return ""


def package(path):
    """Strips the object name from a canonical Unreal package reference."""
    return path.split(".", 1)[0]


def asset_type(asset, expected):
    """Matches a cooked export type rather than a substring in a filename."""
    return expected in {name.strip() for name in asset["class"].split(",")}


def variant_for(animal):
    """Identify a material override by the same stock ID used on the wire."""
    if animal["mesh"] != MOTH:
        # These authored slots already agree with the skeletal mesh. Others need a selector.
        if animal["material_overrides"] and animal["stock_id"] not in {"1050", "1190", "1220", "1390", "1422"}:
            return "skin-" + animal["stock_id"]
        return ""
    name = animal["actor_blueprint"].rsplit(".", 1)[-1]
    if name == "BP_1202Chou_C":
        return "strength_sucker"
    if name == "BP_1201Chou_C":
        return "1201"
    return ""


def verified_cases(cases, catalogue):
    """Pairs each real reference with its exact cooked name and export class."""
    def object_key(reference):
        pkg, dot, name = reference.partition(".")
        return (pkg, name) if dot else (pkg, "")

    wanted = {object_key(ref) for _, _, mesh, asset, _ in cases for ref in (mesh, asset) if ref}
    folded_wanted = {(pkg, name.casefold()) for pkg, name in wanted}
    classes = {}
    names = defaultdict(set)
    for export in rows(catalogue / "export_objects.csv"):
        key = (export["asset_path"], export["name"])
        folded = (key[0], key[1].casefold())
        if folded in folded_wanted:
            classes.setdefault(key, set()).add(export["class"])
            if export["class"] == "AnimSequence":
                names[folded].add(key[1])
    verified = []
    unverified = []
    for record in sorted(cases):
        animal, channel, mesh, asset, variant = record
        if channel == "animation" and "AnimSequence" not in classes.get(object_key(asset), ()):
            pkg, name = object_key(asset)
            candidates = names[(pkg, name.casefold())]
            if len(candidates) == 1:
                # Catalogue candidates use the package filename. The packet uses the cooked export name.
                asset = pkg + "." + next(iter(candidates))
                record = (animal, channel, mesh, asset, variant)
        valid_mesh = "SkeletalMesh" in classes.get(object_key(mesh), ())
        valid_asset = not asset or not REFERENCE_TYPES[channel].isdisjoint(classes.get(object_key(asset), ()))
        if valid_mesh and valid_asset:
            verified.append(record)
        else:
            unverified.append(record + ("mesh" if not valid_mesh else "asset",))
    authored = {(animal, mesh, asset, variant) for animal, channel, mesh, asset, variant in verified
                if channel == "authored_animation"}
    unique = {record for record in verified if record[1] != "animation" or
              (record[0], record[2], record[3], record[4]) not in authored}
    return sorted(unique), unverified


def file_inventory(catalogue, package_associations):
    """Lists the physical package payload files from the effective archive manifest."""
    with (catalogue.parent / "effective_files.json").open(encoding="utf-8-sig") as stream:
        effective = {entry["path"]: entry for entry in json.load(stream) if entry["effective"]}
    result = set()
    for animal, role, _, _, _, source in package_associations:
        stem = source.rsplit(".", 1)[0]
        for path in (source, stem + ".uexp", stem + ".ubulk", stem + ".uptnl", stem + ".m.ubulk"):
            if path in effective:
                file = effective[path]
                result.add((animal, role, path, file["archive"], file["size"], file["sha1"]))
    return sorted(result)


def summarize(output, roster, inventory, results):
    """Makes the species list readable alongside the full per-file packet results."""
    by_animal = defaultdict(list)
    for result in rows(results, "\t"):
        by_animal[result["animal"]].append(result)
    files_by_animal = defaultdict(set)
    for animal, _, file, _, _, _ in inventory:
        files_by_animal[animal].add(file)
    with (output / "animal-results.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(("name", "kind", "stock_id", "variant", "stock_actor", "stock_mesh", "retail_status",
                         "packaged_files", "wire_route", "mesh_packet", "animation_passed", "animation_tested",
                         "authored_cosmetics_passed", "authored_cosmetics_tested", "material_overrides",
                         "material_packet", "live_gameplay"))
        for key, kind, stock_id, name, variant, actor, mesh, status, overrides in roster:
            tested = by_animal[key]
            mesh_states = [row["result"] for row in tested if row["case"] in {"enemy_mesh", "fish_mesh"}]
            animation_rows = [row for row in tested if row["case"] in {"animation", "authored_animation"}]
            native_rows = [row for row in tested if row["case"] in {"bank", "impact", "blood", "death"}]
            mesh_status = mesh_states[0] if mesh_states else (
                "no active creature packet" if kind not in {"enemy_fauna", "fish"} else "unverified asset")
            material_packet = ""
            if overrides:
                if mesh_status != "passed":
                    material_packet = "unverified"
                elif mesh == MOTH:
                    material_packet = "moth selector passed"
                elif any(row["variant"].startswith("skin-") for row in tested):
                    material_packet = "stock selector passed"
                else:
                    material_packet = "mesh default"
            route = ("grounded fillet roster" if kind == "fish" else "enemy roster") if mesh_states else ""
            writer.writerow((name, kind, stock_id, variant, actor, mesh, status, len(files_by_animal[key]),
                             route, mesh_status, sum(row["result"] == "passed" for row in animation_rows), len(animation_rows),
                             sum(row["result"] == "passed" for row in native_rows), len(native_rows),
                             overrides, material_packet, "not run"))
    counts = Counter(row["result"] for records in by_animal.values() for row in records)
    print("Packet outcomes: " + ", ".join(f"{state}={count}" for state, count in sorted(counts.items())))


def main():
    csv.field_size_limit(64 * 1024 * 1024)  # Cooked map exports can contain large serialized property fields.
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--catalog", required=True, type=Path, help="effective retail exports/catalog directory")
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--animals", default=HERE / "animals.csv", type=Path)
    parser.add_argument("--native-references", required=True, type=Path)
    parser.add_argument("--runner", type=Path, help="optional path to the built animal_replication_audit executable")
    args = parser.parse_args()

    animals = list(rows(args.animals))
    assets = {asset["asset_path"]: asset for asset in rows(args.catalog / "assets.csv")}
    authored = {}
    if not args.native_references.is_file():
        parser.error("Generate the native references with cue_audit.py --details first")
    for ref in rows(args.native_references, "\t"):
        authored.setdefault(ref["actor_blueprint"], set()).add((ref["case"], ref["asset"]))
    if not authored:
        parser.error("No authored stock references found")
    packages_by_family = {}
    for asset in assets.values():
        root = family(asset["asset_path"])
        if root:
            packages_by_family.setdefault(root, []).append(asset)

    cases = set()
    packages = set()
    roster = []
    missing = set()
    for index, animal in enumerate(animals, 1):
        kind = animal["kind"]
        key = f"{index:03d}:{animal['stock_id'] or 'unnumbered'}"
        blueprint = animal["actor_blueprint"].strip()
        mesh = animal["mesh"].strip()
        overrides = animal.get("material_overrides", "").strip()
        roster.append((key, kind, animal["stock_id"], animal["name"], animal["stock_variant"], blueprint, mesh,
                       animal["retail_status"], overrides))

        def add_package(path, role):
            asset = assets.get(package(path))
            if asset:
                packages.add((key, role, path, asset["class"], asset["archive"], asset["source_file"]))
                return True
            if path:
                missing.add((key, role, path))
            return False

        add_package(blueprint, "actor")
        mesh_packaged = add_package(mesh, "body")
        enemy_body = kind in {"enemy_fauna", "plant_hazard"} or (kind == "non_animal" and mesh.startswith(ENEMIES))
        for material in overrides.split("|"):
            add_package(material.strip(), "authored_material")
        families = {family(path) for path in (mesh, blueprint)} - {""}
        if mesh == HAMMERBEAK:
            families.add(ENEMIES + "1160Onituchibashi/")  # Verified inherited stock animation family.
        if kind != "enemy_fauna" and enemy_body:
            # Test the exact inherited family accepted by the runtime for each plant body.
            families = {ENEMIES + "1370HoudaiShokubutsu/" if animal["stock_id"] == "1390" else family(mesh)}
        for root in families:
            for asset in packages_by_family.get(root, ()):
                package_path = asset["asset_path"]
                reference = package_path + "." + package_path.rsplit("/", 1)[-1]
                add_package(reference, "creature_family")
                if enemy_body and mesh_packaged and asset_type(asset, "AnimSequence"):
                    cases.add((key, "animation", mesh, reference, variant_for(animal)))

        if mesh_packaged and (enemy_body or kind == "fish"):
            cases.add((key, "fish_mesh" if kind == "fish" else "enemy_mesh", mesh, "", variant_for(animal)))
        for channel, ref in authored.get(blueprint, ()):
            if add_package(ref, "authored_" + channel) and mesh_packaged and kind == "enemy_fauna":
                cases.add((key, channel, mesh, ref, variant_for(animal)))

    args.output.mkdir(parents=True, exist_ok=True)
    case_header = ("animal", "case", "mesh", "asset", "variant")
    verified, unverified = verified_cases(cases, args.catalog)
    write_tsv(args.output / "cases.tsv", case_header, verified)
    write_tsv(args.output / "unverified-objects.tsv", case_header + ("unverified_field",), unverified)
    write_tsv(args.output / "roster.tsv",
              ("animal", "kind", "stock_id", "name", "variant", "actor", "mesh", "retail_status",
               "material_overrides"), roster)
    write_tsv(args.output / "packaged-assets.tsv", ("animal", "role", "reference", "class", "archive", "file"),
              sorted(packages))
    files = file_inventory(args.catalog, packages)
    write_tsv(args.output / "packaged-files.tsv", ("animal", "role", "file", "archive", "bytes", "sha1"), files)
    write_tsv(args.output / "missing-packages.tsv", ("animal", "role", "reference"), sorted(missing))
    print(f"{len(animals)} catalogue rows, {len(verified)} wire cases, {len(files)} file associations, "
          f"{len(missing)} unresolved package references, {len(unverified)} unverified export references")
    if verified and args.runner:
        results = args.output / "packet-results.tsv"
        runner = subprocess.run([str(args.runner.resolve()), str(args.output / "cases.tsv"), str(results)])
        summarize(args.output, roster, files, results)
        if runner.returncode:
            return runner.returncode
    return 0 if verified and not missing and not unverified else 1


if __name__ == "__main__":
    raise SystemExit(main())
