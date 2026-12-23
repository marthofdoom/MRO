#!/usr/bin/env python3
"""Prove every row of native/VerifiedSites.h against the real executables.

For each of the four supported builds (1.5.97.0, 1.6.1170.0, 1.6.1179.0 GOG,
1.7.104.0) this checks:
  - a non-zero id resolves to the row's RVA (Address Library; on 1.7.104 the id
    table of our CommonLib fork, which is what the DLL has built in)
  - id 0 is used only where that library or table really has no id
  - the row's RVA is the start of a function
  - the site row's bytes match and end on the E8 of the hooked call
  - that call reaches the callee row's RVA
  - every build has the same six rows, 24 in all
  - the header has no #if, #ifdef or #ifndef, so what is parsed is what is built

The rows are parsed out of the header, so no address is repeated here.
Exits 0 only if all of it holds. Needs the local executables, so it is a
developer check, not a CI one.

Usage: tools/verify_sites.py [path/to/VerifiedSites.h]
"""
import glob, re, struct, subprocess, sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

P = '/mnt/gaming/modlists/Projects'
sys.path.insert(0, P + '/Linux-Native-Tools/tools/steamstub-rtti')
import addrlib, img

LIB = '/mnt/gaming/modlists/LoreRim/mods/Address Library for SKSE Plugins/SKSE/Plugins/'
BIN = P + '/marth-follower-overhaul/binaries/'
FORK = P + '/_commonlib/mit-3.7-fork'
# The fork commit the DLL is built from: the REF in the commonlibsse-ng port at the registry
# baseline in native/vcpkg-configuration.json. Update it whenever that baseline changes.
FORK_COMMIT = '90bc1c4d61c177033c95943eaa1e2fe24d6c4c1f'
FORK_TABLE = FORK_COMMIT + ':data/mit-idtable-v1-1-7-104-0.bin'

# Table name in the header -> (executable, Address Library file or None for the fork's table).
BUILDS = {
    '1_5_97': (BIN + '1.5.97/SkyrimSE.unpacked.exe', 'version-1-5-97-0.bin'),
    '1_6_1170': (BIN + '1.6.1170/SkyrimSE.unpacked.exe', 'versionlib-1-6-1170-0.bin'),
    '1_6_1179': (BIN + 'gog/*/SkyrimSE*.exe', 'versionlib-1-6-1179-0.bin'),
    '1_7_104': (BIN + '1.7.104/SkyrimSE.exe', None),
}
HOOKS = ('WeaponHit', 'MagicApply', 'SkillXP')
LABELS = [h + s for h in HOOKS for s in ('.site', '.callee')]


def parse_header(path):
    # As the compiler does: join continued lines, then drop comments (but not inside strings).
    text = Path(path).read_text(encoding='utf-8').replace('\\\n', '')
    text = re.sub(r'("(?:\\.|[^"\\\n])*")|//[^\n]*|/\*.*?\*/', lambda m: m.group(1) or ' ', text, flags=re.S)
    conditional = re.search(r'^\s*#\s*(?:if|ifdef|ifndef)\b.*', text, re.M)
    if conditional:
        raise SystemExit(f'FAIL: the header must not have conditional code: {conditional.group().strip()!r}')
    num = r'(0[xX][0-9A-Fa-f]+|\d+)'
    row_re = re.compile(r'\{\s*' + r'\s*,\s*'.join([num] * 4) + r'\s*,\s*\{([^{}]*)\}\s*,\s*"([^"]*)"\s*\}')
    arrays = {}
    for name, body in re.findall(r'Row\s+kRows_(\w+)\[\]\s*=\s*\{(.*?)\n\};', text, re.S):
        rows = [dict(id=int(i, 0), rva=int(r, 0), off=int(o, 0), len=int(n, 0), label=label,
                     bytes=bytes(int(x, 0) for x in b.split(',') if x.strip()))
                for i, r, o, n, b, label in row_re.findall(body)]
        left = row_re.sub('', body).replace(',', '').strip()
        if left:
            raise SystemExit(f'FAIL: kRows_{name}: cannot parse {left[:80]!r}')
        if name in arrays:
            raise SystemExit(f'FAIL: kRows_{name} appears twice')
        arrays[name] = rows
    body = re.search(r'Table\s+kTables\[\]\s*=\s*\{(.*?)\n\};', text, re.S)
    if not body:
        raise SystemExit('FAIL: no kTables[] in the header')
    tables = re.findall(r'\{\s*SKSE::RUNTIME_SSE_(\w+)\s*,\s*kRows_(\w+)\s*,\s*std::size\(kRows_(\w+)\)\s*\}',
                        body.group(1))
    return arrays, tables


def fork_table():
    """Read the fork's 1.7.104 table (docs/MIT-ID-TABLE-FORMAT.md): id -> rva, and its PE identity."""
    d = subprocess.run(['git', '-C', FORK, 'show', FORK_TABLE], check=True, capture_output=True).stdout
    magic, major, _, hsize = struct.unpack_from('<8sHHI', d, 0)
    game = struct.unpack_from('<4H', d, 16)
    stamp, image, count, rsize, flags, revision = struct.unpack_from('<6I', d, 24)
    if magic != b'MITIDTAB' or major != 1 or flags or game != (1, 7, 104, 0) or len(d) != hsize + rsize * count + 8:
        raise SystemExit('FAIL: the fork id table header is not a valid 1.7.104.0 format 1 table')
    h = 0xCBF29CE484222325
    for b in d[:-8]:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    if h != struct.unpack_from('<Q', d, len(d) - 8)[0]:
        raise SystemExit('FAIL: the fork id table checksum is wrong')
    ids = dict(struct.unpack_from('<QQ', d, hsize + rsize * i) for i in range(count))
    return {i: r for i, r in ids.items() if r}, (stamp, image), revision  # rva 0 = known not to exist


def pe_identity(im):
    pe = struct.unpack_from('<I', im.d, 0x3C)[0]
    return struct.unpack_from('<I', im.d, pe + 8)[0], struct.unpack_from('<I', im.d, pe + 24 + 56)[0]


def function_starts(im):
    for name, va, vs, ro, rs in im.secs:
        if name == '.pdata':
            size = min(vs, rs) // 12 * 12
            return {begin for begin, _, _ in struct.iter_unpack('<III', im.d[ro:ro + size])}
    raise SystemExit('FAIL: executable has no .pdata')


def check_build(name, rows, ae_ids):
    """Return a list of (label, [problems]) for one build, and a description of its id source."""
    pattern, lib = BUILDS[name]
    found = glob.glob(pattern)
    if len(found) != 1:
        raise SystemExit(f'FAIL: {name}: expected one executable at {pattern}, found {len(found)}')
    im = img.Img(found[0])
    if lib:
        db = addrlib.DB(LIB + lib)
        ids, source = db.map, lib
        if '_'.join(map(str, db.version)) != name + '_0':
            raise SystemExit(f'FAIL: {lib} is for game {db.version}, not {name}')
    else:
        ids, identity, revision = fork_table()
        source = f'fork id table revision {revision}'
        if pe_identity(im) != identity:
            raise SystemExit(f'FAIL: {found[0]} is not the executable the fork id table binds to')
    by_rva = {}
    for i, r in ids.items():
        by_rva.setdefault(r, []).append(i)
    starts = function_starts(im)
    by_label = {r['label']: r for r in rows}

    results = []
    for row in rows:
        bad = []
        if row['id']:
            got = ids.get(row['id'])
            if got != row['rva']:
                bad.append(f"id {row['id']} is {'missing' if got is None else hex(got)}, row says {row['rva']:#x}")
        else:
            if row['rva'] in by_rva:
                bad.append(f"id is 0 but {source} has id {by_rva[row['rva']]} at {row['rva']:#x}")
            # 1.6.x and 1.7.x share one id column, so the id 0 stands for is known.
            known = ae_ids.get(row['label'])
            if name != '1_5_97' and known in ids:
                bad.append(f'id is 0 but {source} has id {known}')
        if row['rva'] not in starts:
            bad.append(f"{row['rva']:#x} is not a function start")
        if row['label'].endswith('.callee'):
            if row['off'] or row['len'] or row['bytes']:
                bad.append('a callee row must have no byte check')
        elif row['len'] != 15 or len(row['bytes']) != 15:
            bad.append('a site row must check exactly 15 bytes')
        else:
            at = row['rva'] + row['off']
            have = im.r(at, 15)
            if have != row['bytes']:
                bad.append(f"bytes at {at:#x} are {have.hex(' ')}, row says {row['bytes'].hex(' ')}")
            site = at + 14
            if im.r(site, 1) != b'\xE8':
                bad.append(f'no E8 call at {site:#x}')
            else:
                target = site + 5 + struct.unpack('<i', im.r(site + 1, 4))[0]
                callee = by_label.get(row['label'].replace('.site', '.callee'))
                if not callee or target != callee['rva']:
                    bad.append(f"call at {site:#x} reaches {target:#x}, callee row says "
                               f"{hex(callee['rva']) if callee else 'nothing'}")
        results.append((row, bad))
    return results, source


def main():
    if len(sys.argv) > 2:
        raise SystemExit(__doc__)
    header = sys.argv[1] if len(sys.argv) == 2 else Path(__file__).resolve().parent.parent / 'native/VerifiedSites.h'
    arrays, tables = parse_header(header)
    errors = []
    if sorted(arrays) != sorted(BUILDS):
        errors.append(f'row arrays are {sorted(arrays)}, expected {sorted(BUILDS)}')
    if sorted(tables) != sorted((b, b, b) for b in BUILDS):
        errors.append(f'kTables does not pair each of the four builds with its own rows: {tables}')
    total = sum(len(r) for r in arrays.values())
    if total != 24:
        errors.append(f'{total} rows, expected 24')

    passed = 0
    ae_ids = {r['label']: r['id'] for r in arrays.get('1_6_1170', [])}
    rows_of = {name: arrays.get(name, []) for name in BUILDS}
    with ProcessPoolExecutor(len(BUILDS)) as pool:  # one process per game build
        jobs = {name: pool.submit(check_build, name, rows, ae_ids) for name, rows in rows_of.items()}
        checked = {name: job.result() for name, job in jobs.items()}
    for name, rows in rows_of.items():
        if sorted(r['label'] for r in rows) != sorted(LABELS):
            errors.append(f'{name}: labels are {[r["label"] for r in rows]}, expected {LABELS}')
        results, source = checked[name]
        print(f"== {name.replace('_', '.')}.0 ({source})")
        for row, bad in results:
            passed += not bad
            print(f"  {'FAIL' if bad else 'ok  '} {row['label']:18} id {row['id']:<6} rva {row['rva']:#x}"
                  + ''.join(f'\n         {b}' for b in bad))
    for e in errors:
        print('FAIL', e)
    print(f'{passed}/{total} rows pass')
    return 0 if not errors and passed == total == 24 else 1


if __name__ == '__main__':
    sys.exit(main())
