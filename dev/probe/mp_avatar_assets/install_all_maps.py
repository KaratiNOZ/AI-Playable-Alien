"""Install (or restore) the staged Taylor+Samuels avatar packages for every map.

Backs up originals OUTSIDE the game, atomic copy + SHA-256 verify, rollback on failure.
Nostromo routing mirrors stage_imported_avatars: WORLD/* -> <level>_PATCH, RENDERABLE/* -> base.
The game must be CLOSED (AI.exe not running) so DATA files are not locked.
"""
import argparse
import hashlib
import os
import shutil
import tempfile
from pathlib import Path

PRODUCTION = Path("DATA/ENV/PRODUCTION")
NOSTROMO = {"BSPNOSTROMO_RIPLEY", "BSPNOSTROMO_TWOTEAMS"}


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def dest_rel(level, rel):
    # level: path relative to PRODUCTION (e.g. DLC/BSPNOSTROMO_RIPLEY); rel: WORLD/... or RENDERABLE/...
    if level.name.upper() in NOSTROMO and rel.parts[0].upper() == "WORLD":
        return level.parent / (level.name + "_PATCH") / rel
    return level / rel


def atomic_copy(source, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=destination.parent, prefix=".mp-av-", delete=False) as f:
        tmp = Path(f.name)
    try:
        shutil.copy2(source, tmp)
        if digest(tmp) != digest(source):
            raise IOError(f"copy verification failed: {source}")
        os.replace(tmp, destination)
    finally:
        tmp.unlink(missing_ok=True)


def staged_files(staging):
    for commands in sorted(staging.rglob("COMMANDS.PAK")):
        if commands.parent.name.upper() != "WORLD":
            continue
        level = commands.parents[1].relative_to(staging)
        for f in sorted((staging / level).rglob("*")):
            if f.is_file():
                yield level, f.relative_to(staging / level), f


def install(game, staging, backup, restore=False):
    game, staging, backup = game.resolve(), staging.resolve(), backup.resolve()
    if backup.is_relative_to(game) or staging.is_relative_to(game):
        raise SystemExit("Keep staging and backup outside the game installation")
    production = game / PRODUCTION
    files = list(staged_files(staging))
    if not files:
        raise SystemExit("No staged maps found")
    backup.mkdir(parents=True, exist_ok=True)
    ok, fail = [], []
    for level, rel, src in files:
        drel = dest_rel(level, rel)
        dst = production / drel
        bkp = backup / drel
        try:
            if restore:
                if not bkp.is_file():
                    raise IOError("no backup")
                if digest(dst) != digest(bkp) and dst.is_file():
                    pass  # destination changed since install; restore anyway
                atomic_copy(bkp, dst)
                if digest(dst) != digest(bkp):
                    raise IOError("restore verification failed")
            else:
                if not dst.is_file():
                    raise IOError(f"destination missing: {drel}")
                if not bkp.is_file():
                    bkp.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(dst, bkp)
                    if digest(bkp) != digest(dst):
                        raise IOError("backup verification failed")
                elif digest(bkp) != digest(dst):
                    # destination differs from backup: already modified or drifted; refuse to clobber backup
                    if digest(dst) != digest(src):
                        raise IOError(f"destination drifted from backup (re-run restore first): {drel}")
                atomic_copy(src, dst)
                if digest(dst) != digest(src):
                    raise IOError("install verification failed")
            ok.append(str(drel))
        except Exception as e:
            fail.append(f"{drel}: {e}")
            print(f"FAIL {drel}: {e}", flush=True)
    print(f"\n{'RESTORE' if restore else 'INSTALL'}: {len(ok)} files ok, {len(fail)} failed", flush=True)
    if fail:
        print("\n".join(fail), flush=True)
        raise SystemExit(1)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("action", choices=("install", "restore"))
    ap.add_argument("game", type=Path)
    ap.add_argument("staging", type=Path)
    ap.add_argument("backup", type=Path)
    args = ap.parse_args()
    install(args.game, args.staging, args.backup, restore=args.action == "restore")
