"""Merge the two Taylor definitions without reserializing the original level."""

import argparse
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from append_table_job import read_rows, read_words


DISPLAY = 0x5B283D7F  # DisplayModel:TAYLOR_GP
AVATAR = 0xB498B7BD
STRING = 0x38CD1184
PLAIN_PARAMETERS = {0x9308AFF6: 2, 0x02D76BDA: 7, 0x96760BF0: 2, 0x8C62A7BF: 3}


def headers(data):
    return {read_words(data, offset + 4, 1)[0]: offset
            for offset in read_words(data, *read_words(data, 5, 2))}


def merge(original, authored, display_ids=None):
    data = bytearray(original)
    original_headers, authored_headers = headers(original), headers(authored)
    root_id, _, _, param_offset, param_count = read_words(original, 0, 5)
    original_root = read_words(original, original_headers[root_id], 29)
    authored_root = read_words(authored, authored_headers[root_id], 29)
    original_placements = read_rows(original, original_root, 17, 2)
    authored_placements = read_rows(authored, authored_root, 17, 2)
    body_id = None if display_ids is not None else next(
        target for _, target in authored_placements if target in authored_headers and
        any(entity == AVATAR for entity, _ in read_rows(authored, read_words(authored, authored_headers[target], 29), 17, 2))
    )
    parameters = read_words(original, param_offset, param_count)
    remapped_parameters = {}

    def append(blob):
        offset = len(data) // 4
        data.extend(blob)
        data.extend(bytes(-len(data) % 4))
        return offset

    def words(values):
        values = list(values)
        return append(struct.pack(f"<{len(values)}I", *values))

    def move_string(offset):
        start = offset * 4
        end = authored.index(0, start + 4) + 1
        return append(authored[start:end])

    def move_parameter(offset):
        if offset in remapped_parameters:
            return remapped_parameters[offset]
        kind = read_words(authored, offset, 1)[0]
        if kind == STRING:
            pointer = read_words(authored, offset + 1, 1)[0]
            if pointer != 0x80000000 | (offset + 2):
                raise ValueError(f"Unexpected string location at {offset:#x}")
            start = (offset + 2) * 4
            end = authored.index(0, start + 4) + 1
            new_offset = len(data) // 4
            append(struct.pack("<2I", kind, 0x80000000 | (new_offset + 2)) + authored[start:end])
        elif kind in PLAIN_PARAMETERS:
            new_offset = words(read_words(authored, offset, PLAIN_PARAMETERS[kind]))
        else:
            raise ValueError(f"Unsupported avatar parameter type {kind:#x}")
        remapped_parameters[offset] = new_offset
        parameters.append(new_offset)
        return new_offset

    def copy_composite(composite_id):
        header = read_words(authored, authored_headers[composite_id], 29)
        if any(header[index] for index in (10, 12, 14, 16, 22, 24, 26, 27, 28)):
            raise ValueError(f"Unexpected nested scripting data in {composite_id:#x}")
        header[1] = 0x80000000 | move_string(header[1] & 0xFFFFFF)
        header[2] = words(read_words(authored, header[2], header[3]))
        links = [(entity, words(read_words(authored, offset, count * 4)), count)
                 for entity, offset, count in read_rows(authored, header, 5, 3)]
        header[5] = words(value for link in links for value in link)
        groups = []
        for entity, offset, count in read_rows(authored, header, 7, 3):
            entries = read_rows(authored, (offset, count), 0, 2)
            groups.append((entity, words(value for name, old in entries for value in (name, move_parameter(old))), count))
        header[7] = words(value for group in groups for value in group)
        header[17] = words(read_words(authored, header[17], header[18] * 2))
        header[19] = words(read_words(authored, header[19], header[20] * 10))
        for index in (9, 11, 13, 15, 21, 23, 25):
            header[index] = 0
        return words(header)

    for display_id in (DISPLAY,) if display_ids is None else display_ids:
        if display_id in original_headers:
            raise ValueError(f"The original already contains display {display_id:#x}")
        original_headers[display_id] = copy_composite(display_id)
    renew_placement = body_id is not None and body_id not in original_headers
    if body_id is not None:
        original_headers[body_id] = copy_composite(body_id)
    if renew_placement:
        added = [(entity, kind) for entity, kind in authored_placements if kind == body_id]
        if len(added) != 1 or added[0][0] in {entity for entity, _ in original_placements}:
            raise ValueError("Expected one new avatar placement")
        original_root[17] = words(value for row in original_placements + added for value in row)
        original_root[18] += 1
        original_root[28] += 1
        original_headers[root_id] = words(original_root)
    elif body_id is not None and not any(target == body_id for _, target in original_placements):
        raise ValueError("Existing avatar has no root placement")
    index = words(parameters)
    comp_index = words(original_headers[key] for key in sorted(original_headers))
    struct.pack_into("<4I", data, 12, index, len(parameters), comp_index, len(original_headers))
    assert data[:12] == original[:12] and data[28:len(original)] == original[28:]
    return data


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original", type=Path)
    parser.add_argument("authored", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    result = merge(args.original.read_bytes(), args.authored.read_bytes())
    with args.output.open("xb") as file:
        file.write(result)
