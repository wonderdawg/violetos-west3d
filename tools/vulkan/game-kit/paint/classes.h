/* Which kinds of shape each class of draw record takes, for the scheduler and
 * the pipelines. The kinds are those of paint.glsl. */
#pragma once
#include <stdint.h>
enum { CAPSULE, BUTT, POLYGON, ELLIPSE, RING, RECT, RADIAL, SPRITE, MASK, POLYLINE, TILED, KINDS };
/* About how many ms a shape costs that covers the whole screen, on an Adreno 610
 * at 320 MHz, where an instruction is 0.11: a picture; a stroke; anything round;
 * a glow (GLOW in paint.glsl); an outline whose band has up to 4 edges, up to 8,
 * more. A shader loads all it could need before its first branch, so what is quick
 * in itself still costs more in a class for many kinds. */
typedef struct { char letter; uint32_t kinds; uint8_t edges; float picture, stroke, round, glow, outline[3]; } VgpClass; /* edges: see paint.glsl */
#define K(k) (1u << (k))
#define VGP_STROKES (K(CAPSULE) | K(BUTT))
#define VGP_ROUND (K(ELLIPSE) | K(RADIAL))
#define VGP_OUTLINES (K(POLYGON) | K(POLYLINE))
#define VGP_PICTURES (K(SPRITE) | K(MASK))
static const VgpClass vgp_classes[] = {
    {'A', K(KINDS) - 1, 0, 10, 13, 9, 9, {40, 60, 90}},
    {'P', K(SPRITE) | K(RECT), 0, 2.4f, 2.4f, 0, 0, {0}}, /* and only what plain.frag can draw */
    {'S', VGP_PICTURES, 0, 3, 0, 0, 0, {0}},
    {'K', VGP_STROKES, 0, 0, 7, 0, 0, {0}},
    {'U', VGP_STROKES | VGP_ROUND, 0, 0, 8, 6, 3.4f, {0}},
    {'W', VGP_STROKES | VGP_ROUND | VGP_PICTURES, 0, 8, 9, 6, 3.6f, {0}},
    {'L', VGP_STROKES | VGP_ROUND | VGP_OUTLINES, 4, 0, 10, 7, 4.2f, {12, -1, -1}},
    {'O', VGP_OUTLINES, 8, 0, 0, 0, 0, {20, 20, 60}},
    {'V', VGP_STROKES | VGP_ROUND | VGP_OUTLINES | K(RING) | K(RECT), 8, 0, 12, 9, 5.3f, {21, 21, 70}}};
#undef K
enum { VGP_CLASSES = sizeof vgp_classes / sizeof *vgp_classes };
/* Class of one record of a run. */
static inline unsigned vgp_class(const char *pattern, unsigned record, unsigned records) {
  unsigned n = 0;
  while (pattern && pattern[n]) n++;
  if (n && record + 1 < records) for (unsigned c = 0; c < VGP_CLASSES; c++) if (vgp_classes[c].letter == pattern[record % n]) return c;
  return 0;
}
/* The same with the first `under` records also serving an earlier pass: each part ends in A. */
static inline unsigned vgp_class_of(const char *pattern, unsigned record, unsigned records, unsigned under) {
  return record < under ? vgp_class(pattern, record, under) : vgp_class(pattern, record - under, records - under);
}
/* A record of the earlier pass has this in its first instance (which counts groups of 64 shapes). */
enum { VGP_EARLIER = 512 };
/* What each record of stacked pictures draws, see stack.glsl. */
static const uint8_t vgp_stacks[] = {7, 5, 1, 6, 4};
