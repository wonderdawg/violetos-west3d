struct Group { vec4 m; vec2 t; float alpha; float pad; vec4 clip; };
const uint CAPSULE = 0u, BUTT = 1u, POLYGON = 2u, ELLIPSE = 3u, RING = 4u, RECT = 5u, RADIAL = 6u, SPRITE = 7u, MASK = 8u, POLYLINE = 9u, TILED = 10u;
/* Which kinds a pipeline draws. The compiler drops the rest, so a pipeline for a
 * few kinds is much shorter than one for all. */
layout(constant_id = 2) const uint KINDS = 0x7ffu;
layout(constant_id = 3) const bool CLIPS = true;
bool is(uint kind, uint k) { return KINDS == 1u << k || ((KINDS >> k & 1u) != 0u && kind == k); }
/* An outline's edges come from the vertex shader if it has at most this many:
 * 4 or 8. 0: every pixel reads them from memory. */
layout(constant_id = 4) const uint EDGES = 0u;
/* The shape is in target pixels and holds its own opacity: no group to read. */
const uint IN_PIXELS = 0x2000u;
/* A picture with one colour over all of it: q holds how strong it is, and the colour. */
const uint TINTED = 0x1000000u;
/* A picture for plain.vert that is turned: p holds a corner and one side, q the
 * other. TINTED too: the colour is in the next shape's p.xy, laid out like q. */
const uint TILTED = 0x2000000u;
/* With two passes, both hold the same draw records, and each draws its own (VGP_EARLIER in classes.h). */
layout(constant_id = 10) const bool PASSES = false;
/* The shapes, 16 bytes at a time: three to a shape (VgPrim), or one to an edge.
 * As a picture they take one read instead of four. */
layout(constant_id = 5) const bool AS_PICTURE = false;
layout(std430, set = 0, binding = 3) readonly buffer P { uvec4 words[]; };
layout(set = 0, binding = 5) uniform usampler2D shapes; /* VGP_PRIM_WIDTH across */
uvec4 word(uint i) { return AS_PICTURE ? texelFetch(shapes, ivec2(i & 1023u, i >> 10), 0) : words[i]; }
/* A radial of one grey that falls to nothing in two steps: its opacity follows two
 * lines, the higher one, or the lower one, which is minus the higher of their
 * opposites. Returns the grey, negative for the second. */
const uint GLOW = 0x4000u;
float glow(uvec4 colors, uint w, float alpha, out vec4 lines) {
  vec4 stops = unpackUnorm4x8(w);
  vec3 a = vec3(unpackUnorm4x8(colors.x).a, unpackUnorm4x8(colors.y).a, unpackUnorm4x8(colors.z).a) * alpha;
  vec2 slope = (a.yz - a.xy) / vec2(max(stops.x, 1e-4), max(stops.y - stops.x, 1e-4));
  float turn = slope.y < slope.x ? -1.0 : 1.0;
  lines = vec4(a.x, slope.x, a.y - slope.y * stops.x, slope.y) * turn;
  return max(unpackUnorm4x8(colors.x).r, 1e-6) * turn;
}
