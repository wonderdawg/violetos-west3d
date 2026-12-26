/* Replays a captured session: test SCRIPT.events PACKET.js|- OUT [frame,frame,...]
 * SCRIPT.events lines: "frame kind x y"; first line: number of frames.
 * Writes OUT/witness.txt (one line a frame) and OUT/<frame>.bgra pictures. */
#include "host.h"
#include "canvas.h"
#include "sheets.h"
#include "../game-kit/audio/wa_out.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static char *slurp(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) { perror(path); exit(1); }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  rewind(f);
  char *s = calloc(1, (size_t)n + 1);
  if (fread(s, 1, (size_t)n, f) != (size_t)n) exit(1);
  fclose(f);
  return s;
}
static Wa *sound;
static void sound_opened(Wa *w) { sound = w; }
static void sound_closed(Wa *w) { (void)w; sound = NULL; }
static double ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec * 1e-6; }
int main(int argc, char **argv) {
  if (argc < 4) return 2;
  char *events = slurp(argv[1]), *packet = NULL, path[1024];
  int watched = strcmp(argv[2], "-") != 0; /* "-": only the time, and nothing in the script to slow it */
  if (watched) packet = slurp(argv[2]);
  static const char watch[] = "\n;(()=>{const e=engine,p=e.packet,c=e.command,a=e.advance;globalThis.west={last:'',mode:'title',calls:[]};"
      "e.packet=()=>{const q=p(),s=WestPacket.parse(e.memory.buffer,q);west.mode=s.mode;west.last=WestPacket.hash(e.memory.buffer,q,s.length);return q};"
      "e.command=(k,s)=>{west.calls.push(['c',k,s>>>0]);return c(k,s)};e.advance=(x,y,w,n)=>{west.calls.push(['a',Math.fround(x),Math.fround(y),w,n]);return a(x,y,w,n)};"
      "west.take=()=>{const r=west.last+' '+new Uint32Array(e.memory.buffer,1099384,1)[0].toString(16).padStart(8,'0')+' '+west.mode+' '+JSON.stringify(west.calls);west.calls=[];return r}})()";
  char *extra = NULL;
  if (watched) { extra = malloc(strlen(packet) + sizeof watch); strcat(strcpy(extra, packet), watch); }
  if (vg_open()) return 1;
  double begin = ms();
  if (west_open(&(WestHost){.epoch = 1798000000000., .extra = extra, .sound_opened = sound_opened, .sound_closed = sound_closed})) return 1;
  double opened = ms() - begin;
  snprintf(path, sizeof path, "%s/witness.txt", argv[3]);
  FILE *witness = fopen(path, "w");
  if (!witness) { perror(path); return 1; }
  uint8_t *shot = malloc(VG_W * VG_H * 4);
  char *at = events, *want = argc > 4 ? argv[4] : NULL;
  int frames = (int)strtol(at, &at, 10), next = (int)strtol(at, &at, 10), wanted = want ? (int)strtol(want, &want, 10) : -1, pictures = 0;
  float (*heard)[2] = calloc((size_t)frames * 800 + WA_QUANTUM, sizeof *heard);
  long rendered = 0;
  double busy = 0, worst = 0;
  /* WEST_FRAME_MS=33.3 plays the session as a slow phone would show it. */
  const char *slow = getenv("WEST_FRAME_MS");
  double step = slow ? atof(slow) : 1000. / 60;
  VgPaintStats most = {0};
  for (int f = 0; f < frames; f++) {
    while (*at && next == f) {
      char kind[8];
      float x, y;
      int used;
      if (sscanf(at, "%7s %f %f%n", kind, &x, &y, &used) != 3) break;
      at += used;
      west_touch(kind, x, y);
      char *end;
      next = (int)strtol(at, &end, 10);
      if (end == at) next = -1;
      at = end;
    }
    double t = ms();
    int drew = west_step((f + 1) * step);
    t = ms() - t;
    if (f > 60) { busy += t; worst = t > worst ? t : worst; }
    if (drew < 0) { fprintf(stderr, "frame %d: %s\n", f, canvas_problem()); sheets_dump(stderr); return 1; }
    for (; rendered < (f + 1) * 800L; rendered += WA_QUANTUM) if (sound) wa_render(sound, heard[rendered], WA_QUANTUM);
    VgPaintStats s = vgp_stats();
    if (s.shapes > most.shapes) most.shapes = s.shapes;
    if (s.frame_prims > most.frame_prims) most.frame_prims = s.frame_prims;
    if (s.groups > most.groups) most.groups = s.groups;
    if (watched) {
      char *line = west_eval("west.take()");
      fprintf(witness, "%d %s\n", f, line);
      west_free(line);
    } else fprintf(witness, "%d %.3f\n", f, t);
    if (f == wanted) {
      if (vg_seal() || vg_submit(shot)) { fprintf(stderr, "frame %d: %s\n", f, vg_problem()); return 1; }
      snprintf(path, sizeof path, "%s/%05d.bgra", argv[3], f);
      FILE *o = fopen(path, "wb");
      fwrite(shot, 4, VG_W * VG_H, o);
      fclose(o);
      pictures++;
      wanted = *want == ',' ? (int)strtol(want + 1, &want, 10) : -1;
    }
  }
  fclose(witness);
  snprintf(path, sizeof path, "%s/sound.wav", argv[3]);
  if (wa_wav(path, heard[0], (unsigned)frames * 800)) { perror(path); return 1; }
  printf("%d frames, %d pictures; opened in %.0f ms; script and art %.2f ms a frame, worst %.1f; most shapes %u, entries %u, groups %u; uploads %.0f KB a frame, %u evicted\n",
         frames, pictures, opened, busy / frames, worst, most.shapes, most.frame_prims, most.groups, sheet_stats.bytes / 1024. / frames, sheet_stats.evicted);
  return 0;
}
