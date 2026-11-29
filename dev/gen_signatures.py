"""Generate AOB signature table for runtime address resolution (dev/gen_signatures.py).

Collects every game address the mod uses (game.h va::), builds masked byte patterns from
the Steam AI.exe, then locates the same functions in alternative builds (--also) with the
tiered matcher and generates their own patterns. Emits data/signatures.inc + .json with
one variant per build; the runtime resolver tries variants in order.

Usage: python dev/gen_signatures.py [--also path/to/AI.exe ...]
Regenerate after a game update; rows that fail need manual pattern work (dev/ghidra).
"""
import argparse
import json
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

OFFSETS = {'CharLookTarget', 'CharLookValid', 'AnimFinalPoseOff', 'CharLocoOff', 'SecActOff'}
ANCHORS = {'PosDistRhsRet', 'SoundListenerRoomRet', 'SoundCameraSubmitRet', 'SightCandidateRet',
           'FhDeathParamsRet', 'LeapFrameRet',
           'RaJobCleared', 'RaItemTurn', 'RaItemIntro', 'RaItemStageA', 'RaItemStageB',
           'RaJobResolved', 'RaTaskEligibility', 'RaCooldownCheck'}


class PE:
    def __init__(self, path):
        self.path = str(path)
        self.b = Path(path).read_bytes()
        b = self.b
        pe = struct.unpack_from('<I', b, 0x3c)[0]
        self.base = struct.unpack_from('<I', b, pe + 24 + 28)[0]
        self.image_size = struct.unpack_from('<I', b, pe + 24 + 56)[0]
        self.stamp = struct.unpack_from('<I', b, pe + 8)[0]
        nsec = struct.unpack_from('<H', b, pe + 6)[0]
        secoff = pe + 24 + struct.unpack_from('<H', b, pe + 20)[0]
        self.sections = []
        for i in range(nsec):
            h = secoff + i * 40
            name = b[h:h + 8].rstrip(b'\0').decode('ascii', 'replace')
            vs, rva, rs, raw = (struct.unpack_from('<I', b, h + o)[0] for o in (8, 12, 16, 20))
            chars = struct.unpack_from('<I', b, h + 36)[0]
            self.sections.append({'name': name, 'vs': vs, 'rva': rva, 'rs': rs, 'raw': raw, 'chars': chars})
        self.text = next(s for s in self.sections if s['chars'] & 0x20)
        self.text_bytes = self.b[self.text['raw']:self.text['raw'] + self.text['rs']]

    def va2off(self, va):
        rva = va - self.base
        for s in self.sections:
            if s['rva'] <= rva < s['rva'] + max(s['vs'], s['rs']):
                if rva - s['rva'] >= s['rs']:
                    return None  # .bss tail: no file bytes
                return s['raw'] + rva - s['rva']
        return None

    def off2va(self, off):
        for s in self.sections:
            if s['raw'] <= off < s['raw'] + s['rs']:
                return self.base + s['rva'] + off - s['raw']
        return None

    def section_of(self, va):
        rva = va - self.base
        for s in self.sections:
            if s['rva'] <= rva < s['rva'] + s['vs']:
                return s['name']
        return None

    def u32(self, off):
        return struct.unpack_from('<I', self.b, off)[0]


def collect():
    entries = {}
    gh = (ROOT / 'game.h').read_text(encoding='utf-8')
    body = gh[gh.index('namespace va {'):gh.index('}  // namespace va')]
    for line in body.splitlines():
        if 'constexpr addr' not in line and 'inline addr' not in line:
            continue
        line = line.split('//')[0]
        for m in re.finditer(r'(\w+)\s*=\s*0x([0-9a-fA-F]+)', line):
            name, va = m.group(1), int(m.group(2), 16)
            if name in OFFSETS:
                continue
            entries.setdefault(name, va)
    byval = {}
    for name, va in entries.items():
        byval.setdefault(va, name)
    return byval


def mask_bytes(pe, bs, lite=False):
    mask = bytearray(b'\xff' * len(bs))
    lo, hi = pe.base, pe.base + pe.image_size
    i = 0
    while i < len(bs):
        if bs[i] in (0xE8, 0xE9) and i + 5 <= len(bs):
            mask[i + 1:i + 5] = b'\x00' * 4
            i += 5
            continue
        if bs[i] == 0x0F and i + 6 <= len(bs) and 0x80 <= bs[i + 1] <= 0x8F:
            mask[i + 2:i + 6] = b'\x00' * 4
            i += 6
            continue
        if not lite and i + 4 <= len(bs) and mask[i] == 0xFF:
            v = int.from_bytes(bs[i:i + 4], 'little')
            if lo <= v < hi:
                mask[i:i + 4] = b'\x00' * 4
                i += 4
                continue
        i += 1
    return bytes(mask)


def to_regex(pat, mask):
    parts = [re.escape(pat[i:i + 1]) if mask[i] else b'.' for i in range(len(pat))]
    return re.compile(b''.join(parts), re.DOTALL)


def find_all(pe, pat, mask, limit=3):
    return find_all_buf(pe.text_bytes, pat, mask, limit)


def find_all_buf(buf, pat, mask, limit=3):
    rx = to_regex(pat, mask)
    out = []
    for m in rx.finditer(buf):
        out.append(m.start())
        if len(out) >= limit:
            break
    return out


def gen_code(pe, va, anchor):
    off = pe.va2off(va)
    if off is None:
        return None
    tb = pe.text_bytes
    rel = off - pe.text['raw']
    for lite in (False, True):
        for lead in (0, 8, 16):
            for length in (24, 32, 40, 48, 56, 64):
                s = rel - lead
                if s < 0 or s + length > len(tb):
                    continue
                pat = tb[s:s + length]
                mask = mask_bytes(pe, pat, lite)
                if anchor:
                    mask = bytes([0xFF]) + mask[1:]
                hits = find_all(pe, pat, mask)
                if len(hits) == 1 and hits[0] == s:
                    return {'kind': 'anchor' if anchor else 'code', 'lead': lead, 'operandOff': 0,
                            'adjust': 0, 'bytes': pat, 'mask': mask}
    callers = []
    for m in re.finditer(b'\xE8', tb):
        p = m.start()
        if p + 5 > len(tb):
            break
        rel32 = struct.unpack_from('<i', tb, p + 1)[0]
        if pe.base + pe.text['rva'] + p + 5 + rel32 == va:
            callers.append(p)
    for p in callers[:8]:
        for extra in (8, 16, 24):
            if p + 5 + extra > len(tb):
                continue
            pat = tb[p:p + 5 + extra]
            mask = bytearray(mask_bytes(pe, pat))
            mask[1:5] = b'\x00' * 4
            mask = bytes(mask)
            hits = find_all(pe, pat, mask)
            if len(hits) == 1 and hits[0] == p:
                return {'kind': 'rel32', 'lead': 0, 'operandOff': 1, 'adjust': 0, 'bytes': pat, 'mask': mask}
    return None


def gen_data(pe, va, vtable):
    needle = struct.pack('<I', va)
    tb = pe.text_bytes
    for operand_masked in (True, False):
        for m in re.finditer(re.escape(needle), tb):
            hit = m.start()
            for lead in (6, 10, 14, 18):
                s = hit - lead
                if s < 0:
                    continue
                for tail in (8, 16, 24, 32):
                    length = lead + tail
                    if s + length > len(tb):
                        continue
                    pat = tb[s:s + length]
                    mask = bytearray(mask_bytes(pe, pat))
                    mask[lead:lead + 4] = b'\x00' * 4 if operand_masked else b'\xff' * 4
                    mask = bytes(mask)
                    hits = find_all(pe, pat, mask)
                    if len(hits) == 1 and hits[0] == s:
                        if vtable:
                            toff = pe.va2off(va)
                            ok = toff is not None and pe.section_of(va) in ('.rdata', '.data')
                            if ok:
                                ptrs = [pe.u32(toff + i * 4) for i in range(4)]
                                ok = all(pe.section_of(p) == '.text' for p in ptrs)
                            if not ok:
                                continue
                        return {'kind': 'vtable' if vtable else 'data', 'lead': 0, 'operandOff': lead,
                                'adjust': 0, 'bytes': pat, 'mask': mask}
    return None


def gen_data_near(pe, va):
    tb = pe.text_bytes
    cands = []
    for delta in range(-0x200, 0x201, 4):
        if delta == 0:
            continue
        anchor = va + delta
        n = tb.count(struct.pack('<I', anchor))
        if n:
            cands.append((n, anchor))
    cands.sort(reverse=True)
    for n, anchor in cands[:6]:
        r = gen_data(pe, anchor, False)
        if r:
            r['adjust'] = va - anchor
            return r
    return None


def extract(pe, row, pos):
    k = row['kind']
    if k in ('code', 'anchor'):
        return pe.off2va(pe.text['raw'] + pos + row['lead'])
    if k == 'rel32':
        call_va = pe.off2va(pe.text['raw'] + pos + row['lead'])
        rel32 = struct.unpack_from('<i', pe.text_bytes, pos + row['lead'] + row['operandOff'])[0]
        return call_va + 5 + rel32
    return struct.unpack_from('<I', pe.text_bytes, pos + row['operandOff'])[0] + row['adjust']


def prologue_ok(pe, va):
    off = pe.va2off(va)
    if off is None:
        return False
    p = pe.b[off:off + 8]
    if len(p) < 3:
        return False
    if p[0] == 0x55 and p[1] == 0x8B and p[2] == 0xEC:
        return True
    if p[0] in (0x83, 0x81) and p[1] == 0xEC:
        return True
    if p[0] == 0x56 and p[1] == 0x8B and p[2] == 0xF1:
        return True
    if p[0] == 0x8B and p[1] == 0xFF:
        return True
    if p[0] in (0xE9, 0x53, 0x56, 0x57, 0xB8, 0xB9):
        return True
    if p[0] == 0x6A and p[1] == 0xFF:
        return True
    return False


def sanity(pe, row, va, full=False):
    if not va or not (pe.base <= va < pe.base + pe.image_size):
        return False
    if row['kind'] == 'data':
        return True
    if row['kind'] == 'vtable':
        if pe.section_of(va) not in ('.rdata', '.data'):
            return False
        off = pe.va2off(va)
        if off is None:
            return False
        return all(pe.section_of(pe.u32(off + i * 4)) == '.text' for i in range(4))
    if row['kind'] == 'anchor':
        off = pe.va2off(va)
        return off is not None and pe.b[off] == row['bytes'][0]
    return prologue_ok(pe, va) if full else True


def relax_mask(pe, row):
    pat, mask = row['bytes'], bytearray(row['mask'])
    lo, hi = pe.base, pe.base + pe.image_size
    i = 0
    while i < len(pat):
        if pat[i] in (0xE8, 0xE9) and i + 5 <= len(pat):
            mask[i + 1:i + 5] = b'\x00' * 4
            i += 5
            continue
        if pat[i] == 0x0F and i + 6 <= len(pat) and 0x80 <= pat[i + 1] <= 0x8F:
            mask[i + 2:i + 6] = b'\x00' * 4
            i += 6
            continue
        if i + 4 <= len(pat) and mask[i]:
            v = int.from_bytes(pat[i:i + 4], 'little')
            if lo <= v < hi:
                mask[i:i + 4] = b'\x00' * 4
                i += 4
                continue
        i += 1
    if row['kind'] in ('data', 'vtable'):
        o = row['operandOff']
        mask[o:o + 4] = b'\x00' * 4
    return bytes(mask)


def resolve_tiered(pe, row):
    """Locate row's target in pe via T1/T2/T3; returns (va, tier) or (None, 0)."""
    if row.get('section') == '.rdata':
        span = rdata_span(pe)
        if not span:
            return None, 0
        buf = span[2]
    else:
        buf = pe.text_bytes
    hits = find_all_buf(buf, row['bytes'], row['mask'], limit=2)
    if len(hits) == 1:
        va = extract(pe, row, hits[0])
        if sanity(pe, row, va):
            return va, 1
    relaxed = relax_mask(pe, row)
    hits2 = find_all_buf(buf, row['bytes'], relaxed, limit=16)
    if len(hits2) == 1:
        va = extract(pe, row, hits2[0])
        if sanity(pe, row, va):
            return va, 2
    if len(hits2) > 1 and row['kind'] in ('data', 'vtable'):
        good = [extract(pe, row, h) for h in hits2]
        good = [v for v in good if sanity(pe, row, v)]
        if len(good) == 1:
            return good[0], 2
    if not hits and not hits2 and row.get('section') != '.rdata':
        # fuzzy: score windows at first-fixed-byte candidates
        pat, mask = row['bytes'], row['mask']
        ff = next((i for i in range(len(mask)) if mask[i]), None)
        if ff is None:
            return None, 0
        budget = max(2, len(pat) // 16)
        best = (-10**6, None, 10**6)
        second = (-10**6, 10**6)
        tb = pe.text_bytes
        i = 0
        while i + len(pat) <= len(tb):
            h = tb.find(pat[ff:ff + 1], i, len(tb) - (len(pat) - ff) + 1)
            if h < 0:
                break
            pos = h - ff
            score = mm = 0
            for j in range(len(pat)):
                if mask[j]:
                    if tb[pos + j] == pat[j]:
                        score += 1
                    else:
                        mm += 1
                        score -= 3
            if score > best[0]:
                second = (best[0], best[2])
                best = (score, pos, mm)
            elif score > second[0]:
                second = (score, mm)
            i = h + 1
        if best[1] is not None and best[2] <= budget and (second[1] > budget or best[0] - second[0] >= 6):
            va = extract(pe, row, best[1])
            if sanity(pe, row, va, full=True):
                return va, 3
    return None, 0


def cstr(bs):
    return '"' + ''.join('\\x%02x' % b for b in bs) + '"'


# ---- восстановление адресов альт-сборок через уже резолвнутые функции ----
# vtable по известному слоту члена (слоты из DEVELOPERS.md)
RECOVER_VT_SLOT = {'VT_GATE': (248, 'GateTest'), 'VT_LOOK_AT': (3, 'LookSyncFromChar'),
                   'VT_MELEE': (13, 'MeleeStart'), 'VT_HUG_LEAP': (8, 'HugLeapUpdate')}
# vtable по паре членов рядом (ActionMoveInDirection) или по единственному члену (iface спавна)
RECOVER_VT_RUN = {'VT_MOVE': ('MoveStart', 'MoveShutdown'), 'VT_ENT_IFACE': ('SpawnImpl', None)}
# data-глобал по пересечению ссылок в коде резолвнутых функций
RECOVER_DATA = {'OverlayMgrPtr': ('FindOverlay', 'OverlayInvoke'),
                'EntityManagerPtr': ('FindEntity', 'GetEntityHandle'),
                'TaskRegistry': ('RegisterTask', None)}


def rdata_span(pe):
    s = next((s for s in pe.sections if s['name'] == '.rdata'), None)
    if not s:
        return None
    return pe.base + s['rva'], s['vs'], pe.b[s['raw']:s['raw'] + s['rs']], s['raw']


def is_text(pe, va):
    return pe.section_of(va) == '.text'


def run_start(pe, rd_va, rd_n, rd_bytes, rd_raw, hit_off):
    off = hit_off
    while off >= 4:
        prev = struct.unpack_from('<I', rd_bytes, off - 4)[0]
        if not is_text(pe, prev):
            break
        off -= 4
    return rd_va + off


def gen_vtable_member(pe, member_va, adjust):
    """Pattern around a member-function pointer inside .rdata; result = operand + adjust (vtable base)."""
    span = rdata_span(pe)
    if not span:
        return None
    rd_va, rd_n, rd_bytes, rd_raw = span
    needle = struct.pack('<I', member_va)
    for m in re.finditer(re.escape(needle), rd_bytes):
        hit = m.start()
        for lead in (8, 16, 24):
            s = hit - lead
            if s < 0:
                continue
            for tail in (8, 16, 24):
                length = lead + tail
                if s + length > len(rd_bytes):
                    continue
                pat = rd_bytes[s:s + length]
                mask = bytearray(b'\x00' * length)
                mask[lead:lead + 4] = b'\xff' * 4  # только указатель на член фиксирован
                mask = bytes(mask)
                rx = to_regex(pat, mask)
                hits = [mm.start() for mm in rx.finditer(rd_bytes)]
                if len(hits) == 1 and hits[0] == s:
                    return {'kind': 'vtable', 'lead': 0, 'operandOff': lead, 'adjust': adjust,
                            'bytes': pat, 'mask': mask, 'section': '.rdata'}
    return None


def recover_alt(ape, rows):
    have = {r['name']: r['va'] for r in rows if r['exe'] == ape.path}
    steam = {r['name']: r for r in rows if r['exe'] != ape.path}
    span = rdata_span(ape)
    added = []

    def add(name, va, vtable, anchor=None):
        if name in have or not va:
            return
        if ape.section_of(va) is None:
            return
        r = gen_data(ape, va, vtable)
        if r is None and vtable and anchor:
            r = gen_vtable_member(ape, anchor[0], anchor[1])
        if r is None and not vtable:
            r = gen_data_near(ape, va)
        if r is None:
            return
        r.update({'name': name, 'va': va, 'exe': ape.path})
        rows.append(r)
        have[name] = va
        added.append(name)

    if span:
        rd_va, rd_n, rd_bytes, rd_raw = span
        for name, (slot, member) in RECOVER_VT_SLOT.items():
            mva = have.get(member)
            if not mva or name in have:
                continue
            needle = struct.pack('<I', mva)
            cands = set()
            for m in re.finditer(re.escape(needle), rd_bytes):
                base_off = m.start() - slot * 4
                if base_off < 0 or base_off + 16 > len(rd_bytes):
                    continue
                if all(is_text(ape, struct.unpack_from('<I', rd_bytes, base_off + i * 4)[0]) for i in range(4)):
                    cands.add(rd_va + base_off)
            if len(cands) == 1:
                base = cands.pop()
                add(name, base, True, anchor=(mva, -slot * 4))
        for name, (m1, m2) in RECOVER_VT_RUN.items():
            v1 = have.get(m1)
            if not v1 or name in have:
                continue
            v2 = have.get(m2) if m2 else None
            cands = set()
            for m in re.finditer(re.escape(struct.pack('<I', v1)), rd_bytes):
                base = run_start(ape, rd_va, rd_n, rd_bytes, rd_raw, m.start())
                base_off = base - rd_va
                if base_off < 0 or base_off + 16 > len(rd_bytes):
                    continue
                if not all(is_text(ape, struct.unpack_from('<I', rd_bytes, base_off + i * 4)[0]) for i in range(4)):
                    continue
                if v2:
                    window = rd_bytes[base_off:base_off + 0x400]
                    if struct.pack('<I', v2) not in window:
                        continue
                cands.add(base)
            if len(cands) == 1:
                base = cands.pop()
                add(name, base, True, anchor=(v1, base - v1))

    def data_refs(fnva):
        off = ape.va2off(fnva)
        if off is None:
            return set()
        body = ape.b[off:off + 0x300]
        out = set()
        for i in range(0, len(body) - 3):
            v = struct.unpack_from('<I', body, i)[0]
            if ape.section_of(v) == '.data':
                out.add(v)
        return out

    for name, (f1, f2) in RECOVER_DATA.items():
        v1 = have.get(f1)
        if not v1 or name in have:
            continue
        refs = data_refs(v1)
        if f2:
            v2 = have.get(f2)
            if not v2:
                continue
            refs &= data_refs(v2)
        if len(refs) == 1:
            add(name, refs.pop(), False)
    return added


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', default=str(ROOT / 'build-ghidra' / 'AI.exe'))
    ap.add_argument('--also', nargs='*', default=[])
    args = ap.parse_args()
    pe = PE(args.exe)
    byval = collect()
    rows, failed = [], []
    for va, name in sorted(byval.items(), key=lambda kv: kv[1]):
        sec = pe.section_of(va)
        if sec is None:
            failed.append((name, va, 'outside image'))
            continue
        vtable = name.startswith('VT_') or name.endswith('Vt')
        if sec == '.text':
            r = gen_code(pe, va, name in ANCHORS)
        else:
            r = gen_data(pe, va, vtable)
            if r is None and not vtable:
                r = gen_data_near(pe, va)
        if r is None:
            failed.append((name, va, 'no unique pattern'))
            continue
        r.update({'name': name, 'va': va, 'exe': pe.path})
        rows.append(r)
    # alternative builds: locate via Steam patterns, generate native patterns
    alt_stats = {}
    for alt_path in args.also:
        ape = PE(alt_path)
        found = 0
        for r in list(rows):
            if r['exe'] != pe.path:
                continue
            ava, tier = resolve_tiered(ape, r)
            if not ava:
                continue
            sec = ape.section_of(ava)
            vtable = r['kind'] == 'vtable'
            if sec == '.text':
                nr = gen_code(ape, ava, r['kind'] == 'anchor')
            else:
                nr = gen_data(ape, ava, vtable)
                if nr is None and not vtable:
                    nr = gen_data_near(ape, ava)
            if nr is None:
                continue
            nr.update({'name': r['name'], 'va': ava, 'exe': ape.path})
            rows.append(nr)
            found += 1
        recovered = recover_alt(ape, rows)
        alt_stats[alt_path] = (found, recovered)
    # self-verify every variant against its own exe
    pes = {pe.path: pe}
    for r in rows:
        if r['exe'] not in pes:
            pes[r['exe']] = PE(r['exe'])
    bad = []
    for r in rows:
        got, tier = resolve_tiered(pes[r['exe']], r)
        if got != r['va'] or tier != 1:
            bad.append((r['name'], r['exe'], r['va'], got, tier))
    if bad or failed:
        for n, v, why in failed:
            print(f'FAIL {n} {v:08X}: {why}')
        for n, e, v, g, t in bad:
            print(f'VERIFY {n} {Path(e).name} {v:08X} -> {g} tier={t}')
        sys.exit('generation incomplete — fix patterns before shipping')
    rows.sort(key=lambda r: (r['name'], r['exe'] != pe.path, r['exe']))
    inc = ['// generated by dev/gen_signatures.py — do not edit; regenerate after game updates',
           '// SIG(id, slot, kind, lead, operandOff, adjust, scanRdata, steamVA, bytes, mask); variants grouped by id']
    kinds = {'code': 'kCode', 'anchor': 'kAnchor', 'data': 'kDataImm', 'vtable': 'kVtable', 'rel32': 'kRel32'}
    for r in rows:
        inc.append(f'SIG("{r["name"]}", &va::{r["name"]}, {kinds[r["kind"]]}, {r["lead"]}, {r["operandOff"]}, '
                   f'{r["adjust"]}, {1 if r.get("section") == ".rdata" else 0}, 0x{r["va"]:08X}, {cstr(r["bytes"])}, {cstr(r["mask"])})')
    (ROOT / 'data' / 'signatures.inc').write_text('\n'.join(inc) + '\n', encoding='utf-8')
    js = [{'name': r['name'], 'va': r['va'], 'kind': r['kind'], 'lead': r['lead'],
           'operandOff': r['operandOff'], 'adjust': r['adjust'], 'exe': r['exe'],
           'section': r.get('section', '.text'),
           'bytes': r['bytes'].hex(), 'mask': r['mask'].hex()} for r in rows]
    (ROOT / 'data' / 'signatures.json').write_text(json.dumps(js, indent=1), encoding='utf-8')
    kc = {}
    for r in rows:
        if r['exe'] == pe.path:
            kc[r['kind']] = kc.get(r['kind'], 0) + 1
    print(f'OK: steam {len(byval) - len(failed)} rows {kc}; alt variants {alt_stats}; self-verify passed')


if __name__ == '__main__':
    main()