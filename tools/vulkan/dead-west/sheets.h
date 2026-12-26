/* Pictures the CPU has drawn, kept in the GPU's picture pool. A picture is
 * cropped to its ink and gets whole rows, so a changed one is one short upload.
 * A border repeats its edge, so the GPU can sample it without clamping. */
#pragma once
#include <stdint.h>
#include <stdio.h>
enum { INK_RUNS = 128 };
/* The part of a picture that is not clear, with a clear margin. */
typedef struct {
  int left, top, width, height;
  int bytes;                    /* a pixel needs: 1 grey, 2 grey and alpha, 4 colour; 0 = all clear */
  uint32_t blue;                /* levels of blue the ink has above its grey */
  int runs;                     /* parts of a large picture that hold ink; 0 = draw it whole */
  struct { uint16_t x0, y0, x1, y1; } run[INK_RUNS];
} Ink;
/* On any thread. box: left, top, right and bottom that nothing lies outside of, or NULL. */
void ink_measure(Ink *ink, const uint32_t *pixels, int w, int h, const int *box);
/* The same, when it is known what a pixel needs. */
void ink_measure_as(Ink *ink, const uint32_t *pixels, int w, int h, const int *box, int bytes);
typedef struct {
  int image, y;                 /* where it lives */
  uint32_t at, bytes;           /* its part of the pool; bytes 0 = nowhere */
  Ink ink;
  uint32_t version, used, sent;
} Cell;
void sheets_open(void);
void sheets_frame(void);       /* a new frame starts: older pictures may be dropped */
/* Puts the picture in the pool if it changed. 0 = ready, 1 = empty, -1 = no room. */
int sheets_place(Cell *cell, const uint32_t *pixels, int w, const Ink *ink, uint32_t version);
void sheets_drop(Cell *cell);
typedef struct { unsigned cells, uploads, evicted; uint64_t bytes; } SheetStats;
extern SheetStats sheet_stats;
void sheets_dump(FILE *f); /* what is in the pool, for tests */
