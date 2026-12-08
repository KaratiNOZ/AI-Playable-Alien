"""Transfer only the added level textures, preserving native texture records and bytes."""

import argparse
from pathlib import Path
import struct


TABLE = "LEVEL_TEXTURE_HEADERS.ALL.BIN"
ARCHIVE = "LEVEL_TEXTURES.ALL.PAK"


def read_table(path):
    data = path.read_bytes()
    version, count, size = struct.unpack_from("<3I", data)
    if version != 45 or len(data) != 12 + size + count * 48:
        raise ValueError(f"Unexpected texture table: {path}")
    strings = data[12:12 + size]
    names = strings.split(b"\0")[:count]
    if any(not name for name in names):
        raise ValueError("Invalid texture name table")
    return strings, names, data[12 + size:]


def read_pak(path):
    data = path.read_bytes()
    header = list(struct.unpack_from(">8I", data))
    count = header[3]
    if header[:3] != [0, 14, 45] or header[4] != count:
        raise ValueError(f"Unexpected texture archive: {path}")
    base = 32 + count * 48
    records = [data[i:i + 48] for i in range(32, base, 48)]
    return header, records, data[base:]


def merge(original, staged, output):
    strings, names, records = read_table(original / TABLE)
    donor_strings, donor_names, donor_records = read_table(staged / TABLE)
    if len(donor_names) <= len(names) or donor_names[:len(names)] != names:
        raise ValueError("Original texture indices differ")
    names_end = sum(len(name) + 1 for name in names)
    appended_names = bytearray(strings[:names_end])
    appended_records = bytearray()
    for index in range(len(names), len(donor_names)):
        record = bytearray(donor_records[index * 48:(index + 1) * 48])
        offset = struct.unpack_from("<I", record, 40)[0]
        if donor_strings[offset:donor_strings.index(0, offset)] != donor_names[index]:
            raise ValueError("Imported texture name pointer does not match")
        struct.pack_into("<I", record, 40, len(appended_names))
        appended_names.extend(donor_names[index] + b"\0")
        appended_records.extend(record)
    appended_names.extend(bytes((-(12 + len(appended_names))) % 16))
    table = struct.pack("<3I", 45, len(donor_names), len(appended_names)) + appended_names + records + appended_records

    header, archive_records, original_payload = read_pak(original / ARCHIVE)
    _, donor_archive, donor_payload = read_pak(staged / ARCHIVE)
    added_records, added_payload = [], bytearray()
    covered = set()
    for original_record in donor_archive:
        texture = struct.unpack_from(">H", original_record, 34)[0]
        if texture < len(names):
            continue
        if texture >= len(donor_names):
            raise ValueError("Invalid imported texture index")
        size, padded, offset = struct.unpack_from(">3I", original_record, 8)
        if size > padded or offset + padded > len(donor_payload):
            raise ValueError("Invalid imported texture payload")
        record = bytearray(original_record)
        struct.pack_into(">I", record, 16, len(original_payload) + len(added_payload))
        added_records.append(record)
        added_payload.extend(donor_payload[offset:offset + padded])
        covered.add(texture)
    if covered != set(range(len(names), len(donor_names))):
        raise ValueError("An imported texture has no payload")
    ordered = sorted(archive_records + added_records, key=lambda record: struct.unpack_from(">I", record, 20)[0])
    header[3] = header[4] = len(ordered)
    with (output / ARCHIVE).open("wb") as file:
        for section in (struct.pack(">8I", *header), b"".join(ordered), original_payload, added_payload):
            file.write(section)
    (output / TABLE).write_bytes(table)
    print(f"Preserved {len(names)} original texture slots and added {len(donor_names) - len(names)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original_level", type=Path)
    parser.add_argument("staged_level", type=Path)
    parser.add_argument("output_directory", type=Path)
    args = parser.parse_args()
    args.output_directory.mkdir()
    merge(args.original_level / "RENDERABLE", args.staged_level / "RENDERABLE", args.output_directory)
