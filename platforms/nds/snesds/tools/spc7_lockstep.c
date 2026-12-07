// Host test: the ARM7's lean SPC700 interpreter (snesds/arm7/spc7_core.inc) against the shared
// one (native/.../snes/spc.c), one instruction at a time, comparing registers, flags,
// cycles and all 64 KB of ARAM. Run by snesds/tools/spc7_lockstep.sh.
//   spc7_lockstep [ARAM.bin]: random programs (every opcode), then the sound driver from
//   the ARAM image (build/spc/aram.bin: ROM-derived, never committed) if given.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Side { uint8_t ram[0x10000]; uint8_t dsp[128], adr, in[6]; uint8_t cnt[3]; } Side;
static Side s_side[2];
static Side *s_cur;
static uint64_t s_now;  // cycle of the opcode being run (shared side)

static uint8_t IoRead(uint32_t a);
static void IoWrite(uint32_t a, uint8_t v);
static bool s_rom_readable;
static uint8_t s_hidden[0x40];

#define SPC_HOST_ACCESSORS "spc7_lockstep_access.h"
#include "spc.c"
#define SPC7_RAM (s_cur->ram)
#include "spc7_core.inc"

// A deterministic I/O model, the same for both sides: timer counters tick from the cycle,
// ports change with the cycle.
static uint64_t Now(void) { return s_cur == &s_side[0] ? s_now : s_t; }
static uint8_t IoRead(uint32_t a)
{
    const uint64_t t = Now();
    switch (a) {
    case 0xf2: return s_cur->adr;
    case 0xf3: return s_cur->dsp[s_cur->adr & 0x7f];
    case 0xf4: case 0xf5: case 0xf6: case 0xf7: return (uint8_t)((t >> 9) * 7u + a);
    case 0xf8: case 0xf9: return s_cur->in[a - 0xf4];
    case 0xfd: case 0xfe: case 0xff: return (uint8_t)((t >> 11) & 15u);
    default: return 0;
    }
}
static void IoWrite(uint32_t a, uint8_t v)
{
    if (a == 0xf2) s_cur->adr = v;
    else if (a == 0xf3 && s_cur->adr < 0x80) s_cur->dsp[s_cur->adr] = v;
    else if (a == 0xf8 || a == 0xf9) s_cur->in[a - 0xf4] = v;
    s_cur->ram[a] = v;
}

static Spc s_a;
static Cpu7 s_b;

static uint8_t Psw(const Spc *p)
{
    return (uint8_t)(p->c | p->z << 1 | p->i << 2 | p->h << 3 | p->b << 4 | p->p << 5 | p->v << 6 | p->n << 7);
}
static uint8_t Psw7(const Cpu7 *p)
{
    return (uint8_t)(p->c | (p->zv == 0) << 1 | p->i << 2 | p->h << 3 | p->b << 4 | p->p << 5 | p->v << 6 | (p->nv & 0x80));
}

static void Load(const uint8_t *ram, uint16_t pc, uint8_t sp, uint8_t psw, uint8_t a, uint8_t x, uint8_t y)
{
    for (int i = 0; i < 2; ++i) memcpy(s_side[i].ram, ram, 0x10000), memset(s_side[i].dsp, 0, 128), s_side[i].adr = 0;
    memset(&s_a, 0, sizeof s_a);
    s_a.pc = pc; s_a.sp = sp; s_a.a = a; s_a.x = x; s_a.y = y;
    s_a.c = psw & 1; s_a.z = psw >> 1 & 1; s_a.i = psw >> 2 & 1; s_a.h = psw >> 3 & 1;
    s_a.b = psw >> 4 & 1; s_a.p = psw >> 5 & 1; s_a.v = psw >> 6 & 1; s_a.n = psw >> 7;
    memset(&s_b, 0, sizeof s_b);
    s_b.pc = pc; s_b.sp = sp; s_b.a = a; s_b.x = x; s_b.y = y;
    s_b.c = psw & 1; s_b.zv = !(psw & 2); s_b.i = psw >> 2 & 1; s_b.h = psw >> 3 & 1;
    s_b.b = psw >> 4 & 1; s_b.p = psw >> 5 & 1; s_b.v = psw >> 6 & 1; s_b.nv = psw & 0x80;
}

static uint64_t s_steps;
static int Step(void)  // 0 ok, 1 stopped, -1 mismatch
{
    const uint16_t pc0 = s_a.pc; const uint8_t op = s_side[0].ram[pc0];
    s_cur = &s_side[0];
    const int ca = spc_runOpcode(&s_a);
    s_cur = &s_side[1];
    const uint32_t cb = Spc7f_Run(&s_b, s_side[1].ram, s_now, 1, UINT32_MAX, NULL);
    if (s_a.stopped && s_b.stopped) return 1;
    const bool regs = s_a.pc == s_b.pc && s_a.a == s_b.a && s_a.x == s_b.x && s_a.y == s_b.y &&
                      s_a.sp == s_b.sp && Psw(&s_a) == Psw7(&s_b);
    const bool mem = memcmp(s_side[0].ram, s_side[1].ram, 0x10000) == 0;
    if (!regs || !mem || (uint32_t)ca != cb) {
        printf("MISMATCH after %llu steps: op %02x at %04x  cycles %d/%u\n", (unsigned long long)s_steps, op, pc0, ca, cb);
        printf("  shared pc %04x a %02x x %02x y %02x sp %02x psw %02x\n", s_a.pc, s_a.a, s_a.x, s_a.y, s_a.sp, Psw(&s_a));
        printf("  lean   pc %04x a %02x x %02x y %02x sp %02x psw %02x\n", s_b.pc, s_b.a, s_b.x, s_b.y, s_b.sp, Psw7(&s_b));
        for (int i = 0; i < 0x10000 && !mem; ++i)
            if (s_side[0].ram[i] != s_side[1].ram[i]) { printf("  ram %04x %02x/%02x\n", i, s_side[0].ram[i], s_side[1].ram[i]); break; }
        return -1;
    }
    s_now += ca;
    ++s_steps;
    return 0;
}

static uint32_t s_rng = 12345;
static uint8_t Rnd(void) { s_rng = s_rng * 1103515245u + 12345u; return (uint8_t)(s_rng >> 16); }

// MOV A,#$12 (two cycles), NOP (two cycles), MOV A,#$34.
// The upload must return one cycle into NOP, with the next opcode still due at 4.
static bool UploadStopBoundary(void)
{
    Side *side = &s_side[1];
    s_cur = side;
    memset(side, 0, sizeof *side);
    static const uint8_t program[] = {0xe8, 0x12, 0x00, 0xe8, 0x34};
    memcpy(side->ram + 0x200, program, sizeof program);
    Cpu7 cpu = {.pc = 0x200};
    uint32_t elapsed = 32;
    const uint32_t next_op = Spc7f_Run(&cpu, side->ram, 0, 32, 0x203, &elapsed);
    if (elapsed != 3 || next_op != 4 || cpu.pc != 0x203 || cpu.a != 0x12) return false;

    // The PC after an opcode may wrap across $FFFF.
    side->ram[0xffff] = 0;
    cpu.pc = 0xffff;
    elapsed = 32;
    return Spc7f_Run(&cpu, side->ram, 0, 32, 0, &elapsed) == 2 &&
           elapsed == 1 && cpu.pc == 0;
}

int main(int argc, char **argv)
{
    if (!UploadStopBoundary()) {
        fputs("upload stop PC or cycle mismatch\n", stderr);
        return 1;
    }
    puts("upload stop PC and cycles match");
    static uint8_t ram[0x10000];
    unsigned seen[256] = {0};
    for (int prog = 0; prog < 20000; ++prog) {  // random programs from random state
        for (int i = 0; i < 0x10000; ++i) ram[i] = Rnd();
        Load(ram, (uint16_t)(Rnd() | Rnd() << 8), Rnd(), Rnd(), Rnd(), Rnd(), Rnd());
        for (int n = 0; n < 200; ++n) {
            if ((uint16_t)(s_a.pc - 0xebu) < 0x15u) break;  // code in the I/O page: the lean core reads it as ARAM
            seen[s_side[0].ram[s_a.pc]]++;
            const int r = Step();
            if (r < 0) return 1;
            if (r > 0) break;
        }
    }
    int missing = 0;
    for (int i = 0; i < 256; ++i) missing += seen[i] == 0;
    printf("random: %llu instructions, %d opcodes never run\n", (unsigned long long)s_steps, missing);
    if (argc > 1) {
        FILE *f = fopen(argv[1], "rb");
        if (!f || fread(ram, 1, 0x10000, f) != 0x10000) { printf("cannot read %s\n", argv[1]); return 1; }
        fclose(f);
        Load(ram, 0x0460, 0xef, 0x02, 0, 0, 0);
        s_steps = 0;
        while (s_steps < 20000000u) if (Step() != 0) return 1;
        printf("driver: %llu instructions match\n", (unsigned long long)s_steps);
    }
    return 0;
}
