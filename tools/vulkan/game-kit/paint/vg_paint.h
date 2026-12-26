/* Ordered 2D painting on the GPU: anti-aliased ink, shapes, gradients and sprites.
 *
 * Everything draws in call order with premultiplied source-over (or additive)
 * blending, so painter-ordered canvas art keeps its exact layering. Shapes are evaluated per pixel, not uploaded as pictures.
 *
 * A primitive can be written every frame, or kept in a list and drawn again
 * with a new position, scale, rotation and opacity for a few bytes. */
#ifndef VIOLET_PAINT_H
#define VIOLET_PAINT_H
#include "../vg.h"

enum { VGP_QUADS = 4096 };            /* primitives per draw record */
enum { VGP_MAX_PRIMS = 1 << 18, VGP_MAX_GROUPS = 1 << 14 };

typedef struct { float a, b, c, d, e, f; } VgpMatrix; /* x' = a x + c y + e, y' = b x + d y + f */

/* 48 bytes, matching paint.vert. */
typedef struct { float p[6]; uint32_t kind, color, extra[4]; } VgPrim;
typedef struct { VgpMatrix m; float alpha, pad; float clip[4]; } VgGroup;

/* The game places three arena regions and gives the painter a run of draw
 * records and VGP_QUADS * 6 entries of the shared index range. */
typedef struct {
  unsigned prims, groups, order;      /* region numbers */
  uint32_t kept;                      /* primitives reserved for lists, at the front */
  unsigned first_draw, draws;         /* draw records */
  uint32_t first_index;
  /* One small shader a class of shape is several times faster than one for all.
   * Each letter is a record's class, repeated over the records; the last record
   * takes anything. Shapes that do not touch may change places, so few records
   * are needed. "PWV" suits canvas art; put an A in it if much is clipped.
   *   P pictures and fills on whole pixels, untinted   S pictures
   *   K strokes   U strokes, ellipses, radials         W all of these
   *   O outlines and bent strokes                      V all but pictures   A anything
   *   L outlines of few edges, strokes, round shapes: beside V, which takes any outline */
  const char *pattern;
  unsigned under; /* 0, or how many of the records, the first ones, an earlier pass gets in frames with vgp_over. At most 32768 shapes then */
  /* Set `stacked` if a scene lies on one opaque grey picture (or several side by
   * side) and has coloured light, grey grain or both over all of it. Give the
   * images that hold them. Where nothing else is drawn between those pictures,
   * they become one. Takes VGP_STACKS more records after `draws`. */
  int stacked;
  uint8_t ground, light, grain;
} VgPaintLayout;
enum { VGP_STACKS = 5 };
/* The region of primitives is storage, or a picture of VK_FORMAT_R32G32B32A32_UINT,
 * VGP_PRIM_WIDTH wide without gaps between its rows, which the GPU reads faster. */
enum { VGP_PRIM_WIDTH = 1024 };
#define VGP_PRIM_BYTES(n) ((n) * 48u)
#define VGP_GROUP_BYTES(n) ((n) * 48u)
#define VGP_ORDER_BYTES(shapes) ((shapes) * 4u) /* at most 65536 */

void vgp_open(const VgPaintLayout *layout);
void vgp_begin(void);                 /* start a frame */
/* All shapes so far belong to the earlier pass, the rest go over it. Without
 * this call the earlier pass stays empty and all records serve the later one. */
void vgp_over(void);
/* If the last shape before vgp_over, or the first after it, is one colour over the
 * whole target, takes it out for the game's own copy between the passes to draw:
 * what it adds to each colour, and in [3] what stays of the picture. Else returns 0. */
int vgp_veil(int over, float rgba[4]);
/* Finish the frame. Returns the number of shapes that did not fit: must be 0. */
unsigned vgp_end(void);
typedef struct { uint32_t shapes, frame_prims, kept_prims, groups; } VgPaintStats;
VgPaintStats vgp_stats(void);

/* State, as in a 2D canvas. */
void vgp_save(void);
void vgp_restore(void);
void vgp_translate(float x, float y);
void vgp_scale(float x, float y);
void vgp_rotate(float radians);
void vgp_transform(VgpMatrix m);
void vgp_set_matrix(VgpMatrix m);
VgpMatrix vgp_matrix(void);
void vgp_alpha(float alpha);          /* replaces the current opacity */
void vgp_additive(int on);
void vgp_clip(float x0, float y0, float x1, float y1); /* target pixels */

void vgp_even_odd(int on);            /* fill rule; nonzero is the canvas default */

/* Colours are 0xAARRGGBB, not premultiplied. Units are the current matrix's. */
void vgp_line(uint32_t color, float width, float x0, float y0, float x1, float y1);           /* round ends */
void vgp_butt(uint32_t color, float width0, float width1, float x0, float y0, float x1, float y1); /* flat ends, tapered */
void vgp_polyline(uint32_t color, float width, const float *xy, unsigned points, int closed); /* one opacity across joints */
void vgp_polygon(uint32_t color, const float *xy, unsigned points);
void vgp_ellipse(uint32_t color, float x, float y, float rx, float ry, float rotation);
void vgp_ring(uint32_t color, float width, float x, float y, float rx, float ry, float rotation);
void vgp_rect(uint32_t color, float x, float y, float w, float h);
void vgp_vertical(uint32_t top, uint32_t bottom, float x, float y, float w, float h);
/* Up to four stops at 0, t1, t2 and 1, drawn as the square around the circle. */
void vgp_radial(float x, float y, float r, uint32_t c0, float t1, uint32_t c1, float t2, uint32_t c2, uint32_t c3);
/* A rectangle of an image, in texels: image 0 to 9 (premultiplied RGBA, or a
 * vg_grey_view) or VGP_MASK (single channel). Sampling stays inside the rectangle. */
enum { VGP_IMAGES = 10, VGP_MASK = 10 };
void vgp_sprite(unsigned image, uint32_t tint, float x, float y, float w, float h, float u0, float v0, float u1, float v1);
/* 0-255 of blue added to the next sprites, which must be opaque. */
void vgp_blue(unsigned levels);
/* 1 = the next sprites have a border on their sheet: one texel around the cell
 * that repeats its edge, or more of the same picture. Saves a clamp per pixel. */
void vgp_bordered(int on);
/* Fill a rectangle with a repeating cell. One texel is one current unit and the
 * pattern starts at the origin. The cell needs a one-texel border around it
 * holding the texels from the opposite side. */
void vgp_tiled(unsigned image, uint32_t tint, float x, float y, float w, float h, float cell_x, float cell_y, float cell_w, float cell_h);

/* Paths: curves are flattened to within a tenth of a pixel. */
void vgp_path(void);
void vgp_move(float x, float y);
void vgp_to(float x, float y);
void vgp_quad(float cx, float cy, float x, float y);
void vgp_cubic(float ax, float ay, float bx, float by, float x, float y);
void vgp_arc(float x, float y, float rx, float ry, float rotation, float from, float to);
void vgp_close(void);
void vgp_fill(uint32_t color);
void vgp_stroke(uint32_t color, float width);

/* Kept lists. Record once in local units, then draw as often as needed. */
typedef struct { uint32_t first, count; } VgpList;
int vgp_list_begin(uint32_t most);    /* reserve; -1 when kept memory is full */
VgpList vgp_list_end(void);           /* gives back what was not used */
void vgp_list_free(VgpList list);
void vgp_list(VgpList list);          /* draw with the current matrix and opacity */
#endif
