#!/usr/bin/env python3
"""profile_report.py ELF DUMP [N]: summarise a g_ards_profile dump by function and by area.

Dump it with the runner: --dump 0x<g_ards_profile>:262152:prof.bin (nm gives the address)."""
import bisect, collections, re, struct, subprocess, sys

elf, dump = sys.argv[1], sys.argv[2]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 30
data = open(dump, "rb").read()
magic, count = struct.unpack_from("<II", data)
pcs = struct.unpack_from("<%dI" % count, data, 8)
r0s = struct.unpack_from("<%dI" % count, data, 8 + 4 * 65536) if len(data) >= 8 + 8 * 65536 else ()
syms = []
for line in subprocess.run(["arm-none-eabi-nm", "-n", "-C", elf], capture_output=True, text=True).stdout.splitlines():
    p = line.split(" ", 2)
    if len(p) == 3 and p[1] in "tTwW":
        syms.append((int(p[0], 16) & ~1, p[2]))
addrs = [a for a, _ in syms]
def name(pc):
    i = bisect.bisect_right(addrs, pc & ~1) - 1
    return syms[i][1] if i >= 0 else "?"
AREAS = [("audio: S-DSP", r"snaggletooth|dsp_|Dsp|sr_dsp"), ("audio: SPC700", r"^spc_|Spc[A-Z_]|apu_|Apu"),
         ("video: PPU", r"ppu|Ppu|PPU|scanout|Scanout"), ("game: recompiled", r"^bank_|_M[01]X[01]$"),
         ("DS: present", r"ArdsVideo"), ("idle/IRQ", r"swiWaitForVBlank|IntrMain|swiIntrWait|^Sample$")]
fn = collections.Counter(name(pc) for pc in pcs)
area = collections.Counter()
for f, n in fn.items():
    a = next((label for label, rx in AREAS if re.search(rx, f)), "other")
    area[a] += n
print(f"{count} samples (magic {magic:#x})")
for a, n in area.most_common(): print(f"  {100*n/count:5.1f}%  {a}")
print("top functions:")
for f, n in fn.most_common(top): print(f"  {100*n/count:5.1f}%  {f[:100]}")

if r0s:
    objs = []
    for line in subprocess.run(["arm-none-eabi-nm", "-n", "-S", "-C", elf], capture_output=True, text=True).stdout.splitlines():
        p = line.split(" ", 3)
        if len(p) == 4 and p[2] in "bBdD":
            objs.append((int(p[0], 16), int(p[1], 16), p[3]))
    oaddr = [o[0] for o in objs]
    def obj(a):
        i = bisect.bisect_right(oaddr, a) - 1
        if i >= 0 and a < objs[i][0] + objs[i][1]: return objs[i][2]
        return "heap/stack" if 0x0C800000 <= a < 0x0D000000 or a >= 0x02FF0000 else f"{a:#x}"
    dest = collections.Counter(obj(r) for pc, r in zip(pcs, r0s) if re.search(r"mem(set|cpy)|lwordset|wordset", name(pc)))
    print("memset/memcpy destinations:")
    for d, n in dest.most_common(12): print(f"  {100*n/count:5.1f}%  {d}")
