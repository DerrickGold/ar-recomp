#ifndef AR_ACTRAISER_RUMBLE_H
#define AR_ACTRAISER_RUMBLE_H

#include <stdint.h>
#include "app/rumble.h"

/* Observe native events only inside a live emulation tick. */
void ActRaiserRumble_Begin(const uint8_t *ram);
void ActRaiserRumble_AttackTest(uint16_t victim, uint16_t attacker);
void ActRaiserRumble_Contact(uint16_t source, uint16_t player);
void ActRaiserRumble_Arrow(void);
RumbleImpact ActRaiserRumble_End(void);

#endif
