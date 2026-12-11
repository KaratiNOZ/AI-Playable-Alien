"""Build release deltas from verified avatar data and compatible local originals."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import subprocess

from prepare_avatar_levels import PRODUCTION, digest


def build_delta(row, options):
    relative, original_hash, patched_hash = row.split("\t")
    file = options.data / PRODUCTION / relative
    baseline = options.backups / relative
    if file.name == "COMMANDS.PAK":
        data = file.read_bytes()
        stock = options.game_levels / relative
        candidates = [
            options.stock_commands / relative,
            baseline,
            stock,
            stock.with_name("COMMANDS.PAK.alienmod.bak"),
            stock.with_name("COMMANDS.PAK.pre-mp-avatar.bak"),
        ]
        steam_sha1 = options.steam_stock_sha1.get(relative.casefold())
        if not steam_sha1 and not relative.casefold().startswith("dlc/"):
            raise ValueError(f"No Steam depot hash supplied for {relative}")
        for candidate in sorted((path for path in candidates if path.is_file()), key=lambda path: path.stat().st_size):
            original = candidate.read_bytes()
            if steam_sha1:
                compatible = hashlib.sha1(original).hexdigest() == steam_sha1
            else:
                compatible = (28 <= len(original) < len(data) and original[:12] == data[:12] and
                              original[28:] == data[28:len(original)])
            if compatible:
                baseline, original_hash = candidate, digest(candidate)
                break
        else:
            if steam_sha1:
                raise ValueError(f"No copy matches the Steam depot hash for {relative}")
    if digest(baseline) != original_hash or digest(file) != patched_hash:
        raise ValueError(f"Stale staged data or backup for {relative}")
    if original_hash == patched_hash:
        return None
    patch = options.output / PRODUCTION / (relative + ".zst")
    patch.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([options.zstd, f"--patch-from={baseline}", "-1", "-T1", "-q", file, "-o", patch], check=True)
    return relative, original_hash, patched_hash, str(file.stat().st_size)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("data", "backups", "stock_commands", "game_levels", "output"):
        parser.add_argument(arg, type=Path)
    parser.add_argument("--zstd", default="zstd")
    parser.add_argument("--steam-stock-sha1", type=Path, required=True,
                        help="TSV of level-relative path and SHA-1 from the Steam depot manifest")
    options = parser.parse_args()
    options.steam_stock_sha1 = {
        path.casefold(): sha1.lower() for path, sha1 in
        (line.split("\t") for line in options.steam_stock_sha1.read_text(encoding="utf-8-sig").splitlines())
    }
    options.output.mkdir(parents=True, exist_ok=False)
    rows = (options.data / "avatar-levels.tsv").read_text(encoding="utf-8").splitlines()
    with ThreadPoolExecutor(max_workers=4) as executor:
        records = [row for row in executor.map(lambda row: build_delta(row, options), rows) if row]
    if not records:
        raise ValueError("No avatar deltas produced")
    with (options.output / "avatar-levels.tsv").open("x", encoding="utf-8", newline="\n") as manifest:
        manifest.writelines("\t".join(row) + "\n" for row in records)
    print(f"Prepared {len(records)} deltas")
