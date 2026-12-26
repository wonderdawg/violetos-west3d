/* The sounds the script makes sample by sample (foley.js, throat.js, sound.js),
 * in C: written in script they stopped the game for 60 to 340 ms, each at its
 * first use. ahead.c makes them before they are needed. */
#pragma once
#include <stdint.h>
#include "../game-kit/audio/wa.h"
enum { THROATS = 7, MARKS = 8, TAKES = 3, SOUNDS = THROATS * TAKES + MARKS * TAKES * 2 };
WaBuffer *sounds_samples(void);               /* unpacks the recorded samples; NULL = could not */
/* The takes by number: the voices, then two for each gun. Any thread. */
unsigned sounds_frames(int i);
void sounds_make(int i, float *out);
/* The number of a take of n samples, or -1. sounds_throat() also moves the shared
 * random numbers on as the script's own loop would. */
int sounds_throat(const char *name, int take, unsigned n);
int sounds_mark(int slot, int shell, int take, unsigned n);
/* The sound's own random numbers (soundRandom in platform.js). */
void sounds_seed(uint32_t state);
double sounds_random(void);
void sounds_wind(float *out, unsigned n);     /* sound.js unlock(): n random numbers around 0 */
