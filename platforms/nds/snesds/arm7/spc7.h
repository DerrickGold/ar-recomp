// ARM7 audio: the SPC700 replay (spc7.c) and the S-DSP -> DS channel layer (dsp7.c).
#ifndef SPC7_H
#define SPC7_H
#include <stdint.h>

// Cold ARM7 code runs from main RAM (snesds/arm7/arm7.ld), keeping IWRAM for the hot loop and ARAM.
#define ARM7_COLD __attribute__((section(".ewram_text"), noinline))

void Spc7_Init(void);
void Spc7_Pump(void);    // replay what the ARM9 has queued
void Spc7_Bench(void);   // test builds (ARDS7_BENCH)
uint8_t Spc7_DspReg(uint8_t reg);
void Spc7_SetDspReg(uint8_t reg, uint8_t v);
const uint8_t *Spc7_Ram(void);
uint32_t Spc7_Now(void);  // low 32 bits of the SPC cycles replayed

void Dsp7_Reset(void);
uint8_t Dsp7_Read(uint8_t reg);
void Dsp7_Write(uint8_t reg, uint8_t v, uint64_t cycle);
void Dsp7_Tick(void);            // 1 kHz timer IRQ
void Dsp7_SamplesChanged(void);  // after ARAM uploads

// 32-bit tick counter: timers 0+1 cascaded at 33.5 MHz / 64 (523656 Hz, as the ARM9's ArdsClock).
static inline uint32_t Clock7(void)
{
    uint16_t hi, lo;
    do { hi = TIMER_DATA(1); lo = TIMER_DATA(0); } while (hi != TIMER_DATA(1));
    return (uint32_t)hi << 16 | lo;
}
#endif
