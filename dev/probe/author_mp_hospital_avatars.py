"""Stage four independent human Character entities in SCI_HospitalLower."""

import argparse
import struct
from pathlib import Path

from append_table_job import read_rows, read_words
from sg import sg


ROOT = 0x49208C39
ROOT_INSTANCE = 0x4AF05BFE  # GetEntityHandle on the loaded Steam map
TEMPLATE_COMPOSITE, TEMPLATE_ENTITY = 0x7FDBA117, 0xB360341C
CHARACTER = sg('Character')
AVATAR_IDS = tuple(sg(f'PlayableAlienMpAvatar{i + 1}') for i in range(4))
PLACEMENT_IDS = tuple(sg(f'PlayableAlienMpAvatarPlacement{i + 1}') for i in range(4))
INPUTS = (('playable_alien_mp_spawn', 'spawn'), ('playable_alien_mp_despawn', 'despawn'))
ACCESSORY_TEMPLATES = (0x55A1CD59, 0x8CDA05ED, 0x30510019, 0x2D8B89D2)
ACCESSORY_RECORD_SIZE = 608


def avatar_instance(slot, nested):
    if not nested:
        return ROOT_INSTANCE
    mask = (1 << 64) - 1
    mixed = ROOT_INSTANCE | (PLACEMENT_IDS[slot] << 32)
    mixed = (~mixed + mixed * 262144) & mask
    mixed = ((mixed ^ (mixed >> 31)) * 21) & mask
    mixed = ((mixed ^ (mixed >> 11)) * 65) & mask
    return ((mixed >> 22) ^ mixed) & 0xFFFFFFFF


def stage(source, named=False, nested=False):
    if len(source) % 4:
        raise ValueError('Unaligned COMMANDS.PAK')
    data = bytearray(source)

    def append(payload):
        offset = len(data) // 4
        data.extend(payload)
        data.extend(b'\0' * (-len(data) % 4))
        return offset

    def words(values):
        return append(struct.pack(f'<{len(values)}I', *values))

    def set_rows(header, index, rows):
        header[index:index + 2] = words([value for row in rows for value in row]), len(rows)

    root_id, _, _, param_index, param_count, comp_index, comp_count = read_words(data, 0, 7)
    if root_id != ROOT:
        raise ValueError('Expected SCI_HospitalLower')
    parameters = read_words(data, param_index, param_count)
    composites = read_words(data, comp_index, comp_count)
    indices = {read_words(data, offset + 4, 1)[0]: i for i, offset in enumerate(composites)}
    root = read_words(data, composites[indices[ROOT]], 29)
    template = read_words(data, composites[indices[TEMPLATE_COMPOSITE]], 29)
    if (TEMPLATE_ENTITY, CHARACTER) not in read_rows(data, template, 17, 2):
        raise ValueError('The source Character node differs')

    _, offset, count = next(row for row in read_rows(data, template, 7, 3) if row[0] == TEMPLATE_ENTITY)
    template_params = dict(read_rows(data, [offset, count], 0, 2))
    activate = template_params[sg('activate_on_reset')] * 4
    if (any(read_words(data, template_params[sg(key)], 2)[1] != 0 for key in ('is_player', 'spawn_on_reset'))
            or data[activate + 12:activate + 18] != b'false\0'):
        raise ValueError('The source must be an unspawned NPC with activation disabled')

    functions = read_rows(data, root, 17, 2)
    if set(AVATAR_IDS + PLACEMENT_IDS) & {entity for entity, _ in functions} or root[28] != len(functions):
        raise ValueError('Avatar IDs already in use or unexpected root layout')
    groups = read_rows(data, root, 7, 3)
    links = read_rows(data, root, 5, 3)
    name_type = read_words(data, template_params[sg('display_model')], 1)[0]
    profile_key = sg('custom_character_type')
    if named:
        param_type, enum_type, value = read_words(data, template_params[profile_key], 3)
        if (param_type, enum_type, value) != (0x8C62A7BF, 0xFCD471DA, 1):
            raise ValueError('Unexpected custom character type format')
        profile_offset = words((param_type, enum_type, 2))  # CUSTOM_CHARACTER_TYPE.NAMED
        parameters.append(profile_offset)
        template_params[profile_key] = profile_offset
    for slot, entity in enumerate(AVATAR_IDS, 1):
        name = f'PLAYABLE_ALIEN_MP_HUMAN_{slot}'
        offset = len(data) // 4
        parameters.append(append(struct.pack('<III', name_type, 0x80000000 | (offset + 2), sg(name))
                                 + name.encode('ascii') + b'\0'))
        params = {**template_params, sg('name'): offset}
        param_group = (entity, words([word for row in sorted(params.items()) for word in row]), len(params))
        # Only these two self-links. The Worker template's plot and AI links stay on the original node.
        connectors = [(sg(f'{source_pin}_{slot}'), sg(source_pin), sg(target_pin), entity)
                      for source_pin, target_pin in INPUTS]
        link_group = (entity, words([word for row in sorted(connectors, key=lambda row: row[1]) for word in row]),
                      len(connectors))
        if not nested:
            groups.append(param_group)
            links.append(link_group)
            functions.append((entity, CHARACTER))
            continue

        # A regular composite instance follows the same parameter lookup path as NPC_Logic.
        composite_name = f'PLAYABLE_ALIEN\\MULTIPLAYER\\HUMAN_{slot}'
        composite_id = sg(composite_name)
        if composite_id in indices:
            raise ValueError('Avatar composite ID already present')
        name_offset = append(struct.pack('<I', composite_id) + composite_name.encode('ascii') + b'\0')
        child = [0] * 29
        child[1], child[4] = 0x80000000 | name_offset, composite_id
        child[2], child[3] = words((composite_id, 0)), 2
        set_rows(child, 5, [link_group])
        set_rows(child, 7, [param_group])
        set_rows(child, 17, [(entity, CHARACTER)])
        composites.append(words(child))
        functions.append((PLACEMENT_IDS[slot - 1], composite_id))

    set_rows(root, 5, sorted(links))
    set_rows(root, 7, sorted(groups))
    set_rows(root, 17, functions)
    # The final header pair covers composite instances. Direct native
    # functions stay outside it, while nested avatar placements extend it.
    if nested:
        root[28] = len(functions)
    composites[indices[ROOT]] = words(root)
    if nested:
        composites.sort(key=lambda offset: read_words(data, offset + 4, 1)[0])
    param_table, comp_table = words(parameters), words(composites)
    struct.pack_into('<4I', data, 12, param_table, len(parameters), comp_table, len(composites))
    return data


def stage_accessories(source, nested=False):
    version, count = struct.unpack_from('<2I', source)
    if version != 20 or len(source) != 8 + count * ACCESSORY_RECORD_SIZE:
        raise ValueError('Unexpected CHARACTERACCESSORYSETS.BIN layout')
    records = [source[offset:offset + ACCESSORY_RECORD_SIZE]
               for offset in range(8, len(source), ACCESSORY_RECORD_SIZE)]
    by_key = {struct.unpack_from('<2I', record): record for record in records}
    for slot, (entity, instance) in enumerate(zip(AVATAR_IDS, ACCESSORY_TEMPLATES)):
        target_instance = avatar_instance(slot, nested)
        if (entity, target_instance) in by_key:
            raise ValueError('Avatar accessory already present')
        record = by_key[(TEMPLATE_ENTITY, instance)]
        records.append(struct.pack('<2I', entity, target_instance) + record[8:])
    return struct.pack('<2I', version, len(records)) + b''.join(records)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--accessory-source', type=Path)
    parser.add_argument('--accessory-output', type=Path)
    parser.add_argument('--nested', action='store_true')
    args = parser.parse_args()
    if args.source.resolve() == args.output.resolve() or args.output.exists():
        parser.error('Write the staged package to a new path')
    if bool(args.accessory_source) != bool(args.accessory_output):
        parser.error('Pass both accessory paths for named human avatars')
    if args.accessory_output and (args.accessory_output.exists() or args.accessory_output.resolve() == args.output.resolve()):
        parser.error('Write the staged accessory file to a separate new path')
    commands = stage(args.source.read_bytes(), named=bool(args.accessory_source), nested=args.nested)
    accessories = stage_accessories(args.accessory_source.read_bytes(), nested=args.nested) if args.accessory_source else None
    args.output.write_bytes(commands)
    if accessories is not None:
        args.accessory_output.write_bytes(accessories)
    print('Staged human avatar IDs:', ' '.join(f'{entity:08X}' for entity in AVATAR_IDS))
