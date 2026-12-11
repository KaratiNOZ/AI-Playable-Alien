"""Extend shipped map packages with every native Taylor and Samuels display."""

import argparse
from pathlib import Path
import shutil

from stage_stock_taylor import (
    AVATAR_IDS, CLEAN_TAYLOR_MODEL, NATIVE_SAMUELS_DISPLAY, NATIVE_TAYLOR_DISPLAY,
    SAMUELS_AVATAR_IDS, add_taylor_glasses, headers, read_rows, read_words, retarget_taylor, sg, stage,
)


EXCLUDED = {"FRONTEND"}
COMMANDS = Path("WORLD/COMMANDS.PAK")


def packaged_base(package, stock):
    if not package.is_file():
        return stock
    prepared = package.read_bytes()
    if prepared != stock and not (
        len(prepared) > len(stock) and prepared[:12] == stock[:12] and
        prepared[28:len(stock)] == stock[28:]
    ):
        raise ValueError(f"Package is incompatible with {package}")
    return prepared


def stage_maps(game_levels, package_levels, output):
    output.mkdir(parents=True, exist_ok=False)
    for stock_path in sorted(game_levels.rglob(COMMANDS.name)):
        if stock_path.parent.name.upper() != "WORLD":
            continue
        level = stock_path.parents[1].relative_to(game_levels)
        if level.name.upper() in EXCLUDED:
            print(f"{level}: excluded")
            continue
        patch_path = package_levels / level / COMMANDS
        backup = stock_path.with_name("COMMANDS.PAK.alienmod.bak")
        stock = (backup if backup.is_file() else stock_path).read_bytes()
        displays = headers(stock)
        variants = [
            (CLEAN_TAYLOR_MODEL, NATIVE_TAYLOR_DISPLAY, AVATAR_IDS, "TAYLOR"),
            ("SAMUELS", NATIVE_SAMUELS_DISPLAY, SAMUELS_AVATAR_IDS, "SAMUELS"),
        ]
        available = [(name, ids, label) for name, display, ids, label in variants if display in displays]
        if not available:
            print(f"{level}: neither native model")
            continue
        data = packaged_base(patch_path, stock)
        for name, ids, label in available:
            body_ids = [sg(f"PLAYABLE_ALIEN\\MULTIPLAYER\\{label}" + (f"_{i + 1}" if i else ""))
                        for i in range(len(ids))]
            offsets = headers(data)
            if not any(body in offsets for body in body_ids):
                data = stage(data, name, len(ids))
                offsets = headers(data)
            root = read_words(data, offsets[read_words(data, 0, 1)[0]], 29)
            placements = [target for _, target in read_rows(data, root, 17, 2)]
            for body, entity in zip(body_ids, ids):
                if placements.count(body) != 1 or entity not in {
                    key for key, _ in read_rows(data, read_words(data, offsets[body], 29), 17, 2)
                }:
                    raise ValueError(f"{level}: incomplete {label} avatar slot")
            if label == "TAYLOR":
                data = add_taylor_glasses(retarget_taylor(data, len(ids)), len(ids))
        target = output / level / COMMANDS
        target.parent.mkdir(parents=True)
        target.write_bytes(data)
        print(f"{level}: {', '.join(label for _, _, label in available)}")

    for path in package_levels.rglob(COMMANDS.name):
        target = output / path.relative_to(package_levels)
        if not target.is_file():
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, target)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_levels", type=Path, help="Installed DATA/ENV/PRODUCTION")
    parser.add_argument("package_levels", type=Path, help="Existing package DATA/ENV/PRODUCTION")
    parser.add_argument("output", type=Path, help="New DATA/ENV/PRODUCTION staging directory")
    args = parser.parse_args()
    stage_maps(args.game_levels, args.package_levels, args.output)
