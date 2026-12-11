"""Stage Taylor+Samuels avatars onto playable maps using the mission-18 method.

Same pipeline as ENG_TOWPLATFORM (mission 18): stage_imported_avatars.stage_level —
CathodeLib --import-missing from SCI_HUB, byte-exact merge (models/materials/format remap),
--verify-avatars. Output is a staging tree OUTSIDE the game installation.
"""
import argparse
import sys
import traceback
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))
from stage_imported_avatars import stage_level
from stage_native_avatars import EXCLUDED


def find_tool():
    matches = sorted(HERE.glob("bin/Debug/net*/AvatarAssets.dll"))
    if not matches:
        raise SystemExit("AvatarAssets.dll not built — build the AvatarAssets project first")
    return matches[-1]


def enumerate_maps(production):
    maps = []
    for commands in sorted(production.rglob("COMMANDS.PAK")):
        if commands.parent.name.upper() != "WORLD":
            continue
        level = commands.parents[1].relative_to(production)
        name = level.name.upper()
        if name in EXCLUDED or name.endswith("_PATCH"):
            continue
        maps.append(level)
    return maps


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("game", type=Path, help="Alien Isolation install root")
    ap.add_argument("output", type=Path, help="New staging tree (outside the game)")
    ap.add_argument("--donor", type=Path, default=Path("SCI_HUB"))
    ap.add_argument("--only", nargs="*", help="Optional subset of level names (case-insensitive)")
    args = ap.parse_args()

    game = args.game.resolve()
    production = game / "DATA/ENV/PRODUCTION"
    tool = find_tool()
    args.output.mkdir(parents=True, exist_ok=True)
    maps = enumerate_maps(production)
    if args.only:
        want = {n.upper() for n in args.only}
        maps = [m for m in maps if m.name.upper() in want]

    report = []
    for level in maps:
        out = args.output / level
        try:
            if out.exists():
                print(f"SKIP {level} (output exists)", flush=True)
                report.append(f"SKIP {level}")
                continue
            out.parent.mkdir(parents=True, exist_ok=True)  # DLC\<level>: stage_level temps in out.parent
            stage_level(tool, game, level, args.donor, out, None)
            print(f"PASS {level}", flush=True)
            report.append(f"PASS {level}")
        except Exception as e:
            print(f"FAIL {level}: {e}", flush=True)
            traceback.print_exc()
            report.append(f"FAIL {level}: {e}")
        (args.output / "batch-report.txt").write_text("\n".join(report) + "\n", encoding="utf-8")
    print("\n=== SUMMARY ===", flush=True)
    print("\n".join(report), flush=True)


if __name__ == "__main__":
    main()
