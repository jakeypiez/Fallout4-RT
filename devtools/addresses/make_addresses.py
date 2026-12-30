#!/usr/bin/env python3
"""Makes the address file of one build of Fallout4.exe for the 1.11 port (rhi/f4_extern_addrs.h says what is in it).

  python make_addresses.py --exe "D:\\Games\\Fallout 4\\Fallout4.exe" --store Epic --out <folder>
  python make_addresses.py --write-keys          after the port's own addresses changed: rhi/f4_extern_keys.h

The port names places in the game by their addresses in Steam 1.11.240.0. This finds the same places in another build of
the same source. It needs the Address Library file of the executable's version (version-1-11-240-0.bin; looked for in
Data\\F4SE\\Plugins, or --lib): the addresses of everything in the Steam build of that version. The two builds hold the
same functions in nearly the same order, so the distance between them is constant over long stretches; it is found by
laying the library's addresses over the executable's own function table and over the data its code refers to.

A later version of the game: the library's ids stay the same from version to version, so the port's addresses are first
moved from 1.11.240 to that version by id (needs both libraries). NOT TRIED YET: no later version exists.

Nothing is guessed: every place is checked (the bytes at each hook, class names behind the vtables, names of the settings,
the import by its name, calls to each function). One failure, and no file is written. The executable is only read."""
import argparse, bisect, collections, glob, os, re, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__)); RHI = os.path.join(HERE, '..', '..', 'rhi')
STEAM_LIB = 'version-1-11-240-0.bin'; IAT = 0x2441758
CLASSES = {'vtLightingProperty': 'BSLightingShaderProperty', 'vtEffectProperty': 'BSEffectShaderProperty', 'vtGlowMaterial': 'BSLightingShaderMaterialGlowmap',
           'vtNiNode': 'NiNode', 'vtBSFadeNode': 'BSFadeNode'}
SETTINGS = {'iniUseCombined': 'bUseCombinedObjects:General', 'iniUsePreCulled': 'bUsePreCulledObjects:Display', 'iniIntroSequenceVal': 'sIntroSequence:General',
            'iniTiledLighting': 'bComputeShaderDeferredTiledLighting:Display', 'iniSaoEnable': 'bSAOEnable:Display', 'iniSettingObj378e610': 'bAlwaysActive:General',
            'iniBatchedCulling': 'bCullingBatch:General', 'iniFov1stPerson': 'fDefault1stPersonFOV:Display', 'iniFovWorld': 'fDefaultWorldFOV:Display',
            'iniGridsToLoad': 'uGridsToLoad:General', 'iniGrassStartFade': 'fGrassStartFadeDistance:Grass', 'iniProgressiveAttach': 'bProgressiveCellAttach:General',
            'iniProgressiveRemove': 'bProgressiveCellDetach:General', 'iniPostProcessMs': 'iPostProcessMilliseconds:BackgroundLoad',
            'iniTexLeastSpeed': 'fTextureUpgradeDisabledMinSpeed:General', 'iniLoadHoldFloat': 'fMinSecondsForLoadFadeIn:Interface'}


def read(path):
    with open(path, encoding='utf-8', newline='') as f: return f.read().replace('\r\n', '\n')

def sources():
    """What the port refers to: hooks {address: (bytes, name)}, named table fields [(name, address)], other addresses in the hook files."""
    hooks, other = {}, set()
    for path in sorted(glob.glob(os.path.join(RHI, 'steam111', 'hooks_*.cpp'))) + [os.path.join(RHI, 'steam111', n) for n in ('f4rt_hooks.cpp', 'f4rt_common.h')]:
        s = re.sub(r'//.*', '', read(path))
        arrays = [(m.start(), m.group(1), bytes(int(x, 0) for x in m.group(2).split(',') if x.strip())) for m in re.finditer(r'uint8_t\s+(\w+)\s*\[\s*\]\s*=\s*\{([^}]*)\}', s)]
        for m in re.finditer(r'(?:AddMidHook|AddInlineHook|CheckBytes)\s*\(\s*0x([0-9A-Fa-f]+)\s*,\s*(\w+)\s*,[^;]*?"([^"]+)"', s):
            hooks[int(m.group(1), 16)] = ([a for a in arrays if a[1] == m.group(2) and a[0] < m.start()][-1][2], m.group(3))
        other |= {int(x, 16) for x in re.findall(r'\b0x(0[0-9A-Fa-f]{7})\b', s) if int(x, 16) >= 0x1000}
        for x in re.findall(r'HookIatSlot\s*\(\s*0x([0-9A-Fa-f]+)', s):
            if int(x, 16) != IAT: raise SystemExit('another import is hooked (0x%s): teach this tool its name' % x)
    s = read(os.path.join(RHI, 'f4_addrs.h')); s = s[s.index('// Fallout 4 PC Steam 1.11.240.0'):s.index('// Fallout 4 PC 1.10.163\n')]
    table = [(m.group(1), int(m.group(2), 16)) for m in re.finditer(r'x\.(\w+)\s*=\s*0x([0-9A-Fa-f]+)', s) if int(m.group(2), 16) > 0x10000]
    return hooks, table, other - set(hooks)

def key_line(keys):
    h = 0xcbf29ce484222325
    for k in sorted(keys):
        for b in struct.pack('<I', k): h = (h ^ b) * 0x100000001b3 & 0xffffffffffffffff
    return len(keys), h

class Image:
    def __init__(self, path):
        with open(path, 'rb') as f: self.d = d = f.read()
        self.pe = pe = struct.unpack_from('<I', d, 0x3c)[0]; o = pe + 24 + struct.unpack_from('<H', d, pe + 20)[0]; self.sections = {}
        for i in range(struct.unpack_from('<H', d, pe + 6)[0]):
            s = o + 40 * i; size, rva, raw, at = struct.unpack_from('<IIII', d, s + 8); self.sections[d[s:s + 8].strip(b'\0').decode('latin-1')] = (rva, size, at, raw)
        self.base = struct.unpack_from('<Q', d, pe + 48)[0]; self.stamp = struct.unpack_from('<I', d, pe + 8)[0]
        self.size, _, self.checksum = struct.unpack_from('<III', d, pe + 24 + 56)
        self.functions = {}
        rva, size, at, _ = self.sections['.pdata']
        for i in range(0, size - 11, 12):
            a, e, _ = struct.unpack_from('<III', d, at + i)
            if a: self.functions[a] = e
    def read(self, rva, n):
        for start, _, at, raw in self.sections.values():
            if start <= rva < start + raw: return self.d[at + rva - start:at + rva - start + n]
        return b''
    def text(self, rva):
        m = re.match(rb'[\x20-\x7e]{3,}', self.read(rva, 96)); return m.group().decode() if m else ''
    def class_name(self, vtable):
        q = self.read(vtable - 8, 8); c = self.read(struct.unpack('<Q', q)[0] - self.base, 24) if len(q) == 8 else b''
        return self.text(struct.unpack_from('<I', c, 12)[0] + 16) if len(c) == 24 else ''
    def setting(self, rva):
        for back in (0, 8):   # the address of the object, or of the value in it
            q = self.read(rva - back, 24)
            if len(q) == 24:
                s = self.text(struct.unpack_from('<Q', q, 16)[0] - self.base)
                if ':' in s: return s
        return ''
    def imported(self, dll, name):
        at = struct.unpack_from('<I', self.d, self.pe + 24 + 112 + 8)[0]
        while True:
            q = self.read(at, 20); at += 20
            if len(q) < 20: return 0
            names, _, _, title, slots = struct.unpack('<IIIII', q)
            if not title: return 0
            if self.text(title).lower() != dll: continue
            for j in range(4096):
                v = struct.unpack('<Q', self.read((names or slots) + 8 * j, 8))[0]
                if not v: break
                if v < 1 << 63 and self.text(v + 2) == name: return slots + 8 * j
    def version(self):
        i = self.d.rfind(b'\xbd\x04\xef\xfe'); a, b = struct.unpack_from('<II', self.d, i + 8); return (a >> 16, a & 65535, b >> 16, b & 65535)
    def references(self, low, high):
        """Addresses of data that code or pointers name (a scan, not a disassembly: some noise, which the vote outweighs)."""
        found = set(); rva, _, at, raw = self.sections['.text']; t = self.d[at:at + raw]
        two = rb'\x0f[\x10-\x17\x28-\x2f\x51-\x5f\x6f\x7f\xb6\xb7\xbe\xbf\xb0\xb1\xc1\x11]'; one = rb'[\x03\x0b\x23\x2b\x33\x3b\x01\x29\x39\x8b\x8d\x89\x83\xc7\x80\x88\x8a\x38\x3a\xff\xc6\xf6\xf7\x81\x63]'
        tail = {0x83: (1,), 0x80: (1,), 0xc6: (1,), 0xc7: (4, 2), 0x81: (4, 2), 0xf6: (1, 0), 0xf7: (4, 0)}
        for m in re.finditer(rb'(?s)(?=(?:[\x40-\x4f])?(?:' + two + rb'|(' + one + rb'))[\x05\x0d\x15\x1d\x25\x2d\x35\x3d](....))', t):
            to = rva + m.end(2) + struct.unpack('<i', m.group(2))[0]
            for i in tail.get(m.group(1)[0], (0,)) if m.group(1) else (0,):
                if low <= to + i < high: found.add(to + i)
        _, size, p, _ = self.sections['.reloc']; end = p + size
        while p < end:
            page, n = struct.unpack_from('<II', self.d, p)
            if not n: break
            for k in range(p + 8, p + n, 2):
                w = struct.unpack_from('<H', self.d, k)[0]
                if w >> 12 == 10:
                    q = self.read(page + (w & 4095), 8); v = struct.unpack('<Q', q)[0] - self.base if len(q) == 8 else 0
                    if low <= v < high: found.add(v)
            p += n
        return found
    def calls(self):
        c = collections.Counter(); rva, _, at, raw = self.sections['.text']
        for m in re.finditer(rb'(?s)(?=[\xe8\xe9](....))', self.d[at:at + raw]): c[rva + m.start() + 5 + struct.unpack('<i', m.group(1))[0]] += 1
        return c

def library(path):
    with open(path, 'rb') as f: b = f.read()
    n = struct.unpack_from('<Q', b)[0]
    if len(b) != 8 + 16 * n: raise SystemExit('%s: not an Address Library file of the 1.11 format' % path)
    return dict(struct.iter_unpack('<QQ', b[8:]))

class Shift:
    """The distance from the Steam build to this one, for every address of X (sorted), voted by which X + distance are in E."""
    def __init__(self, X, E, window, low, high, step, least, penalty, extra=()):
        self.X, self.E = X, E; good = collections.Counter()
        for i in range(0, len(X), window):
            w = X[i:i + window]; (a, n), (_, m) = collections.Counter({s: sum((x + s) in E for x in w) for s in range(low, high, step)}).most_common(2)
            if n > 1.6 * m and n > 0.25 * len(w): good[a] += 1
        c = sorted(set(good) | set(extra)); score = [0.0] * len(c); back = []
        if not c: raise SystemExit('the executable and the library do not fit together: is it the library of this version?')
        for x in X:   # the best sequence of distances, each change costing `penalty`
            m = max(range(len(c)), key=score.__getitem__); limit = score[m] - penalty; row = None
            for k, s in enumerate(c):
                if score[k] < limit:
                    score[k] = limit
                    if row is None: row = {}
                    row[k] = m
                if x + s in E: score[k] += 1
            back.append(row)
        k = max(range(len(c)), key=score.__getitem__); self.s = [0] * len(X)
        for i in range(len(X) - 1, -1, -1):
            self.s[i] = c[k]
            if back[i] and k in back[i]: k = back[i][k]
    def at(self, r):
        """(address here, how many of the 31 neighbours agree, start of the enclosing entry here)"""
        i = max(bisect.bisect_right(self.X, r) - 1, 0); s = self.s[i]; near = range(max(0, i - 15), min(len(self.X), i + 16))
        return r + s, sum(self.s[j] == s and self.X[j] + s in self.E for j in near), self.X[i] + s

def displacements(sig):
    """[(first byte, end of the instruction)] of the instruction-relative addresses in a hook's bytes, the last one perhaps cut off."""
    i = 0; out = []
    while i < len(sig):
        j = i
        while j < len(sig) and sig[j] in (0xF3, 0xF2, 0x66, 0xF0): j += 1
        if j < len(sig) and 0x40 <= sig[j] <= 0x4f: j += 1
        if j >= len(sig): break
        op = sig[j]; two = op == 0x0F
        if op in (0xE8, 0xE9): out.append((j + 1, j + 5)); i = j + 5; continue
        if two:
            j += 1
            if j < len(sig) and 0x80 <= sig[j] <= 0x8f: out.append((j + 1, j + 5)); i = j + 5; continue
        if j + 1 < len(sig) and sig[j + 1] & 0xC7 == 5 and (two or op in (0x8b, 0x8d, 0x89, 0x83, 0xc7, 0x80, 0x88, 0x8a, 0x39, 0x3b, 0x38, 0xff, 0xc6)):
            end = j + 6 + (0 if two else {0x83: 1, 0x80: 1, 0xc6: 1, 0xc7: 4}.get(op, 0)); out.append((j + 2, end)); i = end; continue
        i += 1
    return out

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--exe'); ap.add_argument('--store', default='Unknown', help='a name for the file and the log, e.g. Epic'); ap.add_argument('--out', help='folder for <store>-<version>.txt')
    ap.add_argument('--lib', help="the Address Library file of the executable's version"); ap.add_argument('--steam-lib', help=STEAM_LIB + ', when the executable is of a later version')
    ap.add_argument('--write-keys', action='store_true'); a = ap.parse_args()
    hooks, table, other = sources(); keys = set(hooks) | {r for _, r in table} | other | {IAT}; count, digest = key_line(keys)
    header = ('#pragma once\n// Written by devtools\\addresses\\make_addresses.py --write-keys: which addresses the port uses. An address file must hold the same.\n'
              'namespace f4ext { constexpr unsigned kKeyCount = %du; constexpr unsigned long long kKeyHash = 0x%016Xull; }\n' % (count, digest)); where = os.path.join(RHI, 'f4_extern_keys.h')
    if a.write_keys:
        with open(where, 'w', encoding='utf-8', newline='\r\n') as f: f.write(header)
        print('%d addresses -> %s' % (count, os.path.normpath(where)))
        if not a.exe: return 0
    if not os.path.exists(where) or read(where) != header: raise SystemExit("the port's addresses changed: run with --write-keys and build both DLLs again")
    if not a.exe or not a.out: ap.error('--exe and --out are needed')
    x = Image(a.exe); version = x.version(); plugins = os.path.join(os.path.dirname(os.path.abspath(a.exe)), 'Data', 'F4SE', 'Plugins')
    lib = a.lib or os.path.join(plugins, 'version-%d-%d-%d-%d.bin' % version)
    if not os.path.exists(lib): raise SystemExit('no Address Library file at %s: install "Address Library for F4SE Plugins" for this version, or pass --lib' % lib)
    ids = library(lib); moved = {r: r for r in keys}
    if version != (1, 11, 240, 0):
        old = library(a.steam_lib or os.path.join(plugins, STEAM_LIB)); by = sorted((o, i) for i, o in old.items()); starts = [o for o, _ in by]
        for r in keys - {IAT}:
            o, i = by[bisect.bisect_right(starts, r) - 1]
            if i not in ids: raise SystemExit('%08X (id %d) is not in the library of version %d.%d.%d.%d: the port has to be updated for it' % ((r, i) + version))
            moved[r] = ids[i] + r - o
    offsets = sorted(set(ids.values())); rva, size, _, _ = x.sections['.text']; code_end = (rva + size + 0xfff) & ~0xfff
    low = x.sections['.rdata'][0]; high = x.sections['.pdata'][0]
    code = Shift([o for o in offsets if o < code_end], x.functions, 100, -0x4000, 0x4000, 0x10, 0, 6)
    problems, proven, out, bytes_here = [], {}, {}, {}
    for r, (sig, name) in hooks.items():
        here = code.at(moved[r])[0]; got = x.read(here, len(sig)); parts = displacements(sig); free = {k for s, _ in parts for k in range(s, s + 4)}
        if len(got) != len(sig) or any(got[k] != sig[k] and k not in free for k in range(len(sig))): problems.append('%s (%08X): other bytes at %08X: %s, wanted %s' % (name, r, here, got.hex(), sig.hex())); continue
        out[r] = here; bytes_here[r] = got
        for s, end in parts:
            if s + 4 <= len(sig): proven[r + end + struct.unpack_from('<i', sig, s)[0]] = here + end + struct.unpack_from('<i', got, s)[0]
    same = version == (1, 11, 240, 0); refs = x.references(low, high)
    known = {k: v for k, v in proven.items() if low + 0x3000 <= k < high} if same else {}
    data = Shift([o for o in offsets if low <= o < high + 0x4000], refs, 150, -0x4000, 0x4000, 8, 0, 8, {v - k for k, v in known.items()})
    for k, v in sorted(known.items()):
        if data.at(k)[0] != v: problems.append('data %08X: the code says %08X, the neighbours say %08X' % (k, v, data.at(k)[0]))
    if same:
        for k, v in sorted(proven.items()):
            if 0x1000 <= k < code_end and code.at(k)[0] != v and k in keys: problems.append('code %08X: a hook refers to %08X, the neighbours say %08X' % (k, v, code.at(k)[0]))
    calls = x.calls(); names = {}
    for n, r in table: names.setdefault(r, n)
    for r in sorted(keys - set(hooks) - {IAT}):
        m = moved[r]; n = names.get(r, 'address in the hooks')
        if m < code_end:
            here, near, start = code.at(m); end = x.functions.get(start, 0); inside = here < end if end else False
            if not (calls[here] or inside or near >= 18): problems.append('%s %08X: nothing confirms %08X as code (%d of 31 neighbours)' % (n, r, here, near))
        else:
            here, near, _ = data.at(m)
            if near < 24: problems.append('%s %08X: only %d of 31 neighbours fit at %08X' % (n, r, near, here))
        if n in CLASSES and x.class_name(here) != '.?AV%s@@' % CLASSES[n]: problems.append('%s: %08X is the vtable of %r, not of %s' % (n, here, x.class_name(here), CLASSES[n]))
        if n in SETTINGS and x.setting(here) != SETTINGS[n]: problems.append('%s: %08X is the setting %r, not %s' % (n, here, x.setting(here), SETTINGS[n]))
        out[r] = here
    call, to = dict(table)['callMaterialRead'], dict(table)['fnMaterialRead']; q = x.read(out[call], 5)
    if q[:1] != b'\xe8' or out[call] + 5 + struct.unpack_from('<i', q, 1)[0] != out[to]: problems.append('callMaterialRead: %08X does not call %08X' % (out[call], out[to]))
    out[IAT] = x.imported('d3d11.dll', 'D3D11CreateDeviceAndSwapChain')
    if not out[IAT]: problems.append('the executable does not import D3D11CreateDeviceAndSwapChain')
    print('%s %d.%d.%d.%d: %d of %d hooks have the right bytes, %d addresses, %d problem(s)' % ((a.store,) + version + (len(bytes_here), len(hooks), len(out), len(problems))))
    if problems: print('\n'.join('  ' + p for p in problems)); print('No file written.'); return 1
    title = '%s-%d.%d.%d.%d' % ((a.store,) + version); os.makedirs(a.out, exist_ok=True); path = os.path.join(a.out, title + '.txt')
    lines = ['f4rt-addresses 1', 'game %s %d.%d.%d.%d' % ((a.store,) + version), 'image %08X %08X %08X' % (x.stamp, x.checksum, x.size), 'keys %d %016X' % (count, digest)]
    lines += ['a %08X %08X' % (r, out[r]) for r in sorted(keys)] + ['s %08X %s' % (r, b.hex().upper()) for r, b in sorted(bytes_here.items())] + ['end']
    with open(path, 'w', encoding='ascii', newline='\r\n') as f: f.write('\n'.join(lines) + '\n')
    print('-> ' + path); return 0

if __name__ == '__main__': sys.exit(main())
