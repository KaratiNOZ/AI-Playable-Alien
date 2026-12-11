"""Extend native material, collision, and skeletal tables using the staged avatar."""

import argparse
from pathlib import Path
import struct


MTL = Path("RENDERABLE/LEVEL_MODELS.MTL")
CST = Path("RENDERABLE/LEVEL_MODELS.CST")
COLLISION = Path("WORLD/COLLISION.BIN")
ANIMATION = Path("WORLD/ENVIRONMENT_ANIMATION.DAT")


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def section(data, index, count, size):
    start, end = index * size, (index + count) * size
    if not 0 <= start <= end <= len(data):
        raise ValueError("Invalid source resource range")
    return data[start:end]


def materials(original, donor, output):
    def read(base):
        data, constants = (base / MTL).read_bytes(), (base / CST).read_bytes()
        header = data[:44]
        start = u32(data, 8) + 4
        count, record_size = struct.unpack_from("<2H", header, 40)
        if record_size != 296 or start + count * record_size != len(data):
            raise ValueError("Unexpected material record layout")
        length = u32(data, 36)
        strings = data[44:44 + length]
        records = [data[i:i + 296] for i in range(start, len(data), 296)]
        names = [strings[i:strings.index(0, i)] for record in records if (i := u32(record, 88)) >= 0]
        offsets = list(struct.unpack_from("<5I", header, 12)) + [len(constants)]
        arrays = [constants[i:j] for i, j in zip(offsets, offsets[1:])]
        return header, strings, records, names, arrays

    header, strings, records, names, raw_arrays = read(original)
    _, _, donor_records, donor_names, donor_arrays = read(donor)
    if donor_names[:len(names)] != names or len(donor_names) <= len(names):
        raise ValueError("Unexpected original material indices")
    # Existing rows are copied verbatim. Texture and shader table order is
    # checked by their own merge routines before imported materials are used.
    names_blob = bytearray(strings)
    arrays = [bytearray(data) for data in raw_arrays]
    for i in range(len(records), len(donor_records)):
        record = bytearray(donor_records[i])
        for stage, array in enumerate(arrays):
            count = record[76 + stage]
            offset = u32(record, 56 + stage * 4)
            if count:
                struct.pack_into("<I", record, 56 + stage * 4, len(array) // 4)
                array.extend(section(donor_arrays[stage], offset, count, 4))
        struct.pack_into("<I", record, 88, len(names_blob))
        names_blob.extend(donor_names[i] + b"\0")
        records.append(record)
    size = len(names_blob)
    names_blob.extend(bytes((-(40 + size)) % 16))
    start = 44 + len(names_blob)
    header = bytearray(header)
    struct.pack_into("<I", header, 0, start + 296 * len(records) - 4)
    struct.pack_into("<I", header, 8, start - 4)
    struct.pack_into("<5I", header, 12, *(sum(map(len, arrays[:i])) for i in range(5)))
    struct.pack_into("<IH", header, 36, size, len(records))
    (output / MTL).write_bytes(header + names_blob + b"".join(records))
    (output / CST).write_bytes(b"".join(arrays))
    print(f"Preserved {len(names)} original materials and added {len(records) - len(names)}")


def collisions(original, donor, output):
    sizes = (32, 96, 16, 2)

    def read(base):
        data = (base / COLLISION).read_bytes()
        if data[:12] != bytes.fromhex("0ca0feef 02000000 00000000") or u32(data, 12) != len(data) - 32:
            raise ValueError("Unexpected collision header")
        offset, arrays = 32, []
        for count, size in zip(struct.unpack_from("<4I", data, 16), sizes):
            arrays.append(data[offset:offset + count * size])
            offset += count * size
        if offset != len(data):
            raise ValueError("Collision sections do not match the file size")
        return data[:16], arrays

    header, base = read(original)
    _, imported = read(donor)
    result = [bytearray(array) for array in base]
    first = len(base[0]) // sizes[0]
    count = len(imported[0]) // sizes[0]
    if count <= first:
        raise ValueError("No Taylor collision records")
    for i in range(first, count):
        record = bytearray(section(imported[0], i, 1, sizes[0]))
        vertices, bones, vertex_index, bone_index = struct.unpack_from("<2I2Q", record)
        struct.pack_into("<2Q", record, 8, len(result[2]) // sizes[2], len(result[1]) // sizes[1])
        result[0].extend(record)
        result[2].extend(section(imported[2], vertex_index, vertices, sizes[2]))
        for j in range(bone_index, bone_index + bones):
            bone = bytearray(section(imported[1], j, 1, sizes[1]))
            triangles, vertex_count, triangle_index, vertices_index = struct.unpack_from("<2I2Q", bone, 72)
            triangle_start = len(result[3]) // sizes[3]
            result[3].extend(section(imported[3], triangle_index, triangles, sizes[3]))
            vertex_start = len(result[3]) // sizes[3]
            result[3].extend(section(imported[3], vertices_index, vertex_count, sizes[3]))
            struct.pack_into("<2Q", bone, 80, triangle_start, vertex_start)
            result[1].extend(bone)
    header = bytearray(header)
    struct.pack_into("<I", header, 12, sum(map(len, result)))
    counts = struct.pack("<4I", *(len(array) // size for size, array in zip(sizes, result)))
    (output / COLLISION).write_bytes(header + counts + b"".join(result))
    print(f"Preserved {first} original collision records and added {count - first}")


def animations(original, donor, output):
    # Header order: first matrices, second matrices, details, definitions, two id tables.
    sizes = (64, 64, 48, 112, 4, 4)

    def read(base):
        data = (base / ANIMATION).read_bytes()
        if u32(data, 0) != 4 or u32(data, 4) != len(data):
            raise ValueError("Unexpected environment animation header")
        result = []
        for i, size in enumerate(sizes):
            offset, count = struct.unpack_from("<2I", data, 8 + i * 8)
            result.append(data[offset:offset + count * size])
            if len(result[-1]) != count * size:
                raise ValueError("Invalid environment animation section")
        return data[:64], result

    header, base = read(original)
    _, imported = read(donor)
    original_rows = len(base[3]) // sizes[3]
    imported_rows = len(imported[3]) // sizes[3]
    if imported_rows <= original_rows or any(
        u32(base[3], i * 112 + 72) != u32(imported[3], i * 112 + 72) for i in range(original_rows)
    ):
        raise ValueError("Original environment animation indices differ")
    result = [bytearray(array) for array in base]
    if len(result[0]) != len(result[1]):
        raise ValueError("Native matrix tables differ in size")
    for i in range(original_rows, imported_rows):
        row = bytearray(section(imported[3], i, 1, 112))
        for group, index_offset, count_offset in ((4, 80, 76), (5, 88, 84), (2, 100, 104)):
            index, count = u32(row, index_offset), u32(row, count_offset)
            struct.pack_into("<I", row, index_offset, len(result[group]) // sizes[group])
            result[group].extend(section(imported[group], index, count, sizes[group]))
        matrix_index, matrices = u32(row, 96), u32(row, 92)
        struct.pack_into("<I", row, 96, len(result[0]) // sizes[0])
        for group in (0, 1):
            result[group].extend(section(imported[group], matrix_index, matrices, sizes[group]))
        result[3].extend(row)
    header = bytearray(header)
    payload = bytearray()
    for index in (3, 0, 1, 4, 5, 2):
        array = result[index]
        struct.pack_into("<2I", header, 8 + index * 8, 64 + len(payload), len(array) // sizes[index])
        payload.extend(array)
    struct.pack_into("<I", header, 4, 64 + len(payload))
    (output / ANIMATION).write_bytes(header + payload)
    print(f"Preserved {original_rows} original environment animations and added {imported_rows - original_rows}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original_level", type=Path)
    parser.add_argument("staged_level", type=Path)
    parser.add_argument("output_directory", type=Path)
    args = parser.parse_args()
    (args.output_directory / "RENDERABLE").mkdir(parents=True)
    (args.output_directory / "WORLD").mkdir()
    for merge in (materials, collisions, animations):
        merge(args.original_level, args.staged_level, args.output_directory)
