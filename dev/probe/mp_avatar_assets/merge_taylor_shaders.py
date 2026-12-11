"""Extend the Nest shader archives without rewriting the existing shader metadata."""

import argparse
from pathlib import Path
import struct


FILES = ("LEVEL_SHADERS_DX11.PAK", "LEVEL_SHADERS_DX11_IDX_REMAP.PAK", "LEVEL_SHADERS_DX11_BIN.PAK")


def read_pak(path):
    data = path.read_bytes()
    header = list(struct.unpack_from("<8I", data))
    count = header[3]
    if header[:3] != [0, 14, 3] or header[4] != count:
        raise ValueError(f"Unexpected shader PAK layout: {path}")
    base = 32 + count * 48
    result = []
    for i in range(count):
        record = data[32 + i * 48:32 + (i + 1) * 48]
        size, aligned, offset = struct.unpack_from("<3I", record, 8)
        if size > aligned or offset + aligned + base > len(data):
            raise ValueError("Invalid shader archive offset")
        if struct.unpack_from("<I", record, 32)[0] != i:
            raise ValueError("Shader archive entries are out of sequence")
        result.append((record, data[base + offset:base + offset + size]))
    return header, result


def write_pak(path, header, entries):
    header = header.copy()
    header[3] = header[4] = len(entries)
    records, payload = [], bytearray()
    for index, (original, data) in enumerate(entries):
        record = bytearray(original)
        aligned = (len(data) + 15) & ~15
        struct.pack_into("<3I", record, 8, len(data), aligned, len(payload))
        struct.pack_into("<I", record, 32, index)
        records.append(record)
        payload.extend(data)
        payload.extend(bytes(aligned - len(data)))
    path.write_bytes(struct.pack("<8I", *header) + b"".join(records) + payload)


def stages(entries):
    count = struct.unpack("<6I", entries[0][1])
    if sum(count) + 1 != len(entries):
        raise ValueError("Shader bytecode counts do not match the archive")
    offset = 1
    for amount in count:
        yield entries[offset:offset + amount]
        offset += amount


def merge(original, staged, output):
    (meta_header, base_meta), (remap_header, base_remap), (code_header, base_code) = [
        read_pak(original / file) for file in FILES
    ]
    (_, meta), (_, remap), (_, code) = [read_pak(staged / file) for file in FILES]
    if len(meta) <= len(base_meta) or len(base_remap) != len(base_meta) or len(remap) != len(meta):
        raise ValueError("Unexpected shader metadata and remap counts")
    if any(original_record[20:32] != staged_record[20:32]
           for (original_record, _), (staged_record, _) in zip(base_meta, meta)):
        raise ValueError("Original shader slot identifiers differ")
    stage_outputs = list(stages(base_code))
    stage_inputs = list(stages(code))
    bytecode_indices = [{data: i for i, (_, data) in enumerate(entries)} for entries in stage_outputs]
    stable_meta = list(base_meta)
    for record, payload in meta[len(base_meta):]:
        payload = bytearray(payload)
        for stage, old_index in enumerate(struct.unpack_from("<6i", payload, len(payload) - 24)):
            if old_index == -1:
                continue
            if old_index < 0 or old_index >= len(stage_inputs[stage]):
                raise ValueError("Imported shader refers to missing bytecode")
            bytecode = stage_inputs[stage][old_index]
            stage_map = bytecode_indices[stage]
            if bytecode[1] not in stage_map:
                stage_map[bytecode[1]] = len(stage_outputs[stage])
                stage_outputs[stage].append(bytecode)
            struct.pack_into("<i", payload, len(payload) - 24 + stage * 4, stage_map[bytecode[1]])
        stable_meta.append((record, payload))
    stable_remap = base_remap + remap[len(base_remap):]
    for (_, payload), index in zip(stable_remap[len(base_remap):], range(len(base_remap), len(stable_remap))):
        if struct.unpack("<I", payload)[0] != index:
            raise ValueError("Unexpected imported shader remap")
    stable_code = [(base_code[0][0], struct.pack("<6I", *(len(entries) for entries in stage_outputs)))]
    stable_code.extend(entry for entries in stage_outputs for entry in entries)
    for path, header, entries in zip(FILES, (meta_header, remap_header, code_header), (stable_meta, stable_remap, stable_code)):
        write_pak(output / path, header, entries)
    print(f"Preserved {len(base_meta)} original shader slots and added {len(meta) - len(base_meta)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original_level", type=Path)
    parser.add_argument("staged_level", type=Path)
    parser.add_argument("output_directory", type=Path)
    args = parser.parse_args()
    args.output_directory.mkdir()
    merge(args.original_level / "RENDERABLE", args.staged_level / "RENDERABLE", args.output_directory)
