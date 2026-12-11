"""Stage separate multiplayer bodies using a display already present on the level."""

import argparse
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from append_table_job import read_rows, read_words
from author_mp_hospital_avatars import AVATAR_IDS, PLACEMENT_IDS
from sg import sg

from merge_taylor_commands import AVATAR, DISPLAY, PLAIN_PARAMETERS, STRING, headers


BODY_NAME = r"PLAYABLE_ALIEN\MULTIPLAYER\TAYLOR"
NPC_TAYLOR = 0x3A762526
NPC_SAMUELS = 0xAF23CA69
NATIVE_SAMUELS_DISPLAY = 0xC03257C5
SAMUELS_AVATAR_IDS = tuple(sg(f"PlayableAlienMpSamuelsAvatar{i + 1}") for i in range(len(AVATAR_IDS)))
SAMUELS_PLACEMENT_IDS = tuple(sg(f"PlayableAlienMpSamuelsPlacement{i + 1}") for i in range(len(AVATAR_IDS)))
NATIVE_TAYLOR_DISPLAY = 0x6D1DCF62  # DisplayModel:TAYLOR
NATIVE_TAYLOR_WOUND = 0xE2F5D003  # Four wound renderables, separate from clothing.
CLEAN_TAYLOR_MODEL = "TAYLOR_MP_CLEAN"
CHARACTER = sg("Character")
TAYLOR_GLASSES = 0x74B734F4
CHARACTER_ATTACHMENTS = 0x62CDCFD6


def add_clean_taylor_display(source, offsets, append, words):
    display = NATIVE_TAYLOR_DISPLAY
    clean_name = f"DisplayModel:{CLEAN_TAYLOR_MODEL}"
    clean_id = sg(f"PlayableAlienMp{clean_name}")
    if clean_id in offsets:
        return
    model = read_words(source, offsets[display], 29)
    if (model[0] or model[4] != display or
            any(model[index] for index in (6, 10, 12, 14, 16, 22, 24, 26)) or
            read_words(source, model[2], model[3]) != [display, 0] or
            tuple(model[27:29]) not in ((0, 0), (model[18], model[18]))):
        raise ValueError("Unexpected Taylor display layout")
    name_offset = append(struct.pack("<I", sg(clean_name)) + clean_name.encode("ascii") + b"\0")
    model[1:5] = [0x80000000 | name_offset, words((clean_id, 0)), 2, clean_id]
    for index, width in ((7, 3), (17, 2)):
        rows = read_rows(source, model, index, width)
        if sum(row[0] == NATIVE_TAYLOR_WOUND for row in rows) != 1:
            raise ValueError("Taylor wound component is missing or ambiguous")
        rows = [(clean_id if entity == display else entity, *rest)
                for entity, *rest in rows if entity != NATIVE_TAYLOR_WOUND]
        if index == 7:
            rows.sort()
        model[index:index + 2] = [words(value for row in rows for value in row), len(rows)]
    model[27:29] = [model[18], model[18]]
    offsets[clean_id] = words(model)


def retarget_taylor(source, slots=len(AVATAR_IDS), display_model=CLEAN_TAYLOR_MODEL):
    """Point the multiplayer slots at the selected Taylor display."""
    offsets = headers(source)
    if NATIVE_TAYLOR_DISPLAY not in offsets:
        raise ValueError("The native DisplayModel:TAYLOR is missing")
    data = bytearray(source)

    def append(blob):
        offset = len(data) // 4
        data.extend(blob)
        data.extend(bytes(-len(data) % 4))
        return offset

    def words(values):
        values = list(values)
        return append(struct.pack(f"<{len(values)}I", *values))

    if display_model == CLEAN_TAYLOR_MODEL:
        add_clean_taylor_display(source, offsets, append, words)
    elif display_model != "TAYLOR":
        raise ValueError(f"Unsupported Taylor display {display_model}")

    model_key = sg("display_model")
    replacement = None
    for i, avatar in enumerate(AVATAR_IDS[:slots]):
        body_id = sg(BODY_NAME + (f"_{i + 1}" if i else ""))
        body = read_words(source, offsets[body_id], 29)
        if (avatar, CHARACTER) not in read_rows(source, body, 17, 2):
            raise ValueError(f"Taylor slot {i + 1} has no native Character")
        groups = read_rows(source, body, 7, 3)
        group_index, = [j for j, (entity, _, _) in enumerate(groups) if entity == avatar]
        _, start, count = groups[group_index]
        params = read_rows(source, (start, count), 0, 2)
        param_index, = [j for j, (key, _) in enumerate(params) if key == model_key]
        _, old_value = params[param_index]
        kind, pointer, old_hash = read_words(source, old_value, 3)
        if kind != STRING or pointer != (0x80000000 | (old_value + 2)):
            raise ValueError(f"Unexpected display_model string in Taylor slot {i + 1}")
        position = (old_value + 3) * 4
        old_model = source[position:source.index(0, position)].decode("ascii")
        if old_model not in ("TAYLOR", "TAYLOR_GP", CLEAN_TAYLOR_MODEL) or old_hash != sg(old_model):
            raise ValueError(f"Unexpected Taylor slot model {old_model}")
        if old_model == display_model:
            continue
        if replacement is None:
            start = len(data) // 4
            replacement = append(struct.pack("<3I", STRING, 0x80000000 | (start + 2), sg(display_model)) + display_model.encode("ascii") + b"\0")
        params[param_index] = model_key, replacement
        groups[group_index] = avatar, words(word for row in params for word in row), count
        body[7:9] = words(word for row in groups for word in row), len(groups)
        offsets[body_id] = words(body)

    if len(data) == len(source):
        return source
    param_offset, param_count = read_words(source, 3, 2)
    parameters = read_words(source, param_offset, param_count)
    if replacement is not None:
        parameters.append(replacement)
    parameter_table = words(parameters)
    composite_table = words(offsets[key] for key in sorted(offsets))
    struct.pack_into("<4I", data, 12, parameter_table, len(parameters), composite_table, len(offsets))
    return bytes(data)


def add_taylor_glasses(source, slots):
    """Recreate the native glasses attachment in each dedicated Taylor composite."""
    offsets = headers(source)
    if TAYLOR_GLASSES not in offsets or NPC_TAYLOR not in offsets:
        return source
    prepared = bytearray(source)

    def words(values):
        values = list(values)
        offset = len(prepared) // 4
        prepared.extend(struct.pack(f"<{len(values)}I", *values))
        return offset

    def write_rows(rows):
        return [words(value for row in rows for value in row), len(rows)]

    template = read_words(source, offsets[NPC_TAYLOR], 29)
    native_functions = read_rows(source, template, 17, 2)
    glasses, = [entity for entity, kind in native_functions if kind == TAYLOR_GLASSES]
    attachment, = [entity for entity, kind in native_functions if kind == CHARACTER_ATTACHMENTS]
    accessory_params = [group for group in read_rows(source, template, 7, 3) if group[0] in (glasses, attachment)]
    glasses_links = None
    character_links = None
    attachment_links = None
    for entity, start, count in read_rows(source, template, 5, 3):
        connections = read_rows(source, [start, count], 0, 4)
        if entity == glasses:
            if any(row[3] != glasses for row in connections):
                raise ValueError("Glasses link to a storyline entity")
            glasses_links = entity, start, count
        elif entity == 0x2A05B078:
            character_links = [(key, output, pin, target) for key, output, pin, target in connections if target == glasses]
        elif entity == attachment:
            attachment_links = connections
    if (glasses_links is None or character_links is None or len(character_links) != 2 or
            len(accessory_params) != 2 or attachment_links is None or
            {target for _, _, _, target in attachment_links} != {0x2A05B078, glasses}):
        raise ValueError("Unexpected Taylor glasses graph")

    changed = False
    for i, avatar in enumerate(AVATAR_IDS[:slots]):
        body_id = sg(BODY_NAME + (f"_{i + 1}" if i else ""))
        if body_id not in offsets:
            continue
        body = read_words(source, offsets[body_id], 29)
        functions = read_rows(source, body, 17, 2)
        if (glasses, TAYLOR_GLASSES) in functions:
            continue
        if functions != [(avatar, CHARACTER)] or body[6]:
            raise ValueError("Unexpected multiplayer Taylor slot layout")
        params = read_rows(source, body, 7, 3)
        bindings = [(key, output, sg("reference"), avatar) if target == 0x2A05B078 else (key, output, pin, target)
                    for key, output, pin, target in attachment_links]
        body[5:7] = write_rows(sorted([(avatar, *write_rows(character_links)), glasses_links, (attachment, *write_rows(bindings))]))
        body[7:9] = write_rows(sorted(params + accessory_params))
        body[17:19] = write_rows(functions + [(glasses, TAYLOR_GLASSES), (attachment, CHARACTER_ATTACHMENTS)])
        offsets[body_id] = words(body)
        changed = True

    if changed:
        table = words(offsets[key] for key in sorted(offsets))
        struct.pack_into("<2I", prepared, 20, table, len(offsets))
    return prepared if changed else source


def stage(source, display_model="TAYLOR_GP", slots=1, donor=None):
    if not 1 <= slots <= len(AVATAR_IDS) or AVATAR_IDS[0] != AVATAR:
        raise ValueError("Invalid multiplayer avatar slot count or template ID")
    if len(source) % 4:
        raise ValueError("The original COMMANDS.PAK is not word-aligned")
    data = bytearray(source)
    offsets = headers(source)
    samuels = display_model == "SAMUELS"
    avatar_ids = SAMUELS_AVATAR_IDS if samuels else AVATAR_IDS
    body_name_prefix = r"PLAYABLE_ALIEN\MULTIPLAYER\SAMUELS" if samuels else BODY_NAME
    name_prefix = "PLAYABLE_ALIEN_MP_SAMUELS" if samuels else "PLAYABLE_ALIEN_MP_TAYLOR"
    template_id = NPC_SAMUELS if samuels else NPC_TAYLOR
    display = NATIVE_SAMUELS_DISPLAY if samuels else DISPLAY if display_model == "TAYLOR_GP" else NATIVE_TAYLOR_DISPLAY
    if display not in offsets:
        raise ValueError(f"{display_model} is absent from this level")
    template_data = source if template_id in offsets else donor
    if template_data is None or template_id not in headers(template_data):
        raise ValueError(f"Missing native Character template for {display_model}")
    root_id, _, _, param_offset, param_count = read_words(source, 0, 5)
    root = read_words(source, offsets[root_id], 29)
    template = read_words(template_data, headers(template_data)[template_id], 29)
    places = read_rows(source, root, 17, 2)
    if not 0 <= root[27] <= root[28] <= len(places) or any(kind not in offsets for _, kind in places[root[27]:root[28]]):
        raise ValueError("Unexpected root placement layout")
    group = dict((entity, (offset, count)) for entity, offset, count in read_rows(template_data, template, 7, 3))
    model_key = sg("display_model")
    matched = [dict(read_rows(template_data, group[entity], 0, 2))
               for entity, kind in read_rows(template_data, template, 17, 2)
               if kind == CHARACTER and entity in group]
    params, = [entry for entry in matched if model_key in entry]
    for key in ("is_player", "spawn_on_reset"):
        if read_words(template_data, params[sg(key)], 2) != [0x96760BF0, 0]:
            raise ValueError(f"Unexpected {display_model} {key}")

    def append(blob):
        offset = len(data) // 4
        data.extend(blob)
        data.extend(bytes(-len(data) % 4))
        return offset

    def words(values):
        values = list(values)
        return append(struct.pack(f"<{len(values)}I", *values))

    if display_model == CLEAN_TAYLOR_MODEL:
        add_clean_taylor_display(source, offsets, append, words)

    parameters = read_words(source, param_offset, param_count)
    if template_data is not source:
        for key, offset in params.items():
            kind = read_words(template_data, offset, 1)[0]
            if kind == STRING:
                pointer = read_words(template_data, offset + 1, 1)[0]
                if pointer != 0x80000000 | (offset + 2):
                    raise ValueError("Unexpected donor string pointer")
                start = (offset + 2) * 4
                end = template_data.index(0, start + 4)
                position = len(data) // 4
                replacement = append(struct.pack("<2I", kind, 0x80000000 | (position + 2))
                                     + template_data[start:end + 1])
            else:
                replacement = words(read_words(template_data, offset, PLAIN_PARAMETERS[kind]))
            params[key] = replacement
            parameters.append(replacement)

    def set_parameter(key, value):
        position = len(data) // 4
        parameters.append(append(struct.pack("<3I", STRING, 0x80000000 | (position + 2), sg(value)) +
                                 value.encode("ascii") + b"\0"))
        params[sg(key)] = position

    set_parameter("display_model", display_model)
    for i, avatar in enumerate(avatar_ids[:slots]):
        suffix = "" if i == 0 else f"_{i + 1}"
        body_name = body_name_prefix + suffix
        body_id = sg(body_name)
        placement = SAMUELS_PLACEMENT_IDS[i] if samuels else PLACEMENT_IDS[i] if i else sg("PlayableAlienMpTaylorPlacement")
        if body_id in offsets or any(entity == placement for entity, _ in places):
            raise ValueError(f"Avatar slot {i + 1} is already staged")
        set_parameter("name", name_prefix + suffix)
        name = append(struct.pack("<I", body_id) + body_name.encode("ascii") + b"\0")
        param_group = words(value for row in sorted(params.items()) for value in row)
        body = [0] * 29
        body[1:5] = [0x80000000 | name, words((body_id, 0)), 2, body_id]
        body[7:9] = [words((avatar, param_group, len(params))), 1]
        body[17:19] = [words((avatar, CHARACTER)), 1]
        offsets[body_id] = words(body)
        # Some DLC roots keep external placements after the local composite range.
        places.insert(root[28] + i, (placement, body_id))
    root[17:19] = [words(value for row in places for value in row), len(places)]
    root[28] += slots
    offsets[root_id] = words(root)
    table = words(parameters)
    composites = words(offsets[key] for key in sorted(offsets))
    struct.pack_into("<4I", data, 12, table, len(parameters), composites, len(offsets))
    return data


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--display-model", choices=("TAYLOR_GP", "TAYLOR", CLEAN_TAYLOR_MODEL, "SAMUELS"), default="TAYLOR_GP")
    parser.add_argument("--slots", type=int, choices=range(1, len(AVATAR_IDS) + 1), default=1)
    args = parser.parse_args()
    result = stage(args.original.read_bytes(), args.display_model, args.slots)
    with args.output.open("xb") as file:
        file.write(result)
