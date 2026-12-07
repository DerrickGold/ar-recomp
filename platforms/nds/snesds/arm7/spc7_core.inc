// Lean SPC700 interpreter for the ARM7 (included by spc7.c; also by the host lockstep test
// snesds/tools/spc7_lockstep.c). Same instruction semantics and cycle counts as the shared
// interpreter (native/.../snes/spc.c), restructured for a 33 MHz ARMv4:
//   - one function, registers in locals, N/Z kept as values (z = zv == 0, n = nv bit 7);
//   - instruction fetch reads ARAM directly (code never runs from the $F0-$FF I/O page);
//   - I/O and timers are resolved only when the driver touches $F0-$FF.
// The includer provides: IoRead(addr), IoWrite(addr, v) (they read s_t, the cycle of the
// current opcode), s_rom_readable, s_hidden[0x40], SPC7_RAM (the ARAM array), and optionally
// SPC7_IDLE_SKIP(addr, cycle), which returns the cycles until a timer in a recognized
// `MOV r,timer / BEQ` wait loop posts its next count, or zero if the timer is disabled.
typedef struct Cpu7 {
    uint32_t pc;
    uint8_t a, x, y, sp;
    uint8_t c, zv, nv, v, h, i, b, p, stopped;
} Cpu7;

static const uint8_t k_cyc7[256] = {
    2,8,4,5,3,4,3,6,2,6,5,4,5,4,6,8, 2,8,4,5,4,5,5,6,5,5,6,5,2,2,4,6,
    2,8,4,5,3,4,3,6,2,6,5,4,5,4,5,4, 2,8,4,5,4,5,5,6,5,5,6,5,2,2,3,8,
    2,8,4,5,3,4,3,6,2,6,4,4,5,4,6,6, 2,8,4,5,4,5,5,6,5,5,5,5,2,2,4,3,
    2,8,4,5,3,4,3,6,2,6,5,4,5,4,6,5, 2,8,4,5,4,5,5,6,5,5,5,5,2,2,3,6,
    2,8,4,5,3,4,3,6,2,6,5,4,5,2,4,5, 2,8,4,5,4,5,5,6,5,5,5,5,2,2,12,5,
    3,8,4,5,3,4,3,6,2,6,4,4,5,2,4,4, 2,8,4,5,4,5,5,6,5,5,5,5,2,2,3,4,
    3,8,4,5,4,5,4,7,2,5,6,4,5,2,4,9, 2,8,4,5,5,6,6,7,4,5,5,5,2,2,6,3,
    2,8,4,5,3,4,3,6,2,4,5,3,4,3,4,3, 2,8,4,5,4,5,5,6,3,4,5,4,2,2,4,3,
};

static uint64_t s_t;  // cycle of the opcode being run (for I/O)

// The rare paths stay out of line so the interpreter fits in ARM7 IWRAM.
static __attribute__((noinline)) uint8_t IoReadAt(uint32_t a, uint64_t t) { s_t = t; return IoRead(a); }
static __attribute__((noinline)) void WriteSlow(uint32_t a, uint8_t v, uint64_t t)
{
    if (a < 0x100u) { s_t = t; IoWrite(a, v); }
    else if (s_rom_readable) s_hidden[a - 0xffc0u] = v;
    else SPC7_RAM[a] = v;
}

// Runs opcodes while the elapsed cycles are below `limit`; returns the cycles used (the
// next opcode's offset from `base`, the cycle of the first one).
// Stop after the opcode that first reaches stop_pc and report the elapsed time at
// that boundary separately from the next opcode time. UINT32_MAX disables a PC stop.
static uint32_t Spc7f_Run(Cpu7 *st, uint8_t *ram, uint64_t base, uint32_t limit,
                         uint32_t stop_pc, uint32_t *stop_elapsed)
{
    uint32_t pc = st->pc, cyc = 0;
    uint32_t a = st->a, x = st->x, y = st->y, sp = st->sp;
    uint32_t c = st->c, zv = st->zv, nv = st->nv, v = st->v, h = st->h;
    uint32_t dp = st->p ? 0x100u : 0u;
    if (st->stopped) return limit;

#define RD(addr) ({ const uint32_t _a = (addr) & 0xffffu; \
    __builtin_expect((_a - 0xf0u) < 16u, 0) ? IoReadAt(_a, base + cyc) : ram[_a]; })
#define WR(addr, val) do { const uint32_t _a = (addr) & 0xffffu; const uint8_t _v = (uint8_t)(val); \
    if (__builtin_expect((_a - 0xf0u) < 16u || _a >= 0xffc0u, 0)) WriteSlow(_a, _v, base + cyc); \
    else ram[_a] = _v; } while (0)
#define F8() ((uint32_t)ram[(pc++) & 0xffffu])
#define F16() ({ const uint32_t _l = F8(); _l | F8() << 8; })
#define DP(o) (((o) & 0xffu) | dp)
#define DPW(o) ({ const uint32_t _o = (o); RD(DP(_o)) | RD(DP(_o + 1u)) << 8; })
#define NZ(val) (zv = nv = (uint8_t)(val))
#define NZ16(w) ({ const uint32_t _w = (w) & 0xffffu; zv = _w != 0; nv = _w >> 8; })
#define PUSH(val) do { WR(0x100u | sp, (val)); sp = (sp - 1u) & 0xffu; } while (0)
#define POP() ({ sp = (sp + 1u) & 0xffu; RD(0x100u | sp); })
#define PUSHPC() do { PUSH((pc >> 8) & 0xffu); PUSH(pc & 0xffu); } while (0)
#define POPPC() do { const uint32_t _l = POP(); pc = _l | POP() << 8; } while (0)
#define BR(cond) do { const int8_t _o = (int8_t)F8(); if (cond) { pc = (pc + (uint32_t)(int32_t)_o) & 0xffffu; extra = 2; } } while (0)
#define PSW() (c | (zv == 0) << 1 | st->i << 2 | h << 3 | st->b << 4 | (dp >> 3) | v << 6 | (nv & 0x80u))
#define SETPSW(f) do { const uint32_t _f = (f); c = _f & 1u; zv = !(_f & 2u); st->i = (_f >> 2) & 1u; \
    h = (_f >> 3) & 1u; st->b = (_f >> 4) & 1u; dp = (_f & 0x20u) << 3; v = (_f >> 6) & 1u; nv = _f & 0x80u; } while (0)
#define ALU(k, l, r) ({ const uint32_t _l = (l), _r = (r); uint32_t _res; \
    switch (k) { \
    case 0: _res = _l | _r; NZ(_res); break; \
    case 1: _res = _l & _r; NZ(_res); break; \
    case 2: _res = _l ^ _r; NZ(_res); break; \
    case 3: c = _l >= _r; NZ(_l - _r); _res = _l; break; \
    case 4: { const uint32_t _s = _l + _r + c; h = ((_l & 15u) + (_r & 15u) + c) > 15u; \
              v = ((~(_l ^ _r) & (_l ^ _s) & 0x80u) != 0); c = _s > 0xffu; _res = _s & 0xffu; NZ(_res); } break; \
    default: { const int32_t _bw = 1 - (int32_t)c, _s = (int32_t)_l - (int32_t)_r - _bw; \
              h = ((int32_t)(_l & 15u) - (int32_t)(_r & 15u) - _bw) >= 0; \
              v = (((_l ^ _r) & (_l ^ (uint32_t)_s) & 0x80u) != 0); c = _s >= 0; _res = (uint32_t)_s & 0xffu; NZ(_res); } \
    } _res; })
#define ALU_GROUP(k) \
    case (k) << 5 | 0x04: rr = RD(DP(F8())); goto alu##k; \
    case (k) << 5 | 0x05: rr = RD(F16()); goto alu##k; \
    case (k) << 5 | 0x06: rr = RD(DP(x)); goto alu##k; \
    case (k) << 5 | 0x07: rr = RD(DPW(F8() + x)); goto alu##k; \
    case (k) << 5 | 0x14: rr = RD(DP(F8() + x)); goto alu##k; \
    case (k) << 5 | 0x15: rr = RD(F16() + x); goto alu##k; \
    case (k) << 5 | 0x16: rr = RD(F16() + y); goto alu##k; \
    case (k) << 5 | 0x17: rr = RD(DPW(F8()) + y); goto alu##k; \
    case (k) << 5 | 0x08: rr = F8(); alu##k: a = ALU(k, a, rr); break; \
    case (k) << 5 | 0x09: { const uint32_t _src = RD(DP(F8())); dd = DP(F8()); rr = _src; goto aluw##k; } \
    case (k) << 5 | 0x18: { const uint32_t _im = F8(); dd = DP(F8()); rr = _im; goto aluw##k; } \
    case (k) << 5 | 0x19: dd = DP(x); { const uint32_t _dl = RD(dd); rr = RD(DP(y)); ll = _dl; goto aluv##k; } \
    aluw##k: ll = RD(dd); aluv##k: { const uint32_t _dr = ALU(k, ll, rr); if ((k) != 3) WR(dd, _dr); } break;
#define SHIFT(kind, val) ({ uint32_t _v = (val), _r; \
    switch (kind) { case 0: c = _v >> 7; _r = (_v << 1) & 0xffu; break; \
    case 1: _r = ((_v << 1) | c) & 0xffu; c = _v >> 7; break; \
    case 2: c = _v & 1u; _r = _v >> 1; break; \
    default: _r = (_v >> 1) | c << 7; c = _v & 1u; break; } NZ(_r); _r; })

    while (cyc < limit) {
        const uint32_t op = F8();
        uint32_t extra = 0, rr, dd, ll;
#ifdef SPC7_COUNT_PC
        SPC7_COUNT_PC((pc - 1u) & 0xffffu);
#endif
        switch (op) {
        ALU_GROUP(0) ALU_GROUP(1) ALU_GROUP(2) ALU_GROUP(3) ALU_GROUP(4) ALU_GROUP(5)
        case 0x00: break;
        case 0x01: case 0x11: case 0x21: case 0x31: case 0x41: case 0x51: case 0x61: case 0x71:
        case 0x81: case 0x91: case 0xa1: case 0xb1: case 0xc1: case 0xd1: case 0xe1: case 0xf1: {
            PUSHPC(); const uint32_t ad = 0xffdeu - ((op >> 4) << 1);
            pc = RD(ad) | RD(ad + 1u) << 8; } break;
        case 0x02: case 0x22: case 0x42: case 0x62: case 0x82: case 0xa2: case 0xc2: case 0xe2: {
            const uint32_t ad = DP(F8()); WR(ad, RD(ad) | 1u << (op >> 5)); } break;
        case 0x12: case 0x32: case 0x52: case 0x72: case 0x92: case 0xb2: case 0xd2: case 0xf2: {
            const uint32_t ad = DP(F8()); WR(ad, RD(ad) & ~(1u << (op >> 5))); } break;
        case 0x03: case 0x23: case 0x43: case 0x63: case 0x83: case 0xa3: case 0xc3: case 0xe3: {
            const uint32_t val = RD(DP(F8())); BR(val & 1u << (op >> 5)); } break;
        case 0x13: case 0x33: case 0x53: case 0x73: case 0x93: case 0xb3: case 0xd3: case 0xf3: {
            const uint32_t val = RD(DP(F8())); BR(!(val & 1u << (op >> 5))); } break;
        case 0x0a: case 0x2a: case 0x4a: case 0x6a: case 0x8a: case 0xaa: case 0xca: case 0xea: {
            const uint32_t w = F16(), ad = w & 0x1fffu, bit = 1u << (w >> 13);
            const uint32_t m = RD(ad), set = (m & bit) != 0;
            switch (op) {
            case 0x0a: c = c | set; break;
            case 0x2a: c = c | !set; break;
            case 0x4a: c = c & set; break;
            case 0x6a: c = c & !set; break;
            case 0x8a: c = c ^ set; break;
            case 0xaa: c = set; break;
            case 0xca: WR(ad, c ? (m | bit) : (m & ~bit)); break;
            default: WR(ad, m ^ bit); break;
            } } break;
        case 0x0b: case 0x2b: case 0x4b: case 0x6b: { const uint32_t ad = DP(F8()); WR(ad, SHIFT(op >> 5, RD(ad))); } break;
        case 0x0c: case 0x2c: case 0x4c: case 0x6c: { const uint32_t ad = F16(); WR(ad, SHIFT(op >> 5, RD(ad))); } break;
        case 0x1b: case 0x3b: case 0x5b: case 0x7b: { const uint32_t ad = DP(F8() + x); WR(ad, SHIFT(op >> 5, RD(ad))); } break;
        case 0x1c: case 0x3c: case 0x5c: case 0x7c: a = SHIFT(op >> 5, a); break;
        case 0x0d: PUSH(PSW()); break;
        case 0x2d: PUSH(a); break;
        case 0x4d: PUSH(x); break;
        case 0x6d: PUSH(y); break;
        case 0x8e: SETPSW(POP()); break;
        case 0xae: a = POP(); break;
        case 0xce: x = POP(); break;
        case 0xee: y = POP(); break;
        case 0x0e: case 0x4e: {
            const uint32_t ad = F16(), m = RD(ad); NZ(a - m);
            WR(ad, op == 0x0e ? (m | a) : (m & ~a)); } break;
        case 0x0f: PUSHPC(); PUSH(PSW() | 0x10u); st->b = 1; st->i = 1;
            pc = RD(0xffdeu) | RD(0xffdfu) << 8; break;
        case 0x10: BR(!(nv & 0x80u)); break;
        case 0x30: BR(nv & 0x80u); break;
        case 0x50: BR(!v); break;
        case 0x70: BR(v); break;
        case 0x90: BR(!c); break;
        case 0xb0: BR(c); break;
        case 0xd0: BR(zv != 0); break;
        case 0xf0: BR(zv == 0); break;
        case 0x1a: case 0x3a: {
            const uint32_t o = F8(); uint32_t w = RD(DP(o)) | RD(DP(o + 1u)) << 8;
            w = (op == 0x1a ? w - 1u : w + 1u) & 0xffffu;
            WR(DP(o), w); WR(DP(o + 1u), w >> 8); NZ16(w); } break;
        case 0x1d: x = (x - 1u) & 0xffu; NZ(x); break;
        case 0x3d: x = (x + 1u) & 0xffu; NZ(x); break;
        case 0xdc: y = (y - 1u) & 0xffu; NZ(y); break;
        case 0xfc: y = (y + 1u) & 0xffu; NZ(y); break;
        case 0x9c: a = (a - 1u) & 0xffu; NZ(a); break;
        case 0xbc: a = (a + 1u) & 0xffu; NZ(a); break;
        case 0x8b: case 0xab: { const uint32_t ad = DP(F8()); const uint32_t r = (RD(ad) + (op == 0x8b ? 0xffu : 1u)) & 0xffu; NZ(r); WR(ad, r); } break;
        case 0x8c: case 0xac: { const uint32_t ad = F16(); const uint32_t r = (RD(ad) + (op == 0x8c ? 0xffu : 1u)) & 0xffu; NZ(r); WR(ad, r); } break;
        case 0x9b: case 0xbb: { const uint32_t ad = DP(F8() + x); const uint32_t r = (RD(ad) + (op == 0x9b ? 0xffu : 1u)) & 0xffu; NZ(r); WR(ad, r); } break;
        case 0x1e: { const uint32_t m = RD(F16()); c = x >= m; NZ(x - m); } break;
        case 0x3e: { const uint32_t m = RD(DP(F8())); c = x >= m; NZ(x - m); } break;
        case 0x5e: { const uint32_t m = RD(F16()); c = y >= m; NZ(y - m); } break;
        case 0x7e: { const uint32_t m = RD(DP(F8())); c = y >= m; NZ(y - m); } break;
        case 0xc8: { const uint32_t m = F8(); c = x >= m; NZ(x - m); } break;
        case 0xad: { const uint32_t m = F8(); c = y >= m; NZ(y - m); } break;
        case 0x1f: { const uint32_t ad = F16() + x; pc = RD(ad) | RD(ad + 1u) << 8; } break;
        case 0x2f: BR(1); break;
        case 0x3f: { const uint32_t ad = F16(); PUSHPC(); pc = ad; } break;
        case 0x4f: { const uint32_t ad = 0xff00u | F8(); PUSHPC(); pc = ad; } break;
        case 0x5f: pc = F16(); break;
        case 0x6f: POPPC(); break;
        case 0x7f: SETPSW(POP()); POPPC(); break;
        case 0x20: dp = 0; break;
        case 0x40: dp = 0x100u; break;
        case 0x60: c = 0; break;
        case 0x80: c = 1; break;
        case 0xa0: st->i = 1; break;
        case 0xc0: st->i = 0; break;
        case 0xe0: v = 0; h = 0; break;
        case 0xed: c ^= 1u; break;
        case 0x2e: { const uint32_t ad = DP(F8()); BR(a != RD(ad)); } break;
        case 0xde: { const uint32_t ad = DP(F8() + x); BR(a != RD(ad)); } break;
        case 0x6e: { const uint32_t ad = DP(F8()); const uint32_t r = (RD(ad) - 1u) & 0xffu; WR(ad, r); BR(r != 0); } break;
        case 0xfe: y = (y - 1u) & 0xffu; BR(y != 0); break;
        case 0x5a: case 0x7a: case 0x9a: case 0xba: {
            const uint32_t o = F8(); const uint32_t r = RD(DP(o)) | RD(DP(o + 1u)) << 8, l = a | y << 8;
            if (op == 0x5a) { c = l >= r; NZ16(l - r); }
            else if (op == 0x7a) { const uint32_t s = l + r; c = s > 0xffffu; h = (l & 0x0fffu) + (r & 0x0fffu) > 0x0fffu;
                v = ((~(l ^ r) & (l ^ s) & 0x8000u) != 0); NZ16(s); a = s & 0xffu; y = (s >> 8) & 0xffu; }
            else if (op == 0x9a) { const int32_t s = (int32_t)l - (int32_t)r; c = s >= 0;
                h = (int32_t)(l & 0x0fffu) - (int32_t)(r & 0x0fffu) >= 0;
                v = (((l ^ r) & (l ^ (uint32_t)s) & 0x8000u) != 0); NZ16((uint32_t)s); a = (uint32_t)s & 0xffu; y = ((uint32_t)s >> 8) & 0xffu; }
            else { a = r & 0xffu; y = r >> 8; NZ16(r); } } break;
        case 0xda: { const uint32_t o = F8(); WR(DP(o), a); WR(DP(o + 1u), y); } break;
        case 0x5d: x = a; NZ(x); break;
        case 0x7d: a = x; NZ(a); break;
        case 0x9d: x = sp; NZ(x); break;
        case 0xbd: sp = x; break;
        case 0xdd: a = y; NZ(a); break;
        case 0xfd: y = a; NZ(y); break;
        case 0x8d: y = F8(); NZ(y); break;
        case 0xcd: x = F8(); NZ(x); break;
        case 0xe8: a = F8(); NZ(a); break;
        case 0xc4: WR(DP(F8()), a); break;
        case 0xc5: WR(F16(), a); break;
        case 0xc6: WR(DP(x), a); break;
        case 0xc7: WR(DPW(F8() + x), a); break;
        case 0xd4: WR(DP(F8() + x), a); break;
        case 0xd5: WR(F16() + x, a); break;
        case 0xd6: WR(F16() + y, a); break;
        case 0xd7: WR(DPW(F8()) + y, a); break;
        case 0xd8: WR(DP(F8()), x); break;
        case 0xd9: WR(DP(F8() + y), x); break;
        case 0xcb: WR(DP(F8()), y); break;
        case 0xdb: WR(DP(F8() + x), y); break;
        case 0xc9: WR(F16(), x); break;
        case 0xcc: WR(F16(), y); break;
        case 0xe4: case 0xf8: case 0xeb: {  // MOV A/X/Y,dp (the timer wait loop lives here)
            const uint32_t ad = DP(F8()); const uint32_t m = RD(ad); NZ(m);
            if (op == 0xe4) a = m; else if (op == 0xf8) x = m; else y = m;
#ifdef SPC7_IDLE_SKIP
            if (m == 0 && ad >= 0xfdu && ad <= 0xffu && stop_pc == UINT32_MAX &&
                ram[pc & 0xffffu] == 0xf0u && ram[(pc + 1u) & 0xffffu] == 0xfcu) {
                const uint32_t skip = SPC7_IDLE_SKIP(ad, base + cyc);
                cyc += skip;
            }
#endif
            } break;
        case 0xe5: case 0xe9: case 0xec: {  // MOV A/X/Y,abs
            const uint32_t ad = F16(); const uint32_t m = RD(ad); NZ(m);
            if (op == 0xe5) a = m; else if (op == 0xe9) x = m; else y = m;
#ifdef SPC7_IDLE_SKIP
            if (m == 0 && ad >= 0xfdu && ad <= 0xffu && (pc & 0xffffu) != stop_pc &&
                ((pc - 3u) & 0xffffu) != stop_pc && ram[pc & 0xffffu] == 0xf0u &&
                ram[(pc + 1u) & 0xffffu] == 0xfbu) {
                // MOV abs / taken BEQ is eight cycles. Keep the poll phase and
                // stop skipping before the timer becomes readable or the slice ends.
                const uint32_t ready = SPC7_IDLE_SKIP(ad, base + cyc);
                const uint32_t budget = limit - cyc;
                const uint32_t until = ready < budget ? ready : budget;
                if (until != 0) cyc += (until - 1u) & ~7u;
            }
#endif
            } break;
        case 0xe6: a = RD(DP(x)); NZ(a); break;
        case 0xe7: a = RD(DPW(F8() + x)); NZ(a); break;
        case 0xf4: a = RD(DP(F8() + x)); NZ(a); break;
        case 0xf5: a = RD(F16() + x); NZ(a); break;
        case 0xf6: a = RD(F16() + y); NZ(a); break;
        case 0xf7: a = RD(DPW(F8()) + y); NZ(a); break;
        case 0xf9: x = RD(DP(F8() + y)); NZ(x); break;
        case 0xfb: y = RD(DP(F8() + x)); NZ(y); break;
        case 0x8f: { const uint32_t val = F8(); WR(DP(F8()), val); } break;
        case 0xfa: { const uint32_t val = RD(DP(F8())); WR(DP(F8()), val); } break;
        case 0xaf: WR(DP(x), a); x = (x + 1u) & 0xffu; break;
        case 0xbf: a = RD(DP(x)); NZ(a); x = (x + 1u) & 0xffu; break;
        case 0x9e: {  // DIV YA,X (rare: a real divide is fine here)
            const uint32_t ya = a | y << 8, d = x;
            h = (y & 15u) >= (x & 15u); v = y >= d;
            if (d == 0) { a = 0xffu; y = ya & 0xffu; }
            else if (y < d * 2u) { a = (ya / d) & 0xffu; y = (ya % d) & 0xffu; }
            else { const uint32_t den = 256u - d, num = (ya - d * 256u) & 0xffffu;
                a = (255u - num / den) & 0xffu; y = (d + num % den) & 0xffu; }
            NZ(a); } break;
        case 0x9f: a = ((a << 4) | (a >> 4)) & 0xffu; NZ(a); break;
        case 0xbe: if (!c || a > 0x99u) { a = (a - 0x60u) & 0xffu; c = 0; } if (!h || (a & 15u) > 9u) a = (a - 6u) & 0xffu; NZ(a); break;
        case 0xdf: if (c || a > 0x99u) { a = (a + 0x60u) & 0xffu; c = 1; } if (h || (a & 15u) > 9u) a = (a + 6u) & 0xffu; NZ(a); break;
        case 0xcf: { const uint32_t w = a * y; a = w & 0xffu; y = (w >> 8) & 0xffu; NZ(y); } break;
        case 0xef: case 0xff:
            st->stopped = 1;
            if (stop_elapsed) *stop_elapsed = cyc + 1u;
            cyc = limit;
            break;
        default: break;
        }
        const uint32_t op_cycles = k_cyc7[op] + extra;
        if (__builtin_expect((pc & 0xffffu) == stop_pc, 0)) {
            if (!st->stopped) *stop_elapsed = cyc + 1u;
            cyc += op_cycles;
            break;
        }
        cyc += op_cycles;
    }
    st->pc = pc & 0xffffu; st->a = a; st->x = x; st->y = y; st->sp = sp;
    st->c = c; st->zv = zv; st->nv = nv; st->v = v; st->h = h; st->p = dp != 0;
    return cyc;
#undef RD
#undef WR
#undef F8
#undef F16
#undef DP
#undef DPW
#undef NZ
#undef NZ16
#undef PUSH
#undef POP
#undef PUSHPC
#undef POPPC
#undef BR
#undef PSW
#undef SETPSW
#undef ALU
#undef ALU_GROUP
#undef SHIFT
}
