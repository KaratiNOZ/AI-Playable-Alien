"""Install staged CATHODE packages after Alien: Isolation has been closed."""
import argparse
from pathlib import Path
import shutil
import tempfile


def same_original_blocks(stock, patched):
    return (len(stock) < len(patched) and stock[:12] == patched[:12]
            and stock[28:] == patched[28:len(stock)])


def replace(package, data):
    with tempfile.NamedTemporaryFile(dir=package.parent, delete=False) as output:
        temporary = Path(output.name)
        output.write(data)
    try:
        temporary.replace(package)
    finally:
        temporary.unlink(missing_ok=True)


def install(production, stage, backups, previous_hospital=None, original_hospital=None):
    updates = []
    for candidate in sorted(stage.rglob("table_inspection_points.inc")):
        if candidate.parent == stage:
            continue
        level = candidate.parent.relative_to(stage)
        relative = level / "WORLD" / "COMMANDS.PAK"
        package = (production / relative).resolve(strict=True)
        if not package.is_relative_to(production):
            raise ValueError(f"Unexpected package location: {package}")
        patched = candidate.with_name("COMMANDS.PAK").read_bytes()
        current = package.read_bytes()
        if current == patched:
            continue
        stock = current
        if level.as_posix().casefold() == "sci_hospitallower" and previous_hospital and original_hospital:
            if current == previous_hospital.read_bytes():
                stock = original_hospital.read_bytes()
        if not same_original_blocks(stock, patched):
            raise ValueError(f"Installed asset differs from the source used to create: {level}")
        backup = backups / relative
        if backup.exists() and backup.read_bytes() != current:
            raise ValueError(f"Backup exists with different contents: {backup}")
        updates.append((level, package, backup, patched))

    installed = []
    try:
        for level, package, backup, patched in updates:
            if not backup.exists():
                backup.parent.mkdir(exist_ok=True, parents=True)
                shutil.copyfile(package, backup)
            replace(package, patched)
            installed.append((package, backup))
            if package.read_bytes() != patched:
                raise OSError(f"Installed package differs from the staged file: {level}")
            print(f"Installed {level}")
    except BaseException:
        for package, backup in reversed(installed):
            replace(package, backup.read_bytes())
        raise
    print(f"Installed {len(installed)} level packages. Backups: {backups}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("production", type=Path)
    parser.add_argument("stage", type=Path)
    parser.add_argument("backups", type=Path)
    parser.add_argument("--previous-hospital", type=Path)
    parser.add_argument("--original-hospital", type=Path)
    args = parser.parse_args()
    install(args.production.resolve(strict=True), args.stage.resolve(strict=True), args.backups.resolve(),
            args.previous_hospital, args.original_hospital)
