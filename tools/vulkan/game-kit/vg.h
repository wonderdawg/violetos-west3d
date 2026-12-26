/* Violet game kit: one bounded Vulkan recording per game.
 *
 * The phone never accepts a command stream from an app. It runs one recording,
 * made and signed on the Mac, and accepts new bytes only for six typed ranges.
 * A game therefore records its commands once and animates by changing data.
 *
 * Service limits (gpu_world_layout.rs), enforced again here before submit:
 *   vertices 32768 x 32 B   indices 98304 x u16   instances 1024 x 128 B
 *   uniforms 928 B          draws 48 indexed-indirect records
 *   arena    16 MiB (or 21.3, see VG_LARGE_ARENA) of free-form bytes: storage buffers, uniforms, linear images
 *   at most 1,048,576 vertex invocations per frame across the draw records
 */
#ifndef VIOLET_GAME_KIT_H
#define VIOLET_GAME_KIT_H
#include <stddef.h>
#include <stdint.h>
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

/* The phone service accepts exactly these arena sizes (gpu_world_layout.rs,
 * atlas_bytes_valid). game.json: "large_arena": true picks the larger one. */
#ifdef VG_ARENA_MIB
#error "use \"large_arena\": true in game.json: the phone accepts only 16 MiB or 22376448 bytes"
#endif
#ifdef VG_LARGE_ARENA
#define VG_ARENA_BYTES 22376448
#else
#define VG_ARENA_BYTES 16777216
#endif
/* game.json: "full_screen": true draws the whole glass. The system lays its status
 * icons over the first VG_SAFE_TOP rows: put pictures there, but no text and no
 * controls. Without it the picture is the part of the screen below them. */
#ifdef VG_FULL_SCREEN
enum { VG_H = 1600, VG_SAFE_TOP = 72, VG_SCREEN_Y = 0 };
#else
enum { VG_H = 1528, VG_SAFE_TOP = 0, VG_SCREEN_Y = 72 };
#endif
enum {
  VG_W = 720, VG_BAR = 72 /* rows of the status icons */, VG_SAFE_H = 1528 /* and below them */,
  VG_VERTICES = 32768, VG_INDICES = 98304, VG_INSTANCES = 1024, VG_DRAWS = 48,
  VG_ARENA = VG_ARENA_BYTES, VG_WORK = 1048576,
  VG_MAX_REGIONS = 32, VG_MAX_DIRTY = 64
};
/* The six typed ranges, in the order the service requires. */
enum { VG_VERTEX, VG_INDEX, VG_INSTANCE, VG_UNIFORM, VG_ARENA_RANGE, VG_DRAW, VG_RANGES };

typedef struct { float x, y, z; uint32_t normal; float u, v; uint8_t rgba[4]; uint32_t material; } VgVertex;
typedef struct { uint32_t count, instances, first_index, zero, first_instance; } VgDraw;

typedef enum { VG_STORAGE, VG_UNIFORMS, VG_IMAGE } VgKind;
/* A named slice of the arena. The game fixes the layout at build time. */
typedef struct {
  const char *name;
  VgKind kind;
  uint32_t offset;       /* 4096-byte aligned */
  uint32_t bytes;        /* storage and uniforms; images: capacity */
  uint32_t width, height;
  VkFormat format;
} VgRegion;

/* The game defines its arena once, in a file compiled for every target. */
extern const VgRegion vg_regions[];
extern const unsigned vg_region_count;

/* ---- Per-frame data ---- */
void *vg_range(unsigned range);          /* CPU view of a typed range */
int vg_touch(void); /* phone: the next bit of the memory that frames pass through; 0 = all is touched. One thread, any */
void *vg_region(unsigned region);        /* CPU view of an arena region */
uint32_t vg_region_pitch(unsigned region); /* bytes per image row, driver chosen */
/* Report every byte written. An unreported write is an error in checked builds. */
void vg_dirty(unsigned range, uint32_t offset, uint32_t bytes);
void vg_region_dirty(unsigned region, uint32_t offset, uint32_t bytes);
void vg_set_draw(unsigned slot, uint32_t first_index, uint32_t count, uint32_t first_instance, uint32_t instances);

typedef struct { uint32_t offset, end; } VgSpan;
typedef struct { unsigned count[VG_RANGES]; VgSpan span[VG_RANGES][VG_MAX_DIRTY]; } VgDirty;
extern VgDirty vg_frame_dirty;
void vg_dirty_add(VgDirty *, unsigned range, uint32_t offset, uint32_t end);
static inline uint32_t vg_range_bytes(unsigned r) {
  static const uint32_t n[VG_RANGES] = {VG_VERTICES * 32, VG_INDICES * 2, VG_INSTANCES * 128, 928, VG_ARENA, VG_DRAWS * 20};
  return n[r];
}

/* ---- Runtimes ---- */
int vg_open(void);
/* Checks the frame against the service rules. Host builds also prove that
 * every changed byte was reported. Returns -1 with vg_problem() set. */
int vg_seal(void);
const char *vg_problem(void);
/* Host only: draw the sealed frame and read it back as tightly packed BGRA. */
int vg_submit(void *bgra);
#endif
