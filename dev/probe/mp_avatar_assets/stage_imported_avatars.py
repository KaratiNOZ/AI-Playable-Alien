"""Merge native avatar displays and slots into a candidate level package."""

import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

from merge_taylor_commands import headers, merge
from merge_taylor_models import (
    MODEL_BIN, MODEL_PAK, RENDERABLES, merge_model_bin, merge_model_pak, merge_renderables,
)
from merge_taylor_level_data import COLLISION, animations, collisions, materials
from merge_taylor_shaders import merge as shaders
from merge_taylor_textures import merge as textures
from stage_native_avatars import COMMANDS, EXCLUDED, packaged_base
from stage_stock_taylor import (
    AVATAR_IDS, CLEAN_TAYLOR_MODEL, NATIVE_SAMUELS_DISPLAY, NATIVE_TAYLOR_DISPLAY,
    add_taylor_glasses, retarget_taylor, sg, stage,
)


def original_commands(level):
    commands = level / COMMANDS
    for suffix in (".alienmod.bak", ".pre-mp-avatar.bak"):
        backup = commands.with_name(commands.name + suffix)
        if backup.is_file():
            return backup.read_bytes()
    return commands.read_bytes()


def missing_displays(stock):
    displays = headers(stock)
    if NATIVE_TAYLOR_DISPLAY not in displays:
        yield NATIVE_TAYLOR_DISPLAY, b"..\\CHARACTERS\\TAYLOR\\model0.cs2"
    if NATIVE_SAMUELS_DISPLAY not in displays:
        yield NATIVE_SAMUELS_DISPLAY, b"..\\CHARACTERS\\SAMUELS\\model0.cs2"


def stage_import(original, authored, donor, output, commands_patch, original_world=None):
    if original.name.upper() in EXCLUDED or output.exists():
        raise ValueError("Choose a supported level and a new output directory")
    original_world = original if original_world is None else original_world
    stock = original_commands(original_world)
    imports = dict(missing_displays(stock))
    commands = packaged_base(commands_patch, stock) if commands_patch is not None else stock
    if imports:
        commands = merge(commands, (authored / COMMANDS).read_bytes(), imports)
    templates = original_commands(donor)
    for role, display in (("TAYLOR", CLEAN_TAYLOR_MODEL), ("SAMUELS", "SAMUELS")):
        if sg(f"PLAYABLE_ALIEN\\MULTIPLAYER\\{role}") not in headers(commands):
            commands = stage(commands, display, len(AVATAR_IDS), donor=templates)
    commands = retarget_taylor(commands)
    commands = add_taylor_glasses(commands, len(AVATAR_IDS))

    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        candidate = Path(temp) / "level"
        (candidate / "WORLD").mkdir(parents=True)
        (candidate / COMMANDS).write_bytes(commands)
        if imports:
            (candidate / "RENDERABLE").mkdir()
            models, index = merge_model_bin((original / MODEL_BIN).read_bytes(),
                                            (authored / MODEL_BIN).read_bytes(), imports.values())
            (candidate / MODEL_BIN).write_bytes(models)
            (candidate / MODEL_PAK).write_bytes(merge_model_pak(
                (original / MODEL_PAK).read_bytes(), (authored / MODEL_PAK).read_bytes(), index))
            (candidate / RENDERABLES).write_bytes(merge_renderables(
                (original_world / RENDERABLES).read_bytes(), (authored / RENDERABLES).read_bytes(), index))
            shaders(original / "RENDERABLE", authored / "RENDERABLE", candidate / "RENDERABLE")
            textures(original / "RENDERABLE", authored / "RENDERABLE", candidate / "RENDERABLE")
            materials(original, authored, candidate)
            animations(original_world, authored, candidate)
            if (authored / COLLISION).is_file():
                collisions(original_world, authored, candidate)
            morphs = "WORLD/MORPH_TARGET_DB.BIN"
            if (authored / morphs).is_file():
                shutil.copyfile(authored / morphs, candidate / morphs)
        candidate.rename(output)


def stage_level(tool, game, level, donor, output, commands_patch):
    game = game.resolve()
    production = game / "DATA/ENV/PRODUCTION"
    original = (production / level).resolve()
    if not original.is_relative_to(production) or output.resolve().is_relative_to(game) or output.exists():
        raise ValueError("Use a level from this installation and a new staging directory outside the game")
    if level.name.upper().endswith("_PATCH"):
        raise ValueError("Choose the base level name. Its active WORLD overlay is included automatically.")
    overlay = original.with_name(original.name + "_PATCH")
    world = overlay if level.name.upper() in {"BSPNOSTROMO_RIPLEY", "BSPNOSTROMO_TWOTEAMS"} and overlay.is_dir() else original
    if world != original and commands_patch is not None:
        commands_patch = commands_patch.parents[1].with_name(overlay.name) / COMMANDS
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        workspace = Path(temp)
        authored = workspace / "authored"
        candidate = workspace / "candidate"
        command = ["dotnet", str(tool), str(game)]
        if any(missing_displays(original_commands(world))):
            subprocess.run([*command, "--import-missing", str(donor), str(level), str(authored)], check=True)
        stage_import(original, authored, production / donor, candidate, commands_patch, world)
        subprocess.run([*command, "--verify-avatars", str(level), str(candidate)], check=True)
        candidate.rename(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("tool", "game", "level", "output"):
        parser.add_argument(argument, type=Path)
    parser.add_argument("--donor", type=Path, default=Path("SCI_HUB"))
    parser.add_argument("--commands-patch", type=Path)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    stage_level(args.tool, args.game, args.level, args.donor, args.output, args.commands_patch)
