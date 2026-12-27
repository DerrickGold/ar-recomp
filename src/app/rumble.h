#ifndef AR_APP_RUMBLE_H
#define AR_APP_RUMBLE_H

/* Increasing priority. A burst of lighter impacts must not interrupt damage. */
typedef enum {
  kRumble_None, kRumble_Arrow, kRumble_Miracle, kRumble_Strike, kRumble_Defeat,
  kRumble_Cast, kRumble_Lightning, kRumble_Quake, kRumble_AngelHurt,
  kRumble_Hurt, kRumble_HeavyHurt, kRumble_Death, kRumble_Count
} RumbleCue;

typedef struct {
  RumbleCue cue;
  int side; /* -1 left, 0 centered, +1 right */
} RumbleImpact;

#endif
