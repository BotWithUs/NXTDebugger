"""Rebuild resources/gameval/*.json from a dump of the game cache.

    nxtcache-dumper --type gameval --cache <cache copy> --out-dir <dump dir>
    nxtcache-dumper --type varbit  --cache <cache copy> --out <varbits.json>
    python tools/update_gameval.py <dump dir> <varbits.json>

The dumper is built from NXTCacheLibrary. Only the tables this repository
already bundles are rewritten; other groups in the dump are listed and skipped.

The cache has no varbit table of its own. The var_player group carries the
player vars first and the player varbits after them: raw id N + b names varbit
b with a leading '_', where N is the last var id + 1. GameVal wants them as two
files, so this script splits them, and checks the split against the varbit
definitions: a wrong N would name ids that are not player varbits.
"""
import json
import sys
from pathlib import Path

RESOURCES = Path(__file__).resolve().parent.parent / "resources" / "gameval"
PLAYER_DOMAIN = 0
# Entries whose name is empty in the cache itself. Any other empty name means a
# bad dump; add an id here only after checking it against the cache.
UNNAMED_IN_CACHE = {("category", 5189)}


def load_group(path):
    group = json.loads(path.read_text(encoding="utf-8"))
    entries = {int(key): name for key, name in group["entries"].items()}
    if not entries or len(entries) != group["count"]:
        sys.exit(f"{path.name}: count says {group['count']}, found {len(entries)} entries")
    for entry_id, name in entries.items():
        # A lone '_' is a varbit marker with no name behind it.
        if name in ("", "_") and (path.stem, entry_id) not in UNNAMED_IN_CACHE:
            sys.exit(f"{path.name}: id {entry_id} has an empty name")
        # GameVal.cpp scans the file by hand and reads plain ASCII names only.
        if any(not " " <= c <= "~" or c in '"\\' for c in name):
            sys.exit(f"{path.name}: id {entry_id} has a name GameVal cannot scan: {name!r}")
    return group["archive"], entries


def split_player_varbits(entries, varbits_path):
    plain = [i for i, name in entries.items() if not name.startswith("_")]
    marked = [i for i, name in entries.items() if name.startswith("_")]
    if not plain or not marked or min(marked) <= max(plain):
        sys.exit("var_player: the varbits no longer follow the vars; check the layout")
    base = max(plain) + 1
    variables = {i: entries[i] for i in plain}
    varbits = {i - base: entries[i][1:] for i in marked}

    definitions = json.loads(varbits_path.read_text(encoding="utf-8"))["entries"]
    player_ids = {d["id"] for d in definitions if d["domainType"] == PLAYER_DOMAIN}
    strays = sorted(varbits.keys() - player_ids)
    if strays:
        sys.exit(f"varbit: {len(strays)} named ids are not player varbits, first {strays[:5]}")
    return variables, varbits


def write_table(archive, name, entries):
    table = {
        "archive": archive,
        "type": name,
        "count": len(entries),
        "entries": {str(i): entries[i] for i in sorted(entries)},
    }
    text = json.dumps(table, indent=2)
    (RESOURCES / f"{name}.json").write_text(text, encoding="ascii", newline="\n")
    print(f"{name}: {len(entries)}")


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    dump_dir, varbits_path = Path(sys.argv[1]), Path(sys.argv[2])
    bundled = {path.stem for path in RESOURCES.glob("*.json")}
    tables = {path.stem: load_group(path) for path in sorted(dump_dir.glob("*.json"))}

    if "var_player" not in tables:
        sys.exit(f"{dump_dir}: no var_player.json, is this a gameval dump?")
    archive, entries = tables["var_player"]
    variables, varbits = split_player_varbits(entries, varbits_path)
    tables["var_player"] = (archive, variables)
    tables["varbit"] = (archive, varbits)

    missing = sorted(bundled - tables.keys())
    if missing:
        sys.exit(f"bundled tables the dump does not have: {', '.join(missing)}")
    for name in sorted(tables):
        if name in bundled:
            write_table(tables[name][0], name, tables[name][1])
        else:
            print(f"{name}: skipped, not bundled")


if __name__ == "__main__":
    main()
