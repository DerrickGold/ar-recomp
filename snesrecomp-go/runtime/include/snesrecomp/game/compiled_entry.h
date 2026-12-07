#ifndef SNESRECOMP_GAME_COMPILED_ENTRY_H
#define SNESRECOMP_GAME_COMPILED_ENTRY_H

/* Compiled-entry value type shared by generated wrappers, HLE hooks and the
 * public SPC upload context. Kept apart from generated_support.h so frontend
 * headers can name it without depending on watchdog or call-stack state. */

#include "snesrecomp/game/types.h"

/** Immutable facts passed by value from a compiled wrapper to its HLE hooks.
 * entry_pc24 is the original bank-qualified byte address. compiled_m/compiled_x
 * are 65816 mode bits: zero selects 16 bits, one selects 8 bits. These facts are
 * independent of live CPU widths/PC and are never saved CPU state. */
typedef struct RecompCompiledEntry {
  uint32 entry_pc24;
  uint8 compiled_m, compiled_x;
} RecompCompiledEntry;

#endif
