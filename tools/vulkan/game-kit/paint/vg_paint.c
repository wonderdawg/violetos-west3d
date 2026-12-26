#include "vg_paint.h"
#include "classes.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_STATES = 64, MAX_POINTS = 4096, MAX_FREE = 4096 };
_Static_assert(sizeof(VgPrim) == 48 && sizeof(VgGroup) == 48, "GPU layout");

typedef struct { VgpMatrix m; float alpha; float clip[4]; int additive; } State;
enum { FREE = 0x1000, /* a picture sampled without a clamp: nothing near its cell can show */
       IN_PIXELS = 0x2000, /* an outline whose points and box are target pixels */
       GLOW = 0x4000, /* a radial of one grey (paint.glsl) */
       TINTED = 0x1000000, TILTED = 0x2000000 }; /* a picture with a colour over it (paint.glsl) */
static VgPaintLayout L;
static State state[MAX_STATES];
static unsigned depth;
static VgPrim *prims;
static VgGroup *groups;
static uint32_t *order;
static uint32_t frame_first, frame_count, frame_most, group_count, group_most, order_most;
static int group_stale;
static unsigned lost;
/* While a list is being recorded, shapes go to kept memory in local units. */
static int listing;
static uint32_t list_first, list_count, list_most;
static VgpList gaps[MAX_FREE];
static unsigned gap_count;
static uint32_t kept_used;
/* Kept entries that hold outline points rather than a shape. */
static uint8_t is_points[VGP_MAX_PRIMS];
static int even_odd;
/* The frame's shapes in drawing order, and whether plain.frag can draw each: 2 = only
 * it and class A. Group 0 is the identity and group 1 holds what stack.glsl reads. */
enum { MAX_ORDER = 65536, STEP = 64, FIRST_GROUP = 2 };
static uint32_t ordered; /* how much of the order this frame has filled */
static uint32_t sequence[MAX_ORDER];
static uint8_t is_plain[MAX_ORDER], record[MAX_ORDER];
static uint32_t sequence_count, over_at;
static uint32_t backdrop_at = ~0u; /* see fills() */
static VgPrim *backdrop;
static int is_split;

static const VgpMatrix identity = {1, 0, 0, 1, 0, 0};

static void prepare(void);
void vgp_open(const VgPaintLayout *layout) {
  L = *layout;
  prims = vg_region(L.prims);
  groups = vg_region(L.groups);
  order = vg_region(L.order);
  frame_first = L.kept;
  frame_most = vg_regions[L.prims].bytes / 48 - L.kept;
  if (frame_most > VGP_MAX_PRIMS - L.kept) frame_most = VGP_MAX_PRIMS - L.kept;
  group_most = vg_regions[L.groups].bytes / 48;
  if (group_most > VGP_MAX_GROUPS) group_most = VGP_MAX_GROUPS;
  order_most = vg_regions[L.order].bytes / 4;
  if (order_most > MAX_ORDER) order_most = MAX_ORDER;
  if (L.under && order_most > VGP_EARLIER * STEP) order_most = VGP_EARLIER * STEP;
  gaps[0] = (VgpList){0, L.kept};
  gap_count = L.kept ? 1 : 0;
  kept_used = 0;
  groups[0] = (VgGroup){.m = identity, .alpha = 1};
  vg_region_dirty(L.groups, 0, sizeof *groups);
  prepare();
  uint16_t *ix = (uint16_t *)vg_range(VG_INDEX) + L.first_index;
  for (unsigned q = 0; q < VGP_QUADS; q++) {
    static const uint8_t corner[6] = {0, 1, 2, 2, 1, 3};
    for (unsigned k = 0; k < 6; k++) ix[q * 6 + k] = (uint16_t)(q * 4 + corner[k]);
  }
  vg_dirty(VG_INDEX, L.first_index * 2, VGP_QUADS * 12);
}

void vgp_begin(void) {
  depth = 0;
  state[0] = (State){identity, 1, {0, 0, 0, 0}, 0};
  frame_count = sequence_count = over_at = lost = 0;
  backdrop_at = ~0u;
  group_count = FIRST_GROUP;
  group_stale = 1;
  even_odd = is_split = 0;
}
void vgp_over(void) { over_at = sequence_count; is_split = 1; }
int vgp_veil(int over, float rgba[4]) {
  uint32_t at = over ? over_at : over_at - 1;
  if (!is_split || at >= sequence_count || !is_plain[at]) return 0;
  VgPrim *p = &prims[sequence[at] & 0x3ffff];
  if ((p->kind & 255) != RECT || p->kind >> 31 || p->p[0] > 0 || p->p[1] > 0 || p->p[2] < VG_W || p->p[3] < VG_H) return 0;
  float a = (float)(p->color >> 24) / 255.f * p->p[4];
  for (int i = 0; i < 3; i++) rgba[i] = (float)(p->color >> (16 - 8 * i) & 255) / 255.f * a;
  rgba[3] = 1 - a;
  p->p[2] = p->p[0]; /* nothing left to draw */
  return 1;
}

/* ---- Where shapes are ---- */
/* A coarse grid of cells of about 16 x 16 pixels. Its lines move by up to half a
 * cell to the sides of the largest pictures, so that these cover whole cells. */
enum { TILE = 16, ACROSS = (VG_W + TILE - 1) / TILE, DOWN = (VG_H + TILE - 1) / TILE };
static uint16_t line_x[ACROSS + 1], line_y[DOWN + 1];
static uint8_t column[VG_W + 1], row[VG_H + 1]; /* of each pixel */
static void grid(uint16_t *line, uint8_t *cell, int cells, int size) {
  for (int i = 0; i < cells; i++) memset(cell + line[i], i, (size_t)(line[i + 1] - line[i]));
  cell[size] = (uint8_t)(cells - 1);
}
/* The first pixel whose middle is right of or below a side. */
static int pixel_at(float side, int size) { return (int)fminf(fmaxf(ceilf(side - .5f), 0), (float)size); }
static void move_line(uint16_t *line, int cells, int size, float side) {
  int at = pixel_at(side, size), i = (at + TILE / 2) / TILE;
  if (i > 0 && i < cells && line[i] == i * TILE) line[i] = (uint16_t)at;
}
typedef struct { uint8_t x0, y0, x1, y1, kind, form, visible; float area; } Spot; /* form: see Plan */
static Spot spots[MAX_ORDER];
/* The pixels a shape can touch, never fewer than paint.vert makes it cover. */
static void locate(Spot *o, uint32_t entry, int plain) {
  const VgPrim *p = &prims[entry & 0x3ffff];
  const VgGroup *g = &groups[entry >> 18];
  const float *P = p->p;
  uint32_t kind = p->kind & 255;
  int pixels = (p->kind & IN_PIXELS) != 0;
  VgpMatrix m = pixels ? identity : g->m;
  float x, y, w, h, r = 0, scale = pixels ? 1 : sqrtf(fabsf(m.a * m.d - m.b * m.c));
  if (p->kind & TILTED) {
    x = P[0] + (P[2] + P[4]) * .5f; y = P[1] + (P[3] + P[5]) * .5f;
    w = (fabsf(P[2]) + fabsf(P[4])) * .5f; h = (fabsf(P[3]) + fabsf(P[5])) * .5f;
  } else if (pixels && (kind == POLYGON || kind == POLYLINE || kind == SPRITE || kind == RECT)) {
    x = (P[0] + P[2]) * .5f; y = (P[1] + P[3]) * .5f; w = (P[2] - P[0]) * .5f; h = (P[3] - P[1]) * .5f;
  } else if (kind == CAPSULE || kind == BUTT) {
    float x0 = m.a * P[0] + m.c * P[1], y0 = m.b * P[0] + m.d * P[1], x1 = m.a * P[2] + m.c * P[3], y1 = m.b * P[2] + m.d * P[3];
    r = fmaxf(P[4], P[5]) * scale + 1.5f;
    x = (x0 + x1) * .5f; y = (y0 + y1) * .5f;
    w = fabsf(x1 - x0) * .5f + r * 1.5f; h = fabsf(y1 - y0) * .5f + r * 1.5f;
  } else if (kind == POLYGON || kind == POLYLINE) {
    if (kind == POLYLINE) memcpy(&r, &p->extra[2], 4);
    float cx = (P[0] + P[2]) * .5f, cy = (P[1] + P[3]) * .5f, hx = (P[2] - P[0]) * .5f + r, hy = (P[3] - P[1]) * .5f + r;
    x = m.a * cx + m.c * cy; y = m.b * cx + m.d * cy;
    w = fabsf(m.a) * hx + fabsf(m.c) * hy + 3; h = fabsf(m.b) * hx + fabsf(m.d) * hy + 3;
  } else {
    if (kind == RING) memcpy(&r, &p->extra[0], 4);
    r = kind == RADIAL || kind >= SPRITE ? 0 : (r * scale + 1.5f) * 1.5f;
    x = m.a * P[0] + m.c * P[1]; y = m.b * P[0] + m.d * P[1];
    w = fabsf(m.a * P[2] + m.c * P[3]) + fabsf(m.a * P[4] + m.c * P[5]) + r;
    h = fabsf(m.b * P[2] + m.d * P[3]) + fabsf(m.b * P[4] + m.d * P[5]) + r;
  }
  x += m.e; y += m.f;
  float x0 = fmaxf(x - w, 0), y0 = fmaxf(y - h, 0), x1 = fminf(x + w, VG_W), y1 = fminf(y + h, VG_H);
  o->visible = x0 < x1 && y0 < y1;
  if (!o->visible) return;
  o->x0 = column[(int)x0]; o->y0 = row[(int)y0]; o->x1 = column[(int)x1]; o->y1 = row[(int)y1];
  o->area = (x1 - x0) * (y1 - y0) + 8;
  if (kind == CAPSULE || kind == BUTT) o->area = fminf(o->area, (hypotf(P[2] - P[0], P[3] - P[1]) * scale + 2 * r) * 2 * r);
  o->area /= VG_W * VG_H;
  int outline = kind == POLYGON || kind == POLYLINE;
  /* Only class A clips, turns outlines or fills them by the even-odd rule. */
  o->kind = (uint8_t)(g->clip[2] > 0 || (outline && (!pixels || p->kind & 0x400)) ? KINDS : kind);
  o->form = (uint8_t)(outline ? (p->extra[1] > 4) + (p->extra[1] > 8) : plain);
}

/* ---- Pictures over everything ---- */
/* A stacked scene has whole-target pictures that nothing separates on most cells:
 * draw those as one, and each picture by itself only on the other cells. */
enum { GROUND = 2 /* in vgp_stacks */, MAX_WIDE = 64, TOUCHED = 8 };
typedef struct { uint32_t at, prim; int stage; float box[4]; int x0, y0, x1, y1; } Wide; /* at: in sequence; cells, the last ones too */
typedef struct { uint8_t state, of[3]; } Cell; /* 1 << stage: its pictures since the last other shape */
static uint32_t stacked[VGP_STACKS]; /* how many */
static uint32_t stack_entries[VGP_STACKS][2 * ACROSS * DOWN];
static float strength_of(const VgPrim *p) { float f; memcpy(&f, &p->color, 4); return f; }
static int stage_of(uint32_t i) {
  const VgPrim *p = &prims[sequence[i] & 0x3ffff];
  if (!is_plain[i] || (p->kind & 255) != SPRITE || p->kind & TILTED) return -1;
  unsigned image = p->kind >> 8 & 15;
  int dyed = (p->kind & TINTED) != 0, blue_ = (p->kind >> 16 & 255) != 0;
  if (image == L.ground && !dyed && strength_of(p) >= 1) return 0;
  return image == L.light && !blue_ ? 1 : image == L.grain && !dyed && !blue_ ? 2 : -1;
}
static int same_paint(const VgPrim *a, const VgPrim *b) { return a->color == b->color && a->kind == b->kind && !memcmp(a->p + 4, b->p + 4, 8); }
static void stack_draw(int which, float x0, float y0, float x1, float y1, const uint32_t *of) {
  if (frame_count == frame_most || stacked[which] == VGP_QUADS) { lost++; return; }
  VgPrim *p = &prims[frame_first + frame_count];
  *p = (VgPrim){{x0, y0, x1, y1}, IN_PIXELS | SPRITE, 0, {of[0], of[1], of[2]}};
  stack_entries[which][stacked[which]++] = frame_first + frame_count++;
}
/* Every rectangle of cells with the same nonzero key, as few as is easy. */
typedef void (*Found)(const Wide *w, uint32_t key, int x0, int y0, int x1, int y1);
static uint32_t keys[DOWN][ACROSS];
static void rectangles(const Wide *w, Found found) {
  for (int y = w->y0; y <= w->y1; y++) for (int x = w->x0; x <= w->x1; x++) {
    uint32_t key = keys[y][x];
    if (!key) continue;
    int to = x + 1, end = y + 1;
    while (to <= w->x1 && keys[y][to] == key) to++;
    for (int same = 1; same && end <= w->y1; end += same) for (int i = x; i < to && same; i++) same = keys[end][i] == key;
    for (int j = y; j < end; j++) memset(&keys[j][x], 0, (size_t)(to - x) * 4);
    found(w, key, x, y, to, end);
    x = to - 1;
  }
}
static Wide wide[MAX_WIDE];
static void joined(const Wide *w, uint32_t key, int x0, int y0, int x1, int y1) {
  uint32_t mask = key >> 24, of[3];
  (void)w;
  for (int k = 0; k < 3; k++) of[k] = mask >> k & 1 ? wide[key >> (8 * k) & 255].prim : 0;
  for (int i = 0; i < VGP_STACKS; i++) if (vgp_stacks[i] == mask) stack_draw(i, line_x[x0], line_y[y0], line_x[x1], line_y[y1], of);
}
static float part_box[4]; /* a rectangle of cells, no larger than the picture */
static void part_of(const Wide *w, int x0, int y0, int x1, int y1) {
  part_box[0] = fmaxf(w->box[0], line_x[x0]); part_box[1] = fmaxf(w->box[1], line_y[y0]);
  part_box[2] = fminf(w->box[2], line_x[x1]); part_box[3] = fminf(w->box[3], line_y[y1]);
}
static void alone(const Wide *w, uint32_t key, int x0, int y0, int x1, int y1) {
  (void)key;
  part_of(w, x0, y0, x1, y1);
  stack_draw(GROUND, part_box[0], part_box[1], part_box[2], part_box[3], (uint32_t[]){w->prim, 0, 0});
}
static uint32_t later[MAX_ORDER], later_count;
static uint8_t later_plain[MAX_ORDER];
static Spot later_spots[MAX_ORDER];
static void apart(const Wide *w, uint32_t key, int x0, int y0, int x1, int y1) {
  (void)key;
  if (frame_count == frame_most || later_count == MAX_ORDER) { lost++; return; }
  VgPrim *p = &prims[frame_first + frame_count];
  float cell[4];
  part_of(w, x0, y0, x1, y1);
  *p = prims[w->prim];
  memcpy(cell, p->extra, 16);
  for (int i = 0; i < 4; i++) {
    float from = w->box[i & 1], size = w->box[2 + (i & 1)] - from, at = cell[i & 1] + (cell[2 + (i & 1)] - cell[i & 1]) * ((part_box[i] - from) / size);
    p->p[i] = part_box[i];
    memcpy(&p->extra[i], &at, 4);
  }
  later[later_count] = frame_first + frame_count++;
  later_plain[later_count++] = is_plain[w->at];
}
/* The ground of a turned view: it lies under everything, and joins with nothing. */
static uint32_t turned;
static uint32_t find_turned(void) {
  uint32_t n = 0, most = is_split ? over_at : sequence_count;
  const VgPrim *first = &prims[sequence[0] & 0x3ffff];
  for (; L.stacked && n < most; n++) {
    const VgPrim *p = &prims[sequence[n] & 0x3ffff];
    if (!is_plain[n] || (p->kind & (255 | TILTED | TINTED)) != (SPRITE | TILTED) || (p->kind >> 8 & 15) != L.ground || strength_of(p) < 1 || p->kind != first->kind) break;
  }
  return n;
}
/* Before the shapes are located: the pictures, and the grid with lines at their sides. */
static int find_wide(uint32_t from) {
  int kept = 0;
  float most[3] = {0};
  const VgPrim *paint[3] = {NULL}; /* of the largest: the shader has only one for each stage */
  for (int i = 0; i <= ACROSS; i++) line_x[i] = (uint16_t)(i < ACROSS ? i * TILE : VG_W);
  for (int i = 0; i <= DOWN; i++) line_y[i] = (uint16_t)(i < DOWN ? i * TILE : VG_H);
  for (int collect = 0; collect < 2; collect++) for (uint32_t i = from; L.stacked && i < sequence_count && kept < MAX_WIDE; i++) {
    int stage = stage_of(i);
    if (stage < 0 || (from && stage < 2)) continue; /* over an earlier pass: the grain */
    const VgPrim *p = &prims[sequence[i] & 0x3ffff];
    float w = fminf(p->p[2], VG_W) - fmaxf(p->p[0], 0), h = fminf(p->p[3], VG_H) - fmaxf(p->p[1], 0);
    if (w <= 0 || h <= 0) continue;
    if (!collect && w * h > most[stage]) { most[stage] = w * h; paint[stage] = p; }
    if (collect && same_paint(p, paint[stage])) wide[kept++] = (Wide){.at = i, .prim = sequence[i] & 0x3ffff, .stage = stage, .box = {p->p[0], p->p[1], p->p[2], p->p[3]}};
  }
  for (int i = 0; i < kept; i++) for (int k = 0; k < 4; k++) move_line(k & 1 ? line_y : line_x, k & 1 ? DOWN : ACROSS, k & 1 ? VG_H : VG_W, wide[i].box[k]);
  grid(line_x, column, ACROSS, VG_W);
  grid(line_y, row, DOWN, VG_H);
  if (turned) paint[0] = &prims[sequence[0] & 0x3ffff];
  if (kept || turned) {
    float all[12] = {0};
    if (paint[0]) all[6] = (float)(paint[0]->kind >> 16 & 255) / 255.f;
    if (paint[1]) {
      float over = paint[1]->kind & TINTED ? paint[1]->p[4] : 0;
      uint32_t c;
      memcpy(&c, &paint[1]->p[5], 4);
      for (int k = 0; k < 3; k++) all[k] = over * (float)(c >> (16 - 8 * k) & 255) / 255.f;
      all[3] = over;
      all[4] = strength_of(paint[1]) * (1 - over);
    }
    if (paint[2]) all[5] = strength_of(paint[2]);
    memcpy(&groups[1], all, sizeof all);
  }
  return kept;
}
/* After: replaces the pictures in the sequence by what is left of them. */
static void join(int wides, uint32_t first) {
  static Cell cells[DOWN][ACROSS];
  memset(cells, 0, sizeof cells);
  const Wide everywhere = {.x1 = ACROSS - 1, .y1 = DOWN - 1};
  for (uint32_t i = first, k = 0; i < sequence_count; i++) {
    if (k < (uint32_t)wides && wide[k].at == i) {
      Wide *w = &wide[k];
      uint8_t bit = (uint8_t)(1 << w->stage), n = (uint8_t)k++;
      int x0 = pixel_at(w->box[0], VG_W), y0 = pixel_at(w->box[1], VG_H), x1 = pixel_at(w->box[2], VG_W), y1 = pixel_at(w->box[3], VG_H), touched = 0;
      w->x1 = -1;
      if (x0 >= x1 || y0 >= y1) continue; /* between pixels: nothing to draw */
      w->x0 = column[x0]; w->y0 = row[y0]; w->x1 = column[x1 - 1]; w->y1 = row[y1 - 1];
      if (!w->stage) for (int y = w->y0; y <= w->y1; y++) for (int x = w->x0; x <= w->x1; x++) touched |= cells[y][x].state & TOUCHED;
      if (touched) w->stage = 3; /* ground over something: any other shape */
      for (int y = w->y0; y <= w->y1; y++) for (int x = w->x0; x <= w->x1; x++) {
        Cell *c = &cells[y][x];
        int whole = w->stage < 3 && line_x[x] >= x0 && line_x[x + 1] <= x1 && line_y[y] >= y0 && line_y[y + 1] <= y1;
        uint8_t was = w->stage ? c->state | TOUCHED : c->state;
        if (!whole) { c->state = was & TOUCHED; continue; }
        c->state = (uint8_t)((!w->stage || was & 7 & ~(bit - 1) ? was & TOUCHED : was) | bit);
        c->of[w->stage] = n;
      }
      continue;
    }
    const Spot *s = &spots[i];
    if (s->visible) for (int y = s->y0; y <= s->y1; y++) for (int x = s->x0; x <= s->x1; x++) cells[y][x].state = TOUCHED;
  }
  /* With 1, all the cell shows. Otherwise over whatever is there. */
#define DRAWN(c) ((c)->state & 4 ? (c)->state & 7 : 0)
  for (int y = 0; y < DOWN; y++) for (int x = 0; x < ACROSS; x++) {
    const Cell *c = &cells[y][x];
    uint32_t mask = DRAWN(c);
    keys[y][x] = mask ? mask << 24 | (mask & 1 ? c->of[0] : 0u) | (mask & 2 ? c->of[1] : 0u) << 8 | (uint32_t)c->of[2] << 16 : 0;
  }
  rectangles(&everywhere, joined);
  later_count = 0;
  for (uint32_t i = first, k = 0; i < sequence_count; i++) {
    if (k == (uint32_t)wides || wide[k].at != i) {
      if (later_count == MAX_ORDER) { lost++; return; }
      later_spots[later_count] = spots[i]; later_plain[later_count] = is_plain[i]; later[later_count++] = sequence[i];
      continue;
    }
    const Wide *w = &wide[k];
    uint32_t from = later_count;
    for (int y = w->y0; y <= w->y1; y++) for (int x = w->x0; x <= w->x1; x++) {
      const Cell *c = &cells[y][x];
      int mask = DRAWN(c);
      keys[y][x] = mask & 1 || (w->stage < 3 && mask >> w->stage & 1 && c->of[w->stage] == k) ? 0 : 1;
    }
    k++;
    if (w->x1 >= 0) rectangles(w, w->stage ? apart : alone);
    for (; from < later_count; from++) locate(&later_spots[from], later[from], later_plain[from]);
  }
  if (later_count > MAX_ORDER - first) { lost += later_count - (MAX_ORDER - first); later_count = MAX_ORDER - first; }
  sequence_count = first + later_count;
  memcpy(sequence + first, later, later_count * sizeof *later);
  memcpy(is_plain + first, later_plain, later_count);
  memcpy(spots + first, later_spots, later_count * sizeof *spots);
}
static void put_stacks(uint32_t at) {
  for (uint32_t i = 0; i < turned; i++) {
    if (stacked[GROUND] == VGP_QUADS) { lost++; break; }
    stack_entries[GROUND][stacked[GROUND]++] = sequence[i];
  }
  for (unsigned i = 0; i < VGP_STACKS; i++) {
    unsigned n = stacked[i];
    at = (at + STEP - 1) & ~(STEP - 1u);
    if (at + n > order_most) { lost += n; n = 0; }
    vg_set_draw(L.first_draw + L.draws + i, L.first_index, n * 6, n ? at / STEP + (is_split && vgp_stacks[i] & 1 ? VGP_EARLIER : 0) : 0, 1);
    memcpy(order + at, stack_entries[i], n * 4);
    ordered = n ? at + n : ordered;
    at += n;
  }
}

/* ---- Which record draws what ---- */
/* Records run in order, so a shape may go to any record not before those of the
 * shapes under it. The grid holds the last record used on each cell. Going
 * further than needed for a cheaper shader pushes later shapes back, and records
 * run out, so each skipped one has a price, which follows the picture. */
static const float prices[] = {.0001f, .0003f, .001f, .003f, .01f, .03f, .1f, 1};
enum { PRICES = sizeof prices / sizeof *prices };
typedef struct { unsigned records, chosen, turn; float last; uint8_t class_of[VG_DRAWS]; float cost[VG_DRAWS][KINDS + 1][3]; } Plan; /* cost: by kind and form. Form: whether plain, or how many edges */
static Plan plans[3]; /* all records; those of the earlier pass; the others */
static void plan(Plan *p, unsigned first, unsigned records) {
  *p = (Plan){.records = records, .chosen = PRICES / 2};
  for (unsigned d = 0; d < records; d++) {
    const VgpClass *c = &vgp_classes[p->class_of[d] = (uint8_t)vgp_class_of(L.pattern, first + d, L.draws, L.under)];
    for (unsigned k = 0; k <= KINDS; k++) for (unsigned form = 0; form < 3; form++) {
      int outline = k == POLYGON || k == POLYLINE, takes = c->letter == 'A' || (k < KINDS && c->kinds >> k & 1 && (outline || (c->letter == 'P' ? form > 0 : k == RADIAL || !form)));
      p->cost[d][k][form] = !takes ? -1 : k == SPRITE || k == MASK || k == TILED ? c->picture : outline ? c->outline[form] : k == CAPSULE || k == BUTT || k == RECT ? c->stroke : k == RADIAL && form ? c->glow : c->round;
    }
  }
}
static void prepare(void) { plan(&plans[0], 0, L.draws); plan(&plans[1], 0, L.under); plan(&plans[2], L.under, L.draws - L.under); }
/* Gives shapes from..to records at one price. Returns the frame's cost. */
static float assign(const Plan *p, uint32_t from, uint32_t to, float price, uint8_t *out, uint32_t *count, unsigned *missed) {
  static uint8_t used[DOWN][(ACROSS + 15) & ~15]; /* by cell */
  float total = 0;
  memset(used, 0, sizeof used);
  memset(count, 0, p->records * sizeof *count);
  *missed = 0;
  for (uint32_t i = from; i < to; i++) {
    const Spot *s = &spots[i];
    if (!s->visible) { out[i] = 255; continue; }
    unsigned after = 0, wide = s->x1 - s->x0 + 1u;
    for (unsigned y = s->y0; y <= s->y1; y++) {
      const uint8_t *cell = &used[y][s->x0];
      uint8_t most = 0;
      for (unsigned x = 0; x < wide; x++) most = cell[x] > most ? cell[x] : most;
      after = most > after ? most : after;
    }
    unsigned best = 255;
    float least = 1e9f, spent = 0;
    for (unsigned d = after; d < p->records; d++) {
      float skipped = (float)(d - after) * price, c = p->cost[d][s->kind][s->form];
      if (skipped >= least) break;
      if (c < 0 || count[d] == VGP_QUADS) continue;
      c *= s->area;
      if (c + skipped < least) { least = c + skipped; spent = c; best = d; }
    }
    out[i] = (uint8_t)best;
    if (best == 255) { ++*missed; total += 100; continue; }
    count[best]++;
    total += spent;
    for (unsigned y = s->y0; y <= s->y1; y++) memset(&used[y][s->x0], (int)best, wide);
  }
  return total;
}
static uint32_t schedule(Plan *p, unsigned first, uint32_t from, uint32_t to, uint32_t at, unsigned earlier) {
  static uint8_t other[MAX_ORDER];
  uint32_t count[VG_DRAWS], count2[VG_DRAWS], start[VG_DRAWS];
  unsigned missed, missed2;
  float cost = assign(p, from, to, prices[p->chosen], record, count, &missed);
  /* One neighbouring price a frame; all of them when the picture changes. */
  int all = missed || cost > p->last * 1.3f, step = p->turn++ & 1 ? 1 : -1;
  for (int k = all ? 0 : (int)p->chosen + step, end = all ? PRICES : k + 1, now = (int)p->chosen; k < end; k++) {
    if (k < 0 || k >= PRICES || k == now) continue;
    float c = assign(p, from, to, prices[k], other, count2, &missed2);
    if (c >= cost) continue;
    cost = c; missed = missed2; p->chosen = (unsigned)k;
    memcpy(record + from, other + from, to - from);
    memcpy(count, count2, sizeof count);
  }
  p->last = cost;
  lost += missed;
  for (unsigned d = 0; d < p->records; d++) {
    at = (at + STEP - 1) & ~(STEP - 1u);
    if (at + count[d] > order_most) { lost += count[d]; count[d] = 0; }
    start[d] = count[d] ? at : 0;
    vg_set_draw(first + d, L.first_index, count[d] * 6, count[d] ? start[d] / STEP + earlier : 0, 1);
    ordered = count[d] ? at + count[d] : ordered;
    at += count[d];
  }
  for (uint32_t i = from; i < to; i++) if (record[i] != 255 && count[record[i]]) order[start[record[i]]++] = sequence[i];
  return at;
}
unsigned vgp_end(void) {
  const int split = L.under && is_split;
  const uint32_t shapes = sequence_count, from = split ? over_at : 0;
  uint32_t at = 0;
  turned = find_turned();
  int wides = find_wide(from);
  for (uint32_t i = 0; i < shapes; i++) locate(&spots[i], sequence[i], is_plain[i]);
  for (int i = 0; i < VGP_STACKS; i++) stacked[i] = 0;
  if (wides) join(wides, from);
  for (uint32_t i = 0; i < turned; i++) spots[i].visible = 0; /* the stacks have it */
  if (split) {
    at = schedule(&plans[1], L.first_draw, 0, from, at, VGP_EARLIER);
    at = schedule(&plans[2], L.first_draw + L.under, from, sequence_count, at, 0);
  } else at = schedule(&plans[0], L.first_draw, 0, sequence_count, at, 0);
  if (L.stacked) put_stacks(at);
  /* The lists lie one after another, STEP apart at most: one upload. Each costs the phone some 45 us. */
  vg_region_dirty(L.order, 0, ordered * 4);
  ordered = 0;
  vg_region_dirty(L.prims, frame_first * 48, frame_count * 48);
  vg_region_dirty(L.groups, sizeof *groups, (group_count - 1) * sizeof *groups);
  return lost;
}
VgPaintStats vgp_stats(void) {
  return (VgPaintStats){sequence_count, frame_count, kept_used, group_count};
}

/* ---- State ---- */
#define S (&state[depth])
void vgp_save(void) {
  if (depth + 1 == MAX_STATES) { lost++; return; }
  state[depth + 1] = state[depth];
  depth++;
}
void vgp_restore(void) {
  if (depth) { depth--; group_stale = 1; }
}
static VgpMatrix times(VgpMatrix p, VgpMatrix q) {
  return (VgpMatrix){p.a * q.a + p.c * q.b, p.b * q.a + p.d * q.b, p.a * q.c + p.c * q.d, p.b * q.c + p.d * q.d,
                     p.a * q.e + p.c * q.f + p.e, p.b * q.e + p.d * q.f + p.f};
}
void vgp_transform(VgpMatrix m) { S->m = times(S->m, m); group_stale = 1; }
void vgp_translate(float x, float y) { vgp_transform((VgpMatrix){1, 0, 0, 1, x, y}); }
void vgp_scale(float x, float y) { vgp_transform((VgpMatrix){x, 0, 0, y, 0, 0}); }
void vgp_rotate(float r) { float c = cosf(r), s = sinf(r); vgp_transform((VgpMatrix){c, s, -s, c, 0, 0}); }
void vgp_set_matrix(VgpMatrix m) { S->m = m; group_stale = 1; }
VgpMatrix vgp_matrix(void) { return S->m; }
void vgp_alpha(float a) { S->alpha = a; group_stale = 1; }
void vgp_additive(int on) { S->additive = on; }
void vgp_clip(float x0, float y0, float x1, float y1) {
  float *c = S->clip;
  if (c[2] > 0) { x0 = fmaxf(x0, c[0]); y0 = fmaxf(y0, c[1]); x1 = fminf(x1, c[2]); y1 = fminf(y1, c[3]); }
  /* z marks an active clip, so an empty one must stay positive. */
  c[0] = x0; c[1] = y0; c[2] = fmaxf(x1, 1e-3f); c[3] = y1;
  group_stale = 1;
}
static float pixel_scale(void) {
  VgpMatrix m = S->m;
  return listing ? 1 : sqrtf(fabsf(m.a * m.d - m.b * m.c));
}

/* ---- Emit ---- */
static uint8_t plain; /* plain.frag can draw the next shape */
/* The last shape, if it is a plain picture over the whole target: a colour that
 * follows it there is drawn with it, since either costs as much as both. */
static int fills(float x, float y, float w, float h) {
  VgpMatrix m = S->m;
  float l = m.a * x + m.e, r = l + m.a * w, t = m.d * y + m.f, b = t + m.d * h;
  return m.b == 0 && m.c == 0 && fminf(l, r) <= 0 && fmaxf(l, r) >= VG_W && fminf(t, b) <= 0 && fmaxf(t, b) >= VG_H;
}
/* Whether a fill needs no soft edges: each lies between pixels or off the target. */
static int crisp(float x, float y, float w, float h) {
  VgpMatrix m = S->m;
  if (m.b != 0 || m.c != 0) return 0;
  float at[4] = {m.a * x + m.e, m.a * (x + w) + m.e, m.d * y + m.f, m.d * (y + h) + m.f};
  for (int i = 0; i < 4; i++) if (at[i] != floorf(at[i]) && at[i] > 0 && at[i] < (i < 2 ? VG_W : VG_H)) return 0;
  return 1;
}
/* Whether a rectangle, turned or not, reaches past every side of the target. */
static int covers(float x, float y, float w, float h) {
  VgpMatrix m = S->m;
  float det = m.a * m.d - m.b * m.c;
  if (!(fabsf(det) > 1e-9f)) return 0;
  for (int i = 0; i < 4; i++) {
    float px = (i & 1 ? VG_W + 1 : -1) - m.e, py = (i & 2 ? VG_H + 1 : -1) - m.f, u = (m.d * px - m.c * py) / det - x, v = (m.a * py - m.b * px) / det - y;
    if (!(u >= 0 && u <= w && v >= 0 && v <= h)) return 0;
  }
  return 1;
}
static int may_be_plain(void) { return !listing && !(S->clip[2] > 0); }
/* pixels: the shape needs a group only for its clip. */
static int place(uint32_t prim, int pixels) {
  int alone_ = pixels && !(S->clip[2] > 0);
  if (group_stale && !alone_) {
    if (group_count == group_most) { lost++; return -1; }
    VgGroup g = {S->m, S->alpha, 0, {S->clip[0], S->clip[1], S->clip[2], S->clip[3]}};
    /* Shapes in a save/restore pair often return to the same state. */
    if (group_count == FIRST_GROUP || memcmp(&groups[group_count - 1], &g, sizeof g)) groups[group_count++] = g;
    group_stale = 0;
  }
  if (sequence_count == order_most) { lost++; return -1; }
  is_plain[sequence_count] = plain;
  sequence[sequence_count++] = prim | (alone_ ? 0 : group_count - 1) << 18;
  return 0;
}
/* Whether a shape is moved to target pixels here, so that the GPU need not read a
 * matrix for each corner. Strokes are not if there are lists, whose shapes the GPU
 * moves: a list must look exactly like the same shapes drawn directly. */
static int moves(uint32_t kind) { return !listing && (plain || kind == POLYGON || kind == POLYLINE || (!L.kept && kind != RECT && kind < SPRITE)); }
static VgPrim *emit(uint32_t kind, uint32_t color) {
  static VgPrim spare;
  VgPrim *p;
  int pixels = moves(kind);
  if (!(color >> 24) && kind != RECT && kind != RADIAL) return &spare;
  if (listing) {
    if (list_count == list_most) { lost++; return &spare; }
    is_points[list_first + list_count] = 0;
    p = &prims[list_first + list_count++];
  } else {
    if (S->alpha <= 0) return &spare;
    if (frame_count == frame_most) { lost++; return &spare; }
    if (place(frame_first + frame_count, pixels)) return &spare;
    p = &prims[frame_first + frame_count++];
  }
  memset(p, 0, sizeof *p);
  p->kind = kind | (S->additive ? 0x80000000u : 0) | (pixels ? IN_PIXELS : 0);
  p->color = color;
  if (pixels) memcpy(&p->extra[3], &S->alpha, 4);
  return p;
}
static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void set(VgPrim *p, float a, float b, float c, float d, float e, float f) { memcpy(p->p, (float[]){a, b, c, d, e, f}, 24); }

static void point(float *x, float *y) {
  VgpMatrix m = S->m;
  float u = *x, v = *y;
  *x = m.a * u + m.c * v + m.e; *y = m.b * u + m.d * v + m.f;
}
static void stroke(uint32_t kind, uint32_t c, float w, float W, float x, float y, float X, float Y) {
  float k = .5f;
  if (moves(kind)) { k *= pixel_scale(); point(&x, &y); point(&X, &Y); }
  set(emit(kind, c), x, y, X, Y, w * k, W * k);
}
void vgp_line(uint32_t c, float w, float x, float y, float X, float Y) { stroke(CAPSULE, c, w, w, x, y, X, Y); }
void vgp_butt(uint32_t c, float w, float W, float x, float y, float X, float Y) { stroke(BUTT, c, w, W, x, y, X, Y); }
/* A shape in a frame of a centre and two half axes. */
static VgPrim *framed(uint32_t kind, uint32_t c, float x, float y, float ax, float ay, float bx, float by) {
  VgPrim *p = emit(kind, c);
  if (moves(kind)) {
    VgpMatrix m = S->m;
    float u = ax, v = bx;
    ax = m.a * u + m.c * ay; ay = m.b * u + m.d * ay;
    bx = m.a * v + m.c * by; by = m.b * v + m.d * by;
    point(&x, &y);
  }
  set(p, x, y, ax, ay, bx, by);
  return p;
}
void vgp_ellipse(uint32_t c, float x, float y, float rx, float ry, float r) {
  float k = cosf(r), s = sinf(r);
  framed(ELLIPSE, c, x, y, rx * k, rx * s, -ry * s, ry * k);
}
void vgp_ring(uint32_t c, float w, float x, float y, float rx, float ry, float r) {
  float k = cosf(r), s = sinf(r);
  framed(RING, c, x, y, rx * k, rx * s, -ry * s, ry * k)->extra[0] = bits(w * .5f * (moves(RING) ? pixel_scale() : 1));
}
/* A picture or fill for plain.vert: its box in target pixels, left to right and
 * top down, and with it the cell of a picture. */
static void boxed(float x, float y, float w, float h, float *box, float *cell) {
  VgpMatrix m = S->m;
  box[0] = m.a * x + m.e; box[1] = m.d * y + m.f; box[2] = m.a * (x + w) + m.e; box[3] = m.d * (y + h) + m.f;
  for (int i = 0; i < 2; i++) if (box[i] > box[i + 2]) {
    float t = box[i]; box[i] = box[i + 2]; box[i + 2] = t;
    if (cell) { t = cell[i]; cell[i] = cell[i + 2]; cell[i + 2] = t; }
  }
}
void vgp_vertical(uint32_t top, uint32_t bottom, float x, float y, float w, float h) {
  int all = covers(x, y, w, h);
  plain = top == bottom && may_be_plain() && (all || crisp(x, y, w, h));
  if (plain && !S->additive && S->alpha > 0 && backdrop_at + 1 == sequence_count && sequence_count && !(L.under && is_split && over_at == sequence_count) && (all || fills(x, y, w, h)) &&
      (!(backdrop->kind & TILTED) || (backdrop + 1 == &prims[frame_first + frame_count] && frame_count < frame_most))) {
    float *over = backdrop->p + 4;
    if (backdrop->kind & TILTED) { frame_count++; over = backdrop[1].p; }
    over[0] = (float)(top >> 24) / 255.f * S->alpha;
    memcpy(&over[1], &top, 4);
    backdrop->kind |= TINTED;
    backdrop_at = ~0u;
    plain = 0;
    return;
  }
  VgPrim *p = emit(RECT, top);
  if (plain) {
    float box[4];
    if (all) { box[0] = box[1] = 0; box[2] = VG_W; box[3] = VG_H; } else boxed(x, y, w, h, box, NULL);
    set(p, box[0], box[1], box[2], box[3], S->alpha, 0);
  } else set(p, x + w * .5f, y + h * .5f, w * .5f, 0, 0, h * .5f);
  plain = 0;
  p->extra[0] = bottom;
}
void vgp_rect(uint32_t c, float x, float y, float w, float h) { if (c >> 24) vgp_vertical(c, c, x, y, w, h); }
void vgp_radial(float x, float y, float r, uint32_t c0, float t1, uint32_t c1, float t2, uint32_t c2, uint32_t c3) {
  /* plain.frag draws one grey that falls to nothing in two steps. */
  uint32_t grey = (c0 & 255) * 0x10101;
  int glow = !S->additive && t1 > 0 && t1 < t2 && t2 <= 1 && !(c2 >> 24) && !(c3 >> 24) && (c0 & 0xffffff) == grey && (c1 & 0xffffff) == grey;
  plain = glow && may_be_plain();
  VgPrim *p = framed(RADIAL, c0, x, y, r, 0, 0, r);
  plain = 0;
  p->extra[0] = c1; p->extra[1] = c2; p->extra[2] = c3;
  if (glow) p->kind |= GLOW;
  p->extra[3] = (uint32_t)(t1 * 255 + .5f) | (uint32_t)(t2 * 255 + .5f) << 8 | (uint32_t)(fminf(S->alpha, 1) * 65535 + .5f) << 16;
}
static uint32_t blue;
void vgp_blue(unsigned levels) { blue = levels & 255; }
static int piece; /* the texels around the cell belong to the picture */
void vgp_bordered(int on) { piece = on != 0; }
/* Whether an unclamped sampler stays half a texel inside the cell along one side,
 * so nothing beside it on the sheet shows: checks the first and last pixel. */
static int inside(float at, float to, float u0, float u1, float end) {
  if (to < at) { float t = at; at = to; to = t; }
  float k = fabsf(u1 - u0) / (to - at), first = fmaxf(floorf(at + .5f), 0) + .5f, last = fminf(ceilf(to - .5f), end) - .5f;
  return (first - at) * k >= .4995f && (to - last) * k >= .4995f;
}
/* Cuts one side of a picture where its sampler must stop, half a texel inside the
 * cell: beyond, the texture coordinate stands still. Returns the pieces; 0 = none. */
static int cuts(float from, float to, float u0, float u1, float end, float *at, float *u) {
  at[0] = from; at[1] = to; u[0] = u0; u[1] = u1;
  if (piece || inside(from, to, u0, u1, end)) return 1;
  float half_ = .5f * (to - from) / fabsf(u1 - u0), in = u1 > u0 ? .5f : -.5f;
  if (!(half_ * 2 < to - from)) return 0;
  at[1] = from + half_; at[2] = to - half_; at[3] = to;
  u[0] = u[1] = u0 + in; u[2] = u[3] = u1 - in;
  return 3;
}
static void textured(uint32_t kind, unsigned image, uint32_t tint, float x, float y, float w, float h, const float cell[4]) {
  if (image != VGP_MASK && kind == SPRITE && (tint & 0xffffff) == 0xffffff && !S->additive && may_be_plain() && S->m.b == 0 && S->m.c == 0) {
    float box[4], c[4], at[2][4], u[2][4];
    memcpy(c, cell, 16);
    boxed(x, y, w, h, box, c);
    int across = cuts(box[0], box[2], c[0], c[2], VG_W, at[0], u[0]), down = cuts(box[1], box[3], c[1], c[3], VG_H, at[1], u[1]);
    if (across && down) {
      float strength = (float)(tint >> 24) / 255.f * S->alpha;
      plain = 1;
      for (int j = 0; j < down; j++) for (int i = 0; i < across; i++) {
        if (at[0][i + 1] <= 0 || at[0][i] >= VG_W || at[1][j + 1] <= 0 || at[1][j] >= VG_H) continue;
        uint32_t before = sequence_count;
        VgPrim *p = emit(SPRITE, tint);
        if (sequence_count > before && across * down == 1 && fills(x, y, w, h)) { backdrop_at = before; backdrop = p; }
        set(p, at[0][i], at[1][j], at[0][i + 1], at[1][j + 1], 0, 0);
        memcpy(&p->color, &strength, 4);
        p->kind |= image << 8 | blue << 16 | FREE;
        float part[4] = {u[0][i], u[1][j], u[0][i + 1], u[1][j + 1]};
        memcpy(p->extra, part, 16);
      }
      plain = 0;
      return;
    }
  }
  if (image != VGP_MASK && kind == SPRITE && piece && (tint & 0xffffff) == 0xffffff && !S->additive && may_be_plain()) {
    VgpMatrix m = S->m;
    float strength = (float)(tint >> 24) / 255.f * S->alpha;
    uint32_t before = sequence_count;
    plain = 1;
    VgPrim *p = emit(SPRITE, tint);
    plain = 0;
    if (sequence_count > before && covers(x, y, w, h)) { backdrop_at = before; backdrop = p; }
    set(p, m.a * x + m.c * y + m.e, m.b * x + m.d * y + m.f, m.a * w, m.b * w, m.c * h, m.d * h);
    memcpy(&p->color, &strength, 4);
    p->kind |= image << 8 | blue << 16 | TILTED | FREE;
    memcpy(p->extra, cell, 16);
    return;
  }
  VgPrim *p = emit(image == VGP_MASK ? MASK : kind, tint);
  set(p, x + w * .5f, y + h * .5f, w * .5f, 0, 0, h * .5f);
  if (image < VGP_IMAGES) p->kind |= image << 8 | (uint32_t)piece << 12 | blue << 16;
  for (int i = 0; i < 4; i++) p->extra[i] = bits(cell[i]);
}
void vgp_sprite(unsigned image, uint32_t tint, float x, float y, float w, float h, float u0, float v0, float u1, float v1) {
  textured(SPRITE, image, tint, x, y, w, h, (float[]){u0, v0, u1, v1});
}
void vgp_tiled(unsigned image, uint32_t tint, float x, float y, float w, float h, float cx, float cy, float cw, float ch) {
  float i0 = floorf(x / cw), i1 = ceilf((x + w) / cw), j0 = floorf(y / ch), j1 = ceilf((y + h) / ch);
  if (!listing && !(S->clip[2] > 0) && (i1 - i0) * (j1 - j0) <= 64) {
    /* One picture a repeat: cheaper than wrapping every pixel. */
    int before = piece;
    piece = 1;
    for (float j = j0; j < j1; j++) for (float i = i0; i < i1; i++) {
      float l = fmaxf(x, i * cw), t = fmaxf(y, j * ch), r = fminf(x + w, (i + 1) * cw), b = fminf(y + h, (j + 1) * ch);
      if (r > l && b > t) textured(SPRITE, image, tint, l, t, r - l, b - t, (float[]){cx + l - i * cw, cy + t - j * ch, cx + r - i * cw, cy + b - j * ch});
    }
    piece = before;
    return;
  }
  textured(TILED, image, tint, x, y, w, h, (float[]){cx, cy, cw, ch});
}
void vgp_even_odd(int on) { even_odd = on; }

/* The edges of outlines live beside the shapes, three to an entry: both ends of
 * each, for the shader reads one with a single fetch, in any order. */
static int64_t keep_edges(const float (*e)[4], unsigned n) {
  uint32_t need = (n + 2) / 3, at;
  if (listing) {
    if (list_count + need > list_most) { lost++; return -1; }
    at = list_first + list_count;
    list_count += need;
    memset(&is_points[at], 1, need);
  } else {
    if (frame_count + need > frame_most) { lost++; return -1; }
    at = frame_first + frame_count;
    frame_count += need;
  }
  memcpy(&prims[at], e, n * 16);
  return (int64_t)at * 3;
}
static void outline(uint32_t kind, uint32_t color, const float (*pt)[2], unsigned n, const float *box, unsigned flags, float radius) {
  if (!(color >> 24) || (!listing && S->alpha <= 0)) return;
  static float edge[MAX_POINTS + 3 * 256][4];
  unsigned edges = 0;
  for (unsigned i = 0; i + 1 < n; i++)
    if (kind == POLYLINE || memcmp(pt[i], pt[i + 1], 8)) memcpy(edge[edges++], pt[i], 16);
  int64_t first = keep_edges((const float (*)[4])edge, edges);
  if (first < 0) return;
  VgPrim *p = emit(kind, color);
  set(p, box[0], box[1], box[2], box[3], 0, 0);
  p->kind |= flags << 8;
  p->extra[0] = (uint32_t)first;
  p->extra[1] = edges;
  p->extra[2] = bits(radius);
}
static void bounds(const float (*pt)[2], unsigned n, float *box) {
  box[0] = box[1] = 1e30f; box[2] = box[3] = -1e30f;
  for (unsigned i = 0; i < n; i++) {
    box[0] = fminf(box[0], pt[i][0]); box[1] = fminf(box[1], pt[i][1]);
    box[2] = fmaxf(box[2], pt[i][0]); box[3] = fmaxf(box[3], pt[i][1]);
  }
}
/* Every pixel of an outline visits all its edges, so outlines are cut into bands
 * of pixel rows, each with only the edges near it and as narrow as they allow.
 * The bands need whole pixels: outlines are moved to target pixels first. */
enum { BAND = 8, FEW = 4 /* edges for the cheapest class, see classes.h */, THIN = 2 };
static void to_pixels(const float (*in)[2], unsigned n, float (*out)[2]) {
  VgpMatrix m = S->m;
  for (unsigned i = 0; i < n; i++) {
    float x = in[i][0], y = in[i][1];
    out[i][0] = m.a * x + m.c * y + m.e; out[i][1] = m.b * x + m.d * y + m.f;
  }
}
static void band(uint32_t kind, uint32_t color, float x0, float y0, float x1, float y1, unsigned rule, uint32_t first, unsigned n, float r) {
  x0 = fmaxf(x0, 0); y0 = fmaxf(y0, 0); x1 = fminf(x1, VG_W); y1 = fminf(y1, VG_H);
  if (x0 >= x1 || y0 >= y1) return;
  VgPrim *p = emit(kind, color);
  set(p, x0, y0, x1, y1, 0, 0);
  p->kind |= rule << 8 | IN_PIXELS;
  p->extra[0] = first; p->extra[1] = n; p->extra[2] = bits(r);
}
/* Keep the part of a closed outline on one side of a horizontal line. */
static unsigned cut(const float (*in)[2], unsigned n, float (*out)[2], float y, float side) {
  unsigned m = 0;
  for (unsigned i = 0; i + 1 < n; i++) {
    const float *a = in[i], *b = in[i + 1];
    int from = (a[1] - y) * side >= 0, to = (b[1] - y) * side >= 0;
    if (from) { out[m][0] = a[0]; out[m++][1] = a[1]; }
    if (from != to) { out[m][0] = a[0] + (b[0] - a[0]) * (y - a[1]) / (b[1] - a[1]); out[m++][1] = y; }
  }
  if (m) { out[m][0] = out[0][0]; out[m][1] = out[0][1]; m++; }
  return m;
}
/* n points, the last equal to the first. */
static void fill_outline(uint32_t color, const float (*pt)[2], unsigned n) {
  static float half_[2 * MAX_POINTS + 2048][2], part[4 * MAX_POINTS + 4096][2];
  float box[4];
  unsigned rule = even_odd ? 4 : 0;
  if (n < 4 || (!listing && (!(color >> 24) || S->alpha <= 0))) return;
  static float moved[MAX_POINTS + 3 * 256][2];
  if (!listing) { to_pixels(pt, n, moved); pt = (const float (*)[2])moved; }
  bounds(pt, n, box);
  if (!(box[3] > box[1]) || !(box[2] > box[0])) return;
  if (listing) { outline(POLYGON, color, pt, n, box, rule | 3, 0); return; }
  float top = fmaxf(floorf(box[1]), 0), bottom = fminf(ceilf(box[3]), VG_H), rows = bottom - top;
  if (!(rows > 0) || box[2] <= 0 || box[0] >= VG_W) return;
  /* Bands copy the points where they cut, so not more than pays. */
  float step = n > 12 && rows > 24 ? ceilf(fmaxf(fmaxf(BAND, rows * 4 / n), rows / 32)) : rows;
  for (float y0 = top, y1, tall = step; y0 < bottom; y0 = y1, tall = step) {
  again:
    y1 = fminf(y0 + tall, bottom);
    float near[4];
    const float (*q)[2] = pt;
    unsigned k = n;
    if (y1 - y0 < rows) {
      k = cut(pt, n, half_, y0, 1);
      if (k) k = cut(half_, k, part, y1, -1);
      q = (const float (*)[2])part;
    }
    if (k < 4) continue;
    bounds(q, k, near);
    static float edge[4 * MAX_POINTS + 4096][4];
    unsigned edges = 0;
    for (unsigned i = 0; i + 1 < k; i++) if (q[i][1] != q[i + 1][1]) memcpy(edge[edges++], q[i], 16); /* level ones bound no area */
    if (!edges) continue;
    if (edges > FEW && y1 - y0 > THIN) { tall = ceilf((y1 - y0) * .5f); goto again; }
    int64_t first = keep_edges((const float (*)[4])edge, edges);
    if (first < 0) return;
    band(POLYGON, color, floorf(near[0]), y0, ceilf(near[2]), y1, rule, (uint32_t)first, edges, 0);
  }
}
void vgp_polygon(uint32_t color, const float *xy, unsigned n) {
  static float pt[MAX_POINTS + 1][2];
  if (n > MAX_POINTS) { lost++; return; }
  if (n < 3) return;
  memcpy(pt, xy, n * 8);
  memcpy(pt[n], xy, 8);
  fill_outline(color, pt, n + 1);
}
void vgp_polyline(uint32_t color, float width, const float *xy, unsigned n, int closed) {
  static float pt[MAX_POINTS + 1][2];
  if (n < 2) return;
  if (n > MAX_POINTS) { lost++; return; }
  if (n == 2) { vgp_line(color, width, xy[0], xy[1], xy[2], xy[3]); return; }
  if ((color >> 24) == 255 && !listing && S->alpha >= 1) {
    for (unsigned i = 0; i < (closed ? n : n - 1); i++) { const float *a = xy + i * 2, *b = xy + (i + 1) % n * 2; vgp_line(color, width, a[0], a[1], b[0], b[1]); }
    return;
  }
  /* Translucent ink must not double up at the joints. */
  if (!(color >> 24) || (!listing && S->alpha <= 0)) return;
  float box[4], r = width * .5f;
  memcpy(pt, xy, n * 8);
  if (closed) memcpy(pt[n++], xy, 8);
  if (listing) { bounds(pt, n, box); outline(POLYLINE, color, pt, n, box, 3, r); return; }
  VgpMatrix m = S->m;
  to_pixels((const float (*)[2])pt, n, pt);
  bounds((const float (*)[2])pt, n, box);
  r *= sqrtf(fabsf(m.a * m.d - m.b * m.c));
  float reach = r + .5f; /* further away there is no ink */
  if (!(box[2] + reach > 0 && box[0] - reach < VG_W && box[3] + reach > 0 && box[1] - reach < VG_H)) return;
  /* In each band, the edges that ink it. Those whose columns meet are drawn
   * together, for one opacity where they overlap. */
  typedef struct { float x0, x1; uint16_t edge, next; } Near;
  static Near near[8 * MAX_POINTS];
  static uint16_t head[VG_H / BAND + 2];
  const unsigned NONE = 65535;
  float top = fmaxf(floorf(box[1] - reach), 0), bottom = fminf(ceilf(box[3] + reach), VG_H);
  int count = (int)ceilf((bottom - top) / BAND);
  unsigned nears = 0;
  for (int i = 0; i < count; i++) head[i] = (uint16_t)NONE;
  for (unsigned k = 0; k + 1 < n; k++) {
    const float *a = pt[k], *b = pt[k + 1];
    if (a[1] > b[1]) { const float *t = a; a = b; b = t; }
    int i0 = (int)floorf((fmaxf(a[1] - reach, top) - top) / BAND), i1 = (int)floorf((fminf(b[1] + reach, bottom) - top) / BAND);
    float slope = b[1] > a[1] ? (b[0] - a[0]) / (b[1] - a[1]) : 0;
    for (int i = i0; i <= i1 && i < count; i++) {
      float y0 = top + (float)i * BAND - reach, y1 = y0 + BAND + 2 * reach;
      float xa = a[1] < y0 ? a[0] + (fminf(y0, b[1]) - a[1]) * slope : a[0], xb = b[1] > y1 ? a[0] + (fmaxf(y1, a[1]) - a[1]) * slope : b[0];
      if (b[1] <= y0 || a[1] >= y1) { xa = a[0]; xb = b[0]; }
      if (nears == 8 * MAX_POINTS) { lost++; return; }
      near[nears] = (Near){floorf(fminf(xa, xb) - reach - .01f), ceilf(fmaxf(xa, xb) + reach + .01f), (uint16_t)k, head[i]};
      head[i] = (uint16_t)nears++;
    }
  }
  static Near *row[MAX_POINTS];
  static float edge[MAX_POINTS][4];
  for (int i = 0; i < count; i++) {
    unsigned m = 0;
    for (unsigned at = head[i]; at != NONE; at = near[at].next) { /* sorted by their left side */
      unsigned j = m++;
      for (; j && row[j - 1]->x0 > near[at].x0; j--) row[j] = row[j - 1];
      row[j] = &near[at];
    }
    float y0 = top + (float)i * BAND;
    for (unsigned j = 0; j < m;) {
      float x0 = row[j]->x0, x1 = row[j]->x1;
      unsigned edges = 0;
      for (; j < m && row[j]->x0 < x1; j++) { x1 = fmaxf(x1, row[j]->x1); memcpy(edge[edges++], pt[row[j]->edge], 16); }
      if (x1 <= 0 || x0 >= VG_W) continue;
      float end = fminf(y0 + BAND, bottom), tall = edges > FEW ? THIN : BAND;
      for (float y = y0; y < end; y += tall) {
        static float some[MAX_POINTS][4];
        float y1 = fminf(y + tall, end);
        unsigned k = 0;
        for (unsigned i = 0; i < edges; i++) if (tall == BAND || (fminf(edge[i][1], edge[i][3]) < y1 + reach && fmaxf(edge[i][1], edge[i][3]) > y - reach)) memcpy(some[k++], edge[i], 16);
        if (!k) continue;
        int64_t first = keep_edges((const float (*)[4])some, k);
        if (first < 0) return;
        band(POLYLINE, color, x0, y, x1, y1, 0, (uint32_t)first, k, r);
      }
    }
  }
}

/* ---- Paths ---- */
static float path[MAX_POINTS][2];
static struct { unsigned first, count; int closed; } sub[256];
static unsigned path_count, sub_count;
void vgp_path(void) { path_count = sub_count = 0; }
void vgp_move(float x, float y) {
  if (sub_count == 256 || path_count == MAX_POINTS) { lost++; return; }
  sub[sub_count].first = path_count; sub[sub_count].count = 1; sub[sub_count++].closed = 0;
  path[path_count][0] = x; path[path_count++][1] = y;
}
void vgp_to(float x, float y) {
  if (!sub_count) { vgp_move(x, y); return; }
  if (sub[sub_count - 1].closed) { float *p = path[sub[sub_count - 1].first]; vgp_move(p[0], p[1]); }
  if (path_count == MAX_POINTS) { lost++; return; }
  path[path_count][0] = x; path[path_count++][1] = y;
  sub[sub_count - 1].count++;
}
static unsigned steps(float deviation) {
  float n = sqrtf(deviation * pixel_scale() * 12); /* within a twelfth of a pixel */
  return n < 1 ? 1 : n > 64 ? 64 : (unsigned)ceilf(n);
}
void vgp_quad(float cx, float cy, float x, float y) {
  if (!path_count) vgp_move(cx, cy);
  float ax = path[path_count - 1][0], ay = path[path_count - 1][1];
  unsigned n = steps(hypotf(ax - 2 * cx + x, ay - 2 * cy + y) * .25f);
  for (unsigned i = 1; i <= n; i++) { float t = (float)i / n, u = 1 - t; vgp_to(u * u * ax + 2 * u * t * cx + t * t * x, u * u * ay + 2 * u * t * cy + t * t * y); }
}
void vgp_cubic(float bx, float by, float cx, float cy, float x, float y) {
  if (!path_count) vgp_move(bx, by);
  float ax = path[path_count - 1][0], ay = path[path_count - 1][1];
  float d = fmaxf(hypotf(ax - 2 * bx + cx, ay - 2 * by + cy), hypotf(bx - 2 * cx + x, by - 2 * cy + y));
  unsigned n = steps(d * .75f);
  for (unsigned i = 1; i <= n; i++) {
    float t = (float)i / n, u = 1 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, e = t * t * t;
    vgp_to(a * ax + b * bx + c * cx + e * x, a * ay + b * by + c * cy + e * y);
  }
}
void vgp_arc(float x, float y, float rx, float ry, float rotation, float from, float to) {
  unsigned n = (unsigned)ceilf(fabsf(to - from) * sqrtf(fmaxf(fmaxf(rx, ry) * pixel_scale(), 1)) * 1.4f);
  if (n < 2) n = 2;
  if (n > 256) n = 256;
  float k = cosf(rotation), s = sinf(rotation);
  for (unsigned i = 0; i <= n; i++) {
    float a = from + (to - from) * i / n, u = rx * cosf(a), v = ry * sinf(a);
    vgp_to(x + u * k - v * s, y + u * s + v * k);
  }
}
void vgp_close(void) { if (sub_count) sub[sub_count - 1].closed = 1; }
void vgp_fill(uint32_t color) {
  /* One outline for all contours, so holes work. The bridges to and from the
   * first point run both ways and cancel. */
  static float all[MAX_POINTS + 3 * 256][2];
  unsigned n = 0;
  for (unsigned i = 0; i < sub_count; i++) {
    const float (*p)[2] = &path[sub[i].first];
    if (sub[i].count < 3) continue;
    memcpy(all[n], p, sub[i].count * 8);
    n += sub[i].count;
    memcpy(all[n++], p, 8);
    if (n != sub[i].count + 1) memcpy(all[n++], all[0], 8);
  }
  fill_outline(color, all, n);
}
void vgp_stroke(uint32_t color, float width) { for (unsigned i = 0; i < sub_count; i++) vgp_polyline(color, width, path[sub[i].first], sub[i].count, sub[i].closed); }

/* ---- Kept lists ---- */
static void give_back(uint32_t first, uint32_t count) {
  if (!count) return;
  unsigned i = 0;
  while (i < gap_count && gaps[i].first < first) i++;
  if (i && gaps[i - 1].first + gaps[i - 1].count == first) {
    gaps[--i].count += count;
  } else {
    if (gap_count == MAX_FREE) { lost++; return; } /* leaks until reopened; reported */
    memmove(&gaps[i + 1], &gaps[i], (gap_count - i) * sizeof *gaps);
    gaps[i] = (VgpList){first, count};
    gap_count++;
  }
  if (i + 1 < gap_count && gaps[i].first + gaps[i].count == gaps[i + 1].first) {
    gaps[i].count += gaps[i + 1].count;
    memmove(&gaps[i + 1], &gaps[i + 2], (gap_count - i - 2) * sizeof *gaps);
    gap_count--;
  }
}
int vgp_list_begin(uint32_t most) {
  if (listing) return -1;
  for (unsigned i = 0; i < gap_count; i++) {
    if (gaps[i].count < most) continue;
    list_first = gaps[i].first;
    list_most = most;
    list_count = 0;
    gaps[i].first += most;
    gaps[i].count -= most;
    if (!gaps[i].count) memmove(&gaps[i], &gaps[i + 1], (--gap_count - i) * sizeof *gaps);
    kept_used += most;
    listing = 1;
    return 0;
  }
  return -1;
}
VgpList vgp_list_end(void) {
  listing = 0;
  give_back(list_first + list_count, list_most - list_count);
  kept_used -= list_most - list_count;
  vg_region_dirty(L.prims, list_first * 48, list_count * 48);
  return (VgpList){list_first, list_count};
}
void vgp_list_free(VgpList l) { give_back(l.first, l.count); kept_used -= l.count; }
void vgp_list(VgpList l) {
  if (S->alpha <= 0) return;
  for (uint32_t i = 0; i < l.count; i++) if (!is_points[l.first + i] && place(l.first + i, 0)) return;
}
