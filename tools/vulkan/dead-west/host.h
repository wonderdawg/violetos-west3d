/* The game in its script engine. One thread owns all of this. */
#pragma once
#include <stdint.h>
#include "../game-kit/audio/wa.h"
typedef struct {
  double epoch;                                   /* wall clock at time 0, in ms */
  const char *(*read_prefs)(void);                /* NULL = none */
  void (*save_prefs)(const char *text);
  void (*sound_opened)(Wa *), (*sound_closed)(Wa *); /* the game's audio context */
  const char *extra;                              /* a test's own script, run after the platform */
} WestHost;
int west_open(const WestHost *host);              /* 0 = ready to run */
void west_touch(const char *kind, float x, float y); /* "down", "move", "up"; page units, 360 x 764 */
void west_blur(void);
void west_hide(int hidden);
/* One display refresh. 1 = new picture sealed into GPU data, 0 = unchanged, -1 = failed. */
int west_step(double now_ms);
/* Runs script text and returns its value as text, for tests. Free with west_free. */
char *west_eval(const char *script);
void west_free(char *);
