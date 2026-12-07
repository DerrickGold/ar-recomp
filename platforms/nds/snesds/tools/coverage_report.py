#!/usr/bin/env python3
"""coverage_report.py ELF MAP GEN_DIR NAME=FILE.cov... : ARM9 code executed per replay (melonDS
runner --coverage, interpreter, ARDS_NO_ITCM=1 build) mapped onto the functions in ELF.

Buckets each function by origin (from the link map) and by what ran:
  generated  libarcore.a(bank*_v2.o / dispatch*): recompiled 65816 code. "gated" when its C has a
             native entry gate (cpu_finish_hle_return); "gate only" when just its first part ran.
  native     the rest of libarcore.a (runtime, native game code, enhancements).
  ds         build/game/*.o.   lib  libnds, libc, libgcc.
Prints sizes for: never run, run in any replay, run in every replay (resident core), per mode."""
import re, subprocess, sys, os, collections

elf, mapf, gen_dir = sys.argv[1:4]
covs = dict(a.split('=', 1) for a in sys.argv[4:])
BASE = 0x0C000000

nm = subprocess.run(['arm-none-eabi-nm', '-S', '--defined-only', elf], capture_output=True, text=True).stdout
funcs = []
for l in nm.split('\n'):
    p = l.split()
    if len(p) == 4 and p[2] in 'tTwW':
        a, s = int(p[0], 16) & ~1, int(p[1], 16)
        if s and BASE <= a < BASE + 0x2000000: funcs.append((a, s, p[3]))
funcs.sort()

# object of each function, from ".text.<name>" input sections in the map
obj_of = {}
lines = open(mapf).read().split('\n')
for i, l in enumerate(lines):
    m = re.match(r'\s*\.(?:text|itcm)\.(\S+)(?:\s+0x\S+\s+0x\S+\s+(\S+))?$', l)
    if not m: continue
    o = m.group(2)
    if o is None and i + 1 < len(lines):
        q = lines[i + 1].split()
        o = q[-1] if len(q) >= 3 else None
    if o: obj_of.setdefault(m.group(1), o)

gated = set()
for fn in os.listdir(gen_dir):
    if not fn.endswith('.c'): continue
    cur = None; has = False
    for l in open(os.path.join(gen_dir, fn), errors='replace'):
        m = re.match(r'^RecompReturn (bank_\w+)\(CpuState \*cpu\) \{', l)
        if m: cur, has = m.group(1), False; continue
        if cur and 'cpu_finish_hle_return' in l: has = True
        if cur and l.startswith('}'):
            if has: gated.add(cur)
            cur = None

def origin(name):
    o = obj_of.get(name, '')
    if re.search(r'\((bank\d+\w*|dispatch\w*)\.o\)', o) or name.startswith('bank_'): return 'generated'
    if 'libarcore.a' in o: return 'native'
    if o.startswith('build/game/'): return 'ds'
    if o: return 'lib'
    return 'other'

bits = {k: open(v, 'rb').read() for k, v in covs.items()}
def ran(b, a, s):  # executed bytes, and the furthest executed offset
    n = 0; far = -1
    for off in range(0, s, 2):
        x = a + off - BASE
        if b[x >> 4] >> ((x >> 1) & 7) & 1: n += 2; far = off
    return n, far

rows = []
for a, s, name in funcs:
    o = origin(name)
    per = {k: ran(b, a, s) for k, b in bits.items()}
    rows.append((name, s, o, name in gated, per))

def kb(x): return '%7.0f KB' % (x / 1024)
tot = collections.Counter(); any_ = collections.Counter(); all_ = collections.Counter()
gate_only = 0; gated_body = 0; gated_never = 0; gen_ungated_ran = 0
mode = {k: collections.Counter() for k in bits}
for name, s, o, g, per in rows:
    tot[o] += s
    hit = [k for k, (n, far) in per.items() if n]
    if hit: any_[o] += s
    if len(hit) == len(per): all_[o] += s
    for k in hit: mode[k][o] += s
    if o == 'generated':
        if g:
            if not hit: gated_never += s
            elif max(per[k][1] for k in hit) < max(64, s // 8): gate_only += s
            else: gated_body += s
        elif hit: gen_ungated_ran += s
order = ['generated', 'native', 'ds', 'lib', 'other']
print('%-10s %10s %10s %10s %10s' % ('origin', 'linked', 'ran (any)', 'ran (all)', 'never'))
for o in order:
    print('%-10s %s %s %s %s' % (o, kb(tot[o]), kb(any_[o]), kb(all_[o]), kb(tot[o] - any_[o])))
print('%-10s %s %s %s %s' % ('total', kb(sum(tot.values())), kb(sum(any_.values())), kb(sum(all_.values())), kb(sum(tot.values()) - sum(any_.values()))))
print()
print('generated, gated: never entered %s; gate only %s; body ran %s' % (kb(gated_never), kb(gate_only), kb(gated_body)))
print('generated, no gate: ran %s' % kb(gen_ungated_ran))
print()
print('per replay (functions entered):')
for k in bits:
    print('  %-8s' % k + ' '.join('%s %s' % (o, kb(mode[k][o]).strip()) for o in order if mode[k][o]))
print()
big = sorted(((s, name, o) for name, s, o, g, per in rows if not any(n for n, _ in per.values()) and o != 'generated'), reverse=True)[:25]
print('largest never-run non-generated functions:')
for s, name, o in big: print('  %6d %-6s %s %s' % (s, o, name, obj_of.get(name, '').split('(')[-1].rstrip(')')))

# ---- overlay model (COV_GROUPS="action:action,aitos4;sim:sim,aitos;menu:menu") -----------
# A function counts as needed in a replay when it ran there, except a gated generated function
# whose gate alone ran (a Phase 2 shim replaces it: counted as 0). Core = needed by two or more
# groups; a group's overlay = needed only by that group (and replays outside the groups).
groups = {}
for part in filter(None, os.environ.get('COV_GROUPS', '').split(';')):
    g, names = part.split(':')
    groups[g] = [n for n in names.split(',') if n in bits]
if groups:
    def needed(o, g, s, per, k):
        n, far = per[k]
        if not n: return False
        return not (o == 'generated' and g and far < max(64, s // 8))
    union = 0; core = 0; only = collections.Counter(); per_replay = collections.Counter()
    for name, s, o, g, per in rows:
        need = {k for k in bits if needed(o, g, s, per, k)}
        if not need: continue
        union += s
        for k in need: per_replay[k] += s
        hit_groups = {gn for gn, ks in groups.items() if need & set(ks)}
        if len(hit_groups) >= 2: core += s
        elif len(hit_groups) == 1: only[next(iter(hit_groups))] += s
    print()
    print('overlay model (gate-only generated functions as shims):')
    print('  union of all replays %s' % kb(union).strip())
    print('  per replay: ' + ', '.join('%s %s' % (k, kb(per_replay[k]).strip()) for k in bits))
    print('  core (2+ groups) %s' % kb(core).strip())
    for gn in groups: print('  %-7s overlay %s  -> core + overlay %s' % (gn, kb(only[gn]).strip(), kb(core + only[gn]).strip()))
