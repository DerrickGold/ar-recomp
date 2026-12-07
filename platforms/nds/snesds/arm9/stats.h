#pragma once
#include <nds.h>
// Bottom-screen hardware metrics (stats.c). On by default; -DARDS_STATS=0 turns them off.
#ifndef ARDS_STATS
#define ARDS_STATS 1
#endif

#if ARDS_STATS
// Once per SNES frame with its busy ArdsClock ticks; redraws about twice a second.
void ArdsStats_Frame(u32 busy_ticks);
// After consoleDemoInit: splits the console into the panel and a 2-row log window.
void ArdsStats_Init(PrintConsole *log, const char *title);
#else
static inline void ArdsStats_Frame(u32 busy_ticks) { (void)busy_ticks; }
static inline void ArdsStats_Init(PrintConsole *log, const char *title) { (void)log; (void)title; }
#endif
