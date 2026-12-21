"""python3 tools/test/test_manifest_size.py [mod.json]: the manifest fits the goggles.

tinkerglass refuses a mod.json larger than limits.mod_manifest_max (12288 bytes) as compact JSON:
host/core/src/mod/manifest.ts measures new TextEncoder().encode(JSON.stringify(manifest)).length, every
field counted (help texts, capabilities, build ...), as the install keeps it in manifests/<id>.json.
It also allows at most 32 settings (limits.settings_fields), 6 of them strings, labels and enum
options of 1 to 60 characters without tab, CR, LF, | or NUL. Long help belongs in docs/SETTINGS.md.
"""
import json
import os
import re
import sys

LIMIT = 12288          # contract/device.json limits.mod_manifest_max
RESERVE = 11500        # warn above this: later fields of ours or of tinkerglass need room
FIELDS, STRINGS = 32, 6

path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'mod.json')
m = json.load(open(path, encoding='utf-8'))
# as JavaScript's JSON.stringify writes it: no spaces, UTF-8, non-ASCII as is
size = len(json.dumps(m, separators=(',', ':'), ensure_ascii=False).encode('utf-8'))
errors = []
if size > LIMIT:
    errors.append(f'{size} bytes as compact JSON, more than the {LIMIT} the goggles keep')
cfg = m.get('config', {})
if len(cfg) > FIELDS:
    errors.append(f'{len(cfg)} settings, at most {FIELDS}')
if sum(f['type'] == 'string' for f in cfg.values()) > STRINGS:
    errors.append(f'more than {STRINGS} string settings')
text = re.compile(r'^[^\t\r\n|\0]{1,60}$')
for k, f in cfg.items():
    if not text.match(f['label']):
        errors.append(f'{k}: bad label')
    for o in f.get('options', []):
        if not text.match(o) or o != o.strip():
            errors.append(f'{k}: bad option {o!r}')
for e in errors:
    print('FAIL', e)
if errors:
    sys.exit(1)
part = {k: len(json.dumps(v, separators=(',', ':'), ensure_ascii=False).encode('utf-8')) for k, v in m.items()}
big = ', '.join(f'{k} {n}' for k, n in sorted(part.items(), key=lambda x: -x[1])[:4])
print(f'ok: {size} of {LIMIT} bytes ({big}), {len(cfg)} settings' + ('' if size <= RESERVE else f'; WARNING: over {RESERVE}, little room left'))
