"""Append authored furniture inspection points to the HospitalLower CATHODE package."""
import argparse
import json
from pathlib import Path
import struct

LOW, DESK = 0x73038D96, 0x923CDA13
ANIMATION, MARKER = 0x893C7675, 0xE6AC7F16
ANIMATION_PARAM, POSITION_PARAM = 0xDC1FFF0A, 0xB3D785E3
ALIEN_FILTER, RANDOM_STOP = 0xD3029931, 0xA5F8BCEF
OLD_CLIP = b"job_flare_hiding_spot_low_001"
DESK_CLIP = b"job_flare_hiding_spot_desk_001"
DESK_NAME = b"ARCHETYPES\\JOBS\\SEARCHFLAREHIDINGSPOTDESK"


def read_words(data, offset, count):
    return list(struct.unpack_from(f"<{count}I", data, offset * 4))


def read_rows(data, header, index, width):
    offset, count = header[index:index + 2]
    values = read_words(data, offset, count * width)
    return [tuple(values[i:i + width]) for i in range(0, len(values), width)]


def patch(source, points, name_hash, clip_hash):
    data = bytearray(source)

    def append(payload):
        offset = len(data) // 4
        data.extend(payload)
        data.extend(b"\0" * (-len(data) % 4))
        return offset

    def words(values):
        return append(struct.pack(f"<{len(values)}I", *values))

    def set_rows(header, index, rows):
        header[index:index + 2] = words([word for row in rows for word in row]), len(rows)

    def replace_group(header, index, entity, width, modify):
        groups = read_rows(data, header, index, 3)
        slot = next(i for i, group in enumerate(groups) if group[0] == entity)
        _, offset, count = groups[slot]
        rows = read_rows(data, [offset, count], 0, width)
        rows = modify(rows)
        groups[slot] = entity, words([word for row in rows for word in row]), len(rows)
        set_rows(header, index, groups)

    root_id, _, _, param_index, param_count, comp_index, comp_count = read_words(data, 0, 7)
    parameters = read_words(data, param_index, param_count)
    composites = read_words(data, comp_index, comp_count)
    by_id = {read_words(data, offset + 4, 1)[0]: i for i, offset in enumerate(composites)}
    if DESK in by_id or LOW not in by_id:
        raise ValueError("Expected an original COMMANDS.PAK with a native low inspection job")
    root = read_words(data, composites[by_id[root_id]], 29)
    desk = read_words(data, composites[by_id[LOW]], 29)
    if len(data) % 4:
        raise ValueError("Unaligned source package")

    # Keep the original file and all unknown blocks. Only these pointer tables
    # are supplemented; they refer to original data unless explicitly replaced.
    desk[1] = 0x80000000 | append(struct.pack("<I", name_hash) + DESK_NAME + b"\0")
    desk[2] = len(data) // 4
    desk[4] = DESK

    def substitute(rows, key, make_value):
        i = next(i for i, row in enumerate(rows) if row[0] == key)
        new_offset = make_value(rows[i][1])
        rows[i] = key, new_offset
        parameters.append(new_offset)
        return rows

    def desk_clip(old):
        clip_start = old * 4 + 12
        if data[clip_start:clip_start + len(OLD_CLIP) + 1] != OLD_CLIP + b"\0":
            raise ValueError("Unexpected original hiding spot clip")
        data_type = read_words(data, old, 1)[0]
        string_offset = 0x80000000 | (len(data) // 4 + 2)
        return append(struct.pack("<III", data_type, string_offset, clip_hash) + DESK_CLIP + b"\0")

    replace_group(desk, 7, ANIMATION, 2, lambda rows: substitute(rows, ANIMATION_PARAM, desk_clip))
    _, marker_params, marker_count = next(row for row in read_rows(data, desk, 7, 3) if row[0] == MARKER)
    transform_type = next(read_words(data, offset, 1)[0] for key, offset in
                          read_rows(data, [marker_params, marker_count], 0, 2) if key == POSITION_PARAM)
    replace_group(desk, 7, MARKER, 2, lambda rows: substitute(
        rows, POSITION_PARAM, lambda old: words([transform_type, 0, 0, 0, 0, 0, 0])))
    replace_group(desk, 5, ALIEN_FILTER, 4, lambda rows: [row for row in rows if row[3] != RANDOM_STOP])

    root_params = read_rows(data, root, 7, 3)
    functions = read_rows(data, root, 17, 2)
    first_instance, end_instance = root[27:29]
    if not 0 <= first_instance < end_instance <= len(functions):
        raise ValueError("The root composite layout differs")
    used = {entity for entity, _ in functions}
    instances = []
    for entity, x, y, z, yaw in points:
        if entity in used:
            raise ValueError(f"Duplicate furniture point {entity:08X}")
        used.add(entity)
        transform = append(struct.pack("<I6f", transform_type, x, y, z, yaw, 0, 0))
        parameters.append(transform)
        root_params.append((entity, words([POSITION_PARAM, transform]), 1))
        instances.append((entity, DESK))
    set_rows(root, 7, sorted(root_params))
    insert_at = next((i for i in range(first_instance, end_instance) if functions[i][1] > DESK), end_instance)
    functions[insert_at:insert_at] = instances
    set_rows(root, 17, functions)
    root[28] += len(instances)

    composites[by_id[root_id]] = words(root)
    composites.append(words(desk))
    composites.sort(key=lambda offset: read_words(data, offset + 4, 1)[0])
    param_table, comp_table = words(parameters), words(composites)
    struct.pack_into("<4I", data, 12, param_table, len(parameters), comp_table, len(composites))
    return data


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--points", type=Path, required=True)
    parser.add_argument("--name-hash", required=True, type=lambda value: int(value, 16))
    parser.add_argument("--clip-hash", required=True, type=lambda value: int(value, 16))
    args = parser.parse_args()
    if args.source.resolve() == args.output.resolve():
        parser.error("Choose an output path other than the game package")
    rows = json.loads(args.points.read_text(encoding="ascii"))
    points = [(int(row["Id"], 16), row["X"], row["Y"], row["Z"], row["Yaw"]) for row in rows]
    args.output.write_bytes(patch(args.source.read_bytes(), points, args.name_hash, args.clip_hash))
