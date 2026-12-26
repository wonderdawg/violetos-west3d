#pragma once
#include "../game-kit/paint/vg_paint.h"
/* Normally the whole picture is painted straight to the screen. While whiskey
 * bends the view, or a menu takes its colour, it is painted under, copied with
 * the change, and only what lies over the bent picture goes to the screen. */
enum { DRAWS = 42, UNDER_DRAWS = 28 /* of those */, D_COPY = DRAWS + VGP_STACKS, SHAPES = 32768, PRIMS = 20480, GROUPS = 2048 };
/* One pool of memory holds every picture, seen through images of several row
 * widths. A picture lies in the image whose rows are just wider than it. The
 * art is ink on paper: most pictures are exactly grey and need two bytes, light
 * and coverage; opaque ones need one. A row width costs what lies beside the
 * picture: the hunter, 390 wide as a ride opens, took 1.1 MB a frame on the
 * 1152, and the light, 111 wide, half as much again as here. */
enum { R_PRIMS, R_GROUPS, R_ORDER, R_FINISH, R_PICTURES };
#define WEST_IMAGES(X) /* width, bytes per pixel */ \
  X(384, 1) X(1152, 1) X(128, 2) X(256, 2) X(384, 2) X(512, 2) X(1152, 2) X(128, 4) X(384, 4) X(1152, 4)
#define X(w, b) +1
enum { IMAGES = 0 WEST_IMAGES(X), R_COUNT = R_PICTURES + IMAGES }; /* the painter knows VGP_IMAGES, 10 */
#undef X
enum { STRIPS = 100, SMALL_W = 384, SMALL_H = 800 /* room for the reduced copy: it has 377 x 800 */ };
extern const VgPaintLayout west_paint;
/* What the last pass does to the finished picture. */
typedef struct {
  float haze, width, height; /* opacity of the bent copy; size of the small copy it is taken from */
  float grey;                /* menus are shown without colour */
  float under[4], over[4];   /* a colour over all of the scene, before and after that: added, and what stays of the scene */
  float shift[STRIPS];       /* sideways offset of each 8-unit strip */
} Finish;
