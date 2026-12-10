"""Prepare local installer data from the verified avatar staging tree and its backups."""

import argparse
import hashlib
import os
from pathlib import Path


PRODUCTION = Path("ENV/PRODUCTION")
NOSTROMO = {"BSPNOSTROMO_RIPLEY", "BSPNOSTROMO_TWOTEAMS"}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def prepare(staging, backups, data, overrides):
    records = []
    for commands in sorted(staging.rglob("WORLD/COMMANDS.PAK")):
        level_dir = commands.parents[1]
        level = level_dir.relative_to(staging)
        for source in sorted(level_dir.rglob("*")):
            relative = source.relative_to(level_dir)
            if not source.is_file() or relative.parts[0] not in {"WORLD", "RENDERABLE"}:
                continue
            destination_level = level
            if level.name in NOSTROMO and relative.parts[0] == "WORLD":
                destination_level = level.with_name(level.name + "_PATCH")
            target = destination_level / relative
            override = overrides / target if overrides and source.name == "COMMANDS.PAK" else None
            if override and override.is_file():
                source = override
            original = backups / target
            if not original.is_file():
                raise ValueError(f"Missing original for {target}")
            destination = data / PRODUCTION / target
            destination.parent.mkdir(parents=True, exist_ok=True)
            patched = digest(source)
            if not destination.exists():
                os.link(source, destination)
            elif not os.path.samefile(source, destination) and digest(destination) != patched:
                if source != override:
                    raise ValueError(f"Installer data already contains a different file for {target}")
                temporary = destination.with_suffix(".tmp")
                os.link(source, temporary)
                temporary.replace(destination)
            records.append((target.as_posix(), digest(original), patched))
        print(level.as_posix(), flush=True)
    if not records:
        raise ValueError("No avatar levels found in staging")
    manifest = data / "avatar-levels.tsv"
    temporary = manifest.with_suffix(".tmp")
    temporary.write_text("".join("\t".join(row) + "\n" for row in records), encoding="utf-8")
    temporary.replace(manifest)
    print(f"Prepared {len(records)} files")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("staging", type=Path)
    parser.add_argument("backups", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("--commands-overrides", type=Path, help="Verified COMMANDS.PAK replacements, relative to PRODUCTION")
    options = parser.parse_args()
    prepare(options.staging, options.backups, options.data, options.commands_overrides)
