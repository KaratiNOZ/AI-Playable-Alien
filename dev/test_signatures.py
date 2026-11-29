"""Offline verification: every generated signature resolves to its Steam VA, uniquely (T1)."""
import json
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'dev'))
from gen_signatures import PE, resolve_tiered

pe_cache = {}
rows = json.loads((root / 'data' / 'signatures.json').read_text(encoding='utf-8'))
assert len(rows) > 200, 'signature table too small'
bad = []
for r in rows:
    if r['exe'] not in pe_cache:
        pe_cache[r['exe']] = PE(r['exe'])
    pe = pe_cache[r['exe']]
    row = dict(r, bytes=bytes.fromhex(r['bytes']), mask=bytes.fromhex(r['mask']))
    got, tier = resolve_tiered(pe, row)
    if got != r['va'] or tier != 1:
        bad.append((r['name'], Path(r['exe']).name, hex(r['va']), got, tier))
if bad:
    for b in bad:
        print('FAIL', b)
    sys.exit(1)
kinds = {}
for r in rows:
    kinds[r['kind']] = kinds.get(r['kind'], 0) + 1
print(f'PASS: {len(rows)} signature variants resolve uniquely (T1) to their build VAs {kinds}')