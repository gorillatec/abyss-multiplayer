"""Check every player death route against a retail MadeInAbyssDataToolkit catalog."""

import argparse
import csv
import json
import re
from pathlib import Path


TABLE = "/Game/MadeInAbyss/Core/Database/DT_EnemyGameoverInfo"
DIRECTOR = "/Game/MadeInAbyss/Maps/Sequence/Common/CommonGameover.CommonGameover_C"
ROUTE_KEY = re.compile(r"EG_(\d{4})_(\d+)")


def read_rows(path):
    csv.field_size_limit(16 * 1024 * 1024)  # Cooked export metadata can contain large nested fields.
    with path.open(encoding="utf-8-sig", newline="") as file:
        yield from csv.DictReader(file)


def inspect_routes(catalog):
    """Recover the enemy ID, variant, and exact LevelSequence object for each table row."""
    names = {int(row["game_id"]): row["name"] for row in read_rows(catalog / "enemies.csv")}
    routes = {}
    for row in read_rows(catalog / "table_rows.csv"):
        if row["asset_path"] != TABLE:
            continue
        key = row["row_name"]
        match = ROUTE_KEY.fullmatch(key)
        if not match or key in routes or row["recovery_status"] != "parsed":
            raise ValueError(f"Malformed, duplicated, or unparsed death route {key}")
        enemy_id, _ = map(int, match.groups())
        fields = json.loads(row["fields_json"])
        sequences = [value for name, value in fields.items() if name.startswith("Sequence_")]
        if len(sequences) != 1:
            raise ValueError(f"{key} must have exactly one authored sequence field")
        scene = sequences[0]["AssetPathName"]
        package, name = scene.split(".")
        if not package.startswith("/Game/MadeInAbyss/Maps/Sequence/") or package.rsplit("/", 1)[-1] != name:
            raise ValueError(f"{key} does not name a canonical game sequence: {scene}")
        routes[key] = (names[enemy_id], scene)
    if not routes:
        raise ValueError("Retail enemy game-over table is missing")
    return routes


def check_exports(catalog, routes):
    """Check that each referenced object exists in an effective retail LevelSequence export."""
    expected = {tuple(scene.split(".")) for _, scene in routes.values()}
    packages = {package for package, _ in expected}
    available = {
        row["asset_path"] for row in read_rows(catalog / "assets.csv")
        if row["asset_path"] in packages and row["archive"] and row["parse_status"] == "parsed"
        and "LevelSequence" in row["class"].split(", ")
    }
    if missing := packages - available:
        raise ValueError(f"Missing or invalid effective sequence packages: {sorted(missing)}")
    exported = {
        (row["asset_path"], row["name"])
        for row in read_rows(catalog / "export_objects.csv")
        if row["class"].endswith("LevelSequence") and row["asset_path"] in packages
    }
    if missing := expected - exported:
        raise ValueError(f"Missing named LevelSequence exports: {sorted(missing)}")
    return len(expected)


def check_stock_lookup(catalog):
    """Check the stock director's lookup, fallback, and map-specific variant selection."""
    lookup = {
        ("GetKeyName", "bytecode[42]"),
        ("/Script/Engine.DataTableFunctionLibrary:GetDataTableRowFromName",
         "bytecode[43].AssignmentExpression.ContextExpression"),
        ("OnSequenceEnemyDead", "bytecode[45]"),
        ("OnCommonEnemyDead", "bytecode[47]"),
    }
    execute = f"{DIRECTOR}:ExecuteUbergraph_CommonGameover"
    sub_id = f"{DIRECTOR}:GetSubID"
    for row in read_rows(catalog / "bytecode_calls.csv"):
        if row["caller"] == execute and row["evidence"] == "decoded_kismet":
            lookup.discard((row["target"], row["expression_path"]))
    if lookup:
        raise ValueError(f"Stock game-over lookup or fallback changed: {sorted(lookup)}")
    map_constants = {}
    table_constant = False
    for row in read_rows(catalog / "bytecode_constants.csv"):
        if row["function_path"] == execute and row["expression_path"] == (
            "bytecode[43].AssignmentExpression.ContextExpression.Parameters[0]"
        ):
            table_constant = row["resolved_object_reference"] == f"{TABLE}.DT_EnemyGameoverInfo"
        if row["function_path"] == sub_id and row["opcode"] == "IntConst":
            map_constants[row["expression_path"]] = json.loads(row["values_json"])["Value"]
    if not table_constant or map_constants != {
        "bytecode[0].AssignmentExpression.Parameters[1]": 1190,
        "bytecode[0].AssignmentExpression.Parameters[2]": 1192,
        "bytecode[3].AssignmentExpression.Parameters[1]": 18,
        "bytecode[5].Expression": 1,
        "bytecode[7].Expression": 0,
        "bytecode[9].Expression": 0,
    }:
        raise ValueError("Stock table or Valley Croaker map-specific branch changed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("catalog", type=Path, help="MadeInAbyssDataToolkit exports/catalog directory")
    args = parser.parse_args()
    expected = {
        row["route"]: (row["enemy"], row["sequence"])
        for row in read_rows(Path(__file__).with_name("routes.csv"))
    }
    routes = inspect_routes(args.catalog)
    if expected != routes:
        missing = sorted(expected.keys() - routes.keys())
        added = sorted(routes.keys() - expected.keys())
        changed = sorted(key for key in expected.keys() & routes.keys() if expected[key] != routes[key])
        raise ValueError(f"Stock death catalog mismatch ({missing=}, {added=}, {changed=})")
    exported = check_exports(args.catalog, routes)
    check_stock_lookup(args.catalog)
    enemy_ids = {key.split("_")[1] for key in routes}
    print(f"Verified {len(routes)} routes for {len(enemy_ids)} enemy IDs and {exported} unique LevelSequences.")


if __name__ == "__main__":
    main()
