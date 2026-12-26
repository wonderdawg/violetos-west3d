/* The browser canvas calls Dead West makes. Offscreen paper is drawn by the
 * CPU; the visible canvas becomes GPU paint, in the same order. */
#pragma once
#include "regions.h"
#include "quickjs.h"
void canvas_init(JSContext *js, JSValueConst global);
/* A decoded picture as a canvas context: straight RGBA bytes. */
JSValue canvas_picture(JSContext *js, int w, int h, const uint8_t *rgba);
/* Straight RGBA ink whose alpha is scaled by how far t is past each pixel's time. */
JSValue canvas_reveal(JSContext *js, JSValueConst context, int w, int h, const uint32_t *ink, const float *when, double t, double edge);
void canvas_frame(void);      /* before the game draws */
int canvas_finish(int grey);  /* after: 1 = drew something, 0 = picture unchanged, -1 = did not fit */
const char *canvas_problem(void);
/* The engine's calls (west_calls.h) use these. */
uint32_t canvas_packet(uint8_t *memory, uint32_t at); /* the script is about to read this state */
void canvas_width(float width); /* of the script's view */
void canvas_field(void);      /* the field is about to be drawn: start its slowest pictures */
enum { WEST_EYES = 262144 };  /* the hunter's lit eyes, put in the unused part of the engine's stack */
uint32_t canvas_eyes(uint8_t *memory); /* how many pixels */
int canvas_ahead(uint8_t *memory); /* on the drawing thread, with an engine that is up to date: makes one tile of ground that may be wanted soon. 0 = none */
int canvas_first(uint8_t *memory);  /* the same, in the menus: one picture of the first view of a ride */
void canvas_coming(int soon, uint32_t seed); /* whether a ride of this seed may begin with the next touch: its first ground is made */
enum { WEST_SEED = 1096820, WEST_GROUND = 1097424, WEST_WAVE = 1099464, WEST_NIGHTMARE = 1099535 }; /* all that dirt_tile() reads; prepare.py checks */
/* For ahead.c, on any thread. */
void canvas_premultiply(uint32_t *px, int n);  /* straight RGBA to what a paper holds, in place */
/* widow.js puppet(): the title's plate and its moving ink from the 1140 x 2400 scan, which it uses up. */
void canvas_plate(uint32_t *base, uint32_t *ink, uint8_t *scan, int far);
enum { SHEET_W = 960, SHEET_H = 920 };
uint32_t *canvas_word(int index, const uint32_t *sheet); /* a word on a button */
void canvas_stamp(uint32_t *px, int index);    /* bleed.js print(), on clear paper */
#include "workers.h"
