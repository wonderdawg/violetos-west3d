/* The script's loops over whole pictures, and one slow canvas call, in C. Each
 * gives exactly the bytes the original gives: the same doubles, added in the
 * same order, and stored as a Uint8ClampedArray stores them. */
#pragma once
#include <stdint.h>
/* widow.js puppet(): parts the title's plate, in straight RGBA, into its ground
 * and the ink that moves. far: the ridge, else the veil. */
void cut_plate(uint8_t *plate, uint8_t *ink, int far);
/* press.js engravings(): a panel's greys become the strength of one pale ink. */
void pale_ink(uint8_t *rgba, int n);
/* field.js quickArt(): recolours a gun; box is left, top, right and bottom of its ink. */
void gun_icon(uint8_t *rgba, int w, int h, int light, int box[4]);
/* field.js surface(): the same box around everything of alpha 16 or more; 0 = nothing. */
int body_box(const uint8_t *rgba, int w, int h, int box[4]);
/* ink.js grain(): fills the sheet and returns where its random numbers got to. */
uint32_t grain_sheet(uint8_t *rgba, int n, uint32_t seed);
/* As plutovg draws the w x h picture px, scaled, into the W x H paper `out` with
 * destination-out: v is its place and size there. 0 = not a case this handles. */
int rub_out(uint32_t *out, int W, int H, const uint32_t *px, int w, int h, const int ink[4], const float v[4], float alpha);
