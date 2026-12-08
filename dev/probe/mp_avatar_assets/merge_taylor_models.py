"""Append Taylor geometry while retaining every native model and renderable index."""

import argparse
from pathlib import Path
import struct


MODEL_BIN = Path("RENDERABLE/MODELS_LEVEL.BIN")
MODEL_PAK = Path("RENDERABLE/LEVEL_MODELS.PAK")
RENDERABLES = Path("WORLD/REDS.BIN")
TAYLOR_MODEL = b"..\\CHARACTERS\\TAYLOR_GP\\model0.cs2"
METADATA_SIZE = 96
PAK_RECORD_SIZE = 48
RENDERABLE = struct.Struct("<IIBIIBiB")


def model_bin(data):
    magic, count, version, format_count = struct.unpack_from("<4sIII", data)
    if magic != b"XMDB" or version != 0x00130060:
        raise ValueError("Unsupported model metadata format")
    offset = 16
    for _ in range(format_count):
        while True:
            stream = struct.unpack_from("<I", data, offset)[0]
            offset += 24
            if stream == 0xFF:
                break
    size = struct.unpack_from("<I", data, offset)[0]
    strings = data[offset + 4:offset + 4 + size]
    metadata = offset + 4 + size
    records = [data[i:i + METADATA_SIZE] for i in
               range(metadata, metadata + count * METADATA_SIZE, METADATA_SIZE)]
    bones = data[metadata + count * METADATA_SIZE:]
    if struct.unpack_from("<I", bones)[0] != len(bones) - 4:
        raise ValueError("Unexpected trailing model metadata")
    return data[16:offset], format_count, strings, records, bones[4:]


def remap_model(index, indices):
    if index == -1:
        return index
    if index not in indices:
        raise ValueError(f"Imported model refers to an unstaged model record {index}")
    return indices[index]


def merge_model_bin(original, donor):
    old_formats, old_format_count, old_strings, old_records, old_bones = model_bin(original)
    formats, format_count, strings, records, bones = model_bin(donor)
    taylor_indices = []
    for index, record in enumerate(records):
        name = struct.unpack_from("<I", record)[0]
        if strings[name:strings.index(0, name)] == TAYLOR_MODEL:
            taylor_indices.append(index)
    if not taylor_indices:
        raise ValueError("Taylor geometry was not staged")
    indices = {index: len(old_records) + i for i, index in enumerate(taylor_indices)}
    imported = []
    for index in taylor_indices:
        record = bytearray(records[index])
        for offset in (0, 8):
            struct.pack_into("<I", record, offset, struct.unpack_from("<I", record, offset)[0] + len(old_strings))
        for offset in (48, 52):
            struct.pack_into("<i", record, offset, remap_model(struct.unpack_from("<i", record, offset)[0], indices))
        struct.pack_into("<I", record, 76, struct.unpack_from("<I", record, 76)[0] + len(old_bones))
        for offset in (80, 82, 84):
            value = struct.unpack_from("<H", record, offset)[0]
            if value != 0xFFFF:
                if value >= format_count:
                    raise ValueError("Invalid vertex format index")
                struct.pack_into("<H", record, offset, value + old_format_count)
        imported.append(record)
    header = struct.pack("<4sIII", b"XMDB", len(old_records) + len(imported), 0x00130060, old_format_count + format_count)
    output = b"".join((header, old_formats, formats, struct.pack("<I", len(old_strings) + len(strings)), old_strings, strings,
                       b"".join(old_records), b"".join(imported), struct.pack("<I", len(old_bones) + len(bones)), old_bones, bones))
    return output, indices


def merge_model_pak(original, donor, indices):
    def split(data):
        header = list(struct.unpack_from(">8i", data))
        if header[:3] != [0, 14, 19] or not 0 <= header[3] <= header[4]:
            raise ValueError("Unsupported model archive directory")
        offset = 32 + header[4] * PAK_RECORD_SIZE
        directory = [data[i:i + PAK_RECORD_SIZE] for i in range(32, offset, PAK_RECORD_SIZE)]
        return header, directory, data[offset:]

    header, existing, base_payload = split(original)
    donor_header, directory, payload = split(donor)
    index = struct.Struct(">i")
    added, added_payload = [], bytearray()
    copied_indices = set()
    for raw in directory[:donor_header[3]]:
        model = index.unpack_from(raw, 32)[0]
        if model not in indices:
            continue
        length = index.unpack_from(raw, 8)[0]
        offset = index.unpack_from(raw, 16)[0]
        component = bytearray(payload[offset:offset + length])
        start, count = struct.unpack_from(">2i", component)
        if start != model or 32 + count * 16 > len(component):
            raise ValueError("Invalid component header")
        index.pack_into(component, 0, remap_model(start, indices))
        for i in range(count):
            part = 24 + i * 16
            before, data_offset, data_length = struct.unpack_from(">3i", component, part)
            if not (32 + count * 16 <= data_offset <= data_offset + data_length <= len(component)):
                raise ValueError("Invalid component geometry offset")
            index.pack_into(component, part, remap_model(before, indices))
            copied_indices.add(before)
        entry = bytearray(raw)
        added_payload.extend(bytes((-(len(base_payload) + len(added_payload))) % 16))
        index.pack_into(entry, 16, len(base_payload) + len(added_payload))
        index.pack_into(entry, 32, indices[model])
        added.append(entry)
        added_payload.extend(component)
    if copied_indices != indices.keys() or not added:
        raise ValueError("An imported model is missing its geometry")
    live = header[3]
    empty = existing[live:]
    if not empty or any(index.unpack_from(entry, 32)[0] != -1 for entry in empty):
        raise ValueError("Unexpected original model archive capacity entries")
    header[3] += len(added)
    header[4] += len(indices)
    extra_empty = len(indices) - len(added)
    return b"".join((struct.pack(">8i", *header), b"".join(existing[:live]), b"".join(added), b"".join(empty),
                     empty[-1] * extra_empty, base_payload, added_payload))


def merge_renderables(original, donor, indices):
    old_count = struct.unpack_from("<I", original)[0]
    count = struct.unpack_from("<I", donor)[0]
    if len(original) != 4 + old_count * RENDERABLE.size or len(donor) != 4 + count * RENDERABLE.size or count <= old_count:
        raise ValueError("Unexpected renderable table layout")
    appended = bytearray(donor[len(original):])
    for pos in range(0, len(appended), RENDERABLE.size):
        location, model, _, _, _, _, lod, levels = RENDERABLE.unpack_from(appended, pos)
        if location != 0 or (levels and not old_count <= lod <= count - levels):
            raise ValueError("Unexpected imported renderable or LOD")
        struct.pack_into("<i", appended, pos + 4, remap_model(model, indices))
    return struct.pack("<I", count) + original[4:] + appended


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original_level", type=Path)
    parser.add_argument("staged_level", type=Path)
    parser.add_argument("output_directory", type=Path)
    args = parser.parse_args()
    original, staged, output = args.original_level, args.staged_level, args.output_directory
    result, indices = merge_model_bin((original / MODEL_BIN).read_bytes(), (staged / MODEL_BIN).read_bytes())
    mesh = merge_model_pak((original / MODEL_PAK).read_bytes(), (staged / MODEL_PAK).read_bytes(), indices)
    renderables = merge_renderables((original / RENDERABLES).read_bytes(), (staged / RENDERABLES).read_bytes(), indices)
    output.mkdir()
    for name, data in ((MODEL_BIN, result), (MODEL_PAK, mesh), (RENDERABLES, renderables)):
        path = output / name
        path.parent.mkdir(exist_ok=True)
        path.write_bytes(data)
    print(f"Preserved original model indices and appended {len(indices)} Taylor submeshes")


if __name__ == "__main__":
    main()
