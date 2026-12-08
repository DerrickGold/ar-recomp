// ARM7 program: the BlocksDS default ARM7's duties (input, touch, RTC, power, sound FIFO)
// plus the SPC700 replay and S-DSP -> DS channel audio (spc7.c, dsp7.c).
#include <nds.h>

#include "spc7.h"
#include "ards_shared.h"

static volatile bool s_exit;

static void PowerButton(void) { s_exit = true; }
static void VBlank(void) { inputGetAndSend(); }

#ifdef ARDS7_PROFILE  // test builds: sample the interrupted ARM7 PC at 8 kHz
static void Sample(void)
{
    // The BIOS IRQ entry pushes r0-r3, r12, lr_irq at the top of the IRQ stack (0x0380FFC0).
    const uint32_t pc = *(volatile uint32_t *)0x0380FFBCu - 4u;
    volatile uint32_t *h = (volatile uint32_t *)(ARDS_SHARED_ARM7 + ARDS_PROF7_OFFSET);
    const uint32_t b = (pc - ARDS_PROF7_BASE) >> 2;
    if (b < ARDS_PROF7_BUCKETS) h[b]++; else h[ARDS_PROF7_BUCKETS]++;  // last slot: elsewhere
}
#endif

int main(void)
{
    enableSound();
    readUserSettings();
    ledBlink(0);
    touchInit();
    irqInit();
    fifoInit();
    installSoundFIFO();
    installSystemFIFO();
    setPowerButtonCB(PowerButton);
#ifndef ARDS7_PROFILE  // profile builds lend the RTC's timer 3 to the PC sampler
    initClockIRQTimer(3);
#endif
    irqSet(IRQ_VBLANK, VBlank);
    irqEnable(IRQ_VBLANK);

    TIMER_DATA(0) = 0; TIMER_DATA(1) = 0;  // Clock7: 523656 Hz, 32 bits
    TIMER_CR(1) = TIMER_ENABLE | TIMER_CASCADE;
    TIMER_CR(0) = TIMER_ENABLE | TIMER_DIV_64;

#ifdef ARDS7_PROFILE
    for (uint32_t i = 0; i <= ARDS_PROF7_BUCKETS; ++i) ((volatile uint32_t *)(ARDS_SHARED_ARM7 + ARDS_PROF7_OFFSET))[i] = 0;
    for (uint32_t i = 0; i < 0x10000u; ++i) ((volatile uint32_t *)(ARDS_SHARED_ARM7 + ARDS_DSPLOG_OFFSET))[i] = 0;
    timerStart(3, ClockDivider_1, TIMER_FREQ(8000), Sample);
#endif
    Spc7_Init();
#ifdef ARDS7_BENCH
    Spc7_Bench();
#endif
    timerStart(2, ClockDivider_64, TIMER_FREQ_64(1000), Dsp7_Tick);  // S-DSP -> DS channels
    while (!s_exit) {
        Spc7_Pump();
        const ArdsShared *sh = (const ArdsShared *)ARDS_SHARED_ARM7;
        if (sh->magic == ARDS_SHARED_MAGIC && sh->spc_live_ports)
            swiDelay(16);
        else
            swiWaitForVBlank();
    }
    return 0;
}
