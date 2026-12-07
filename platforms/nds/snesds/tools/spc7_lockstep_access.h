// read8/write8 for the shared interpreter in snesds/tools/spc7_lockstep.c.
static inline uint8_t read8(Spc *spc, uint16_t a)
{
    (void)spc;
    if ((uint16_t)(a - 0xf0u) < 0x10u) return IoRead(a);
    return s_cur->ram[a];
}
static inline void write8(Spc *spc, uint16_t a, uint8_t v)
{
    (void)spc;
    if ((uint16_t)(a - 0xf0u) < 0x10u) { IoWrite(a, v); return; }
    s_cur->ram[a] = v;
}
