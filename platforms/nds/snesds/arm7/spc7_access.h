// Memory accessors for the shared SPC700 interpreter on the ARM7 (included by spc.c via
// SPC_HOST_ACCESSORS from spc7.c). ARAM reads are one compare; the boot ROM is swapped into
// s_ram while it is visible, so only writes to $FFC0+ need a check.
static inline uint8_t read8(Spc *spc, uint16_t address)
{
    (void)spc;
    if (__builtin_expect((uint16_t)(address - 0xf0u) < 0x10u, 0)) return IoRead(address);
    return s_ram[address];
}
static inline void write8(Spc *spc, uint16_t address, uint8_t value)
{
    (void)spc;
    if (__builtin_expect((uint16_t)(address - 0xf0u) < 0x10u, 0)) { IoWrite(address, value); return; }
    if (__builtin_expect(address >= 0xffc0u, 0) && s_rom_readable) { s_hidden[address - 0xffc0u] = value; return; }
    s_ram[address] = value;
}
