#!/usr/bin/env python3
"""itcm_objects.py LIST[,LIST...] LIB OUTDIR: for the functions in the lists, copy their
objects out of build/core with .text.<fn> renamed to .itcm.<fn> (the BlocksDS linker script
puts .itcm.* in ITCM). Prints the object paths to link ahead of LIB.

A line is function[@object.o]. A leading '?' marks a function that only some builds have
(a configuration's entry point, a function the compiler may inline): it is skipped when
the library does not define it. Any other missing or ambiguous name is an error."""
import collections, os, subprocess, sys

lst, lib, out = sys.argv[1:4]
want = []
for path in lst.split(','):
    for line in open(path):
        line = line.split('#')[0].strip()
        if line:
            optional = line.startswith('?')
            fn, _, member = line.lstrip('?').partition('@')
            if (fn, member) not in [w[:2] for w in want]:
                want.append((fn, member, optional))
defs = collections.defaultdict(list)  # fn -> [(member, size)]
for l in subprocess.run(['arm-none-eabi-nm', '-A', '-S', lib], capture_output=True, text=True).stdout.splitlines():
    p = l.split()
    if len(p) == 4 and p[2] in 'tTW':
        member = p[0].split(':')[1]
        defs[p[3]].append((member, int(p[1], 16)))
by_member = collections.defaultdict(list)
total = 0
placed = 0
for fn, member, optional in want:
    found = [d for d in defs.get(fn, []) if not member or d[0] == member]
    if not found and optional:
        continue
    placed += 1
    if len(found) != 1:
        sys.exit(f"itcm_objects: {fn}{'@' + member if member else ''}: {len(found)} definitions {found[:4]}")
    by_member[found[0][0]].append(fn)
    total += found[0][1]
paths = {}
for root, _, files in os.walk(os.path.dirname(lib)):
    for f in files:
        if f in by_member:
            if f in paths: sys.exit(f"itcm_objects: {f} is not unique under {os.path.dirname(lib)}")
            paths[f] = os.path.join(root, f)
os.makedirs(out, exist_ok=True)
for member, fns in sorted(by_member.items()):
    args = ['arm-none-eabi-objcopy']
    for fn in fns: args += ['--rename-section', f'.text.{fn}=.itcm.{fn}']
    dst = os.path.join(out, member)
    subprocess.run(args + [paths[member], dst], check=True)
    print(dst)
print(f"itcm_objects: {placed} functions, {total} bytes", file=sys.stderr)
