/* What the game needs once, suddenly, and takes long to make: it is all made in
 * the background while the title opens and is shown. Whatever is asked for sooner is made on
 * the spot, so nothing is ever missing or late. */
#pragma once
#include <stdint.h>
#include "sounds.h"
enum { PLATE_W = 760, PLATE_H = 1600, STAMPS = 9, STAMP_W = 203, STAMP_H = 130, RACK_W = 280, RACK_H = 122, PICK_W = 125, PICK_H = 148, WORDS = 32 };
enum {
  A_PLATE,                   /* the title's two plates: base, then the ink that moves */
  A_SAMPLES = A_PLATE + 2,   /* the recorded sounds */
  A_ICONS,                   /* the gun rack, then the four choices of a perk */
  A_STAMPS = A_ICONS + 5,    /* bleed.js print() */
  A_LETTERS = A_STAMPS + STAMPS, /* the sheet the buttons' words are cut from */
  A_WORDS,                   /* buttons.js inscription() */
  A_SOUNDS = A_WORDS + WORDS,
  AHEAD = A_SOUNDS + SOUNDS
};
void ahead_open(void);        /* begins, with what the title wants */
int ahead_some(void);         /* makes the next thing; 0 = all is made or begun */
void *ahead_take(int item);   /* the caller frees it (samples: wa_buffer_drop); NULL = no memory */
const void *ahead_made(int item); /* NULL if it is not there yet: does not wait */
const void *ahead_see(int item); /* stays, to be seen again */
uint8_t *art_bytes(const char *name); /* host.c: a picture as straight RGBA; free it */
