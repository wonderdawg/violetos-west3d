#version 450
#extension GL_GOOGLE_include_directive : require
#include "paint.glsl"
layout(constant_id = 0) const float WIDTH = 720.0;
layout(constant_id = 1) const float HEIGHT = 1528.0;
layout(std430, set = 0, binding = 1) readonly buffer G { Group group_[]; };
layout(std430, set = 0, binding = 2) readonly buffer O { uint order[]; };
layout(location = 0) out vec2 local;
layout(location = 1) flat out vec4 a;
layout(location = 2) flat out vec4 b;
layout(location = 3) flat out vec4 color;
layout(location = 4) flat out vec4 color1;
layout(location = 5) flat out uvec3 kinds; /* kind, two more gradient colours */
layout(location = 6) flat out vec4 clip;
layout(location = 7) flat out vec4 e[8];
vec4 multiplied(vec4 v, float alpha) { v.a *= alpha; return vec4(v.rgb * v.a, v.a); }
vec4 premultiplied(uint c, float alpha) { return multiplied(unpackUnorm4x8(c).bgra, alpha); }
/* One edge of an outline for paint.frag, from `origin`; the fifth number apart. */
vec4 side(uint kind, uint first, uint count, uint i, vec2 origin, float reach, out float fifth) {
  vec4 k = i < count ? uintBitsToFloat(word(first + i)) - origin.xyxy : vec4(0);
  vec2 d = k.zw - k.xy, middle = (k.xy + k.zw) * 0.5;
  if (kind == POLYGON) {
    /* Rows it starts and ends at, and x = z + w y. Upright edges lean by at most
     * 0.01 pixel and nearly level ones stand up, so that 1 / w is always usable. */
    float least = min(1.0 / 128.0, 0.02 / max(abs(d.y), 1e-6)), w = abs(d.y) * 4096.0 > abs(d.x) ? d.x / d.y : least;
    if (abs(w) < least) w = w < 0.0 ? -least : least;
    if (i >= count) w = 1.0;
    fifth = 1.0 / w;
    return vec4(k.y, k.w, middle.x - middle.y * w, w);
  }
  /* Its middle, its direction and half its length, in units of `reach`. */
  float len = length(d);
  fifth = i < count ? len * 0.5 / reach : 0.0;
  return vec4(i < count ? middle : vec2(-1e6), (len > 1e-5 ? d / len : vec2(1, 0)) / reach);
}
layout(push_constant) uniform Pass { uint earlier; };
void main() {
  uint group = gl_InstanceIndex;
  if (PASSES) {
    if ((group & 512u) != earlier) { gl_Position = vec4(-2, -2, 0, 1); return; }
    group &= 511u;
  }
  uint entry = order[group * 64 + (gl_VertexIndex >> 2)], at_ = (entry & 0x3ffffu) * 3u;
  uvec4 w1 = word(at_ + 1u), extra = word(at_ + 2u);
  vec4 p = uintBitsToFloat(word(at_));
  vec2 q = uintBitsToFloat(w1.xy);
  uint flags = (w1.z >> 8) & 15u, kind = w1.z & 255u;
  bool pixels = (w1.z & IN_PIXELS) != 0u;
  mat2 m = mat2(1);
  vec2 t = vec2(0);
  float alpha = uintBitsToFloat(extra.w);
  clip = vec4(0);
  if (CLIPS || !pixels) {
    Group g = group_[entry >> 18];
    clip = g.clip;
    if (!pixels) { m = mat2(g.m.xy, g.m.zw); t = g.t; alpha = g.alpha; }
  }
  float scale = sqrt(abs(determinant(m)));
  vec2 corner = vec2(gl_VertexIndex & 1, (gl_VertexIndex >> 1) & 1);
  vec2 at;
  vec4 paint = unpackUnorm4x8(w1.w).bgra;
  bool picture = is(kind, SPRITE) || is(kind, MASK) || is(kind, TILED), tinted = CLIPS && is(kind, SPRITE) && (w1.z & TINTED) != 0u;
  if (CLIPS && pixels) { /* plain.vert draws these, unless its records ran out */
    if (kind == RECT) alpha = q.x;
    if (kind == SPRITE) { paint = vec4(1, 1, 1, uintBitsToFloat(w1.w)); alpha = 1.0; }
    if (kind == SPRITE && (w1.z & TILTED) != 0u) { p = vec4(p.xy + (p.zw + q) * 0.5, p.zw * 0.5); q *= 0.5; }
    else if (kind == RECT || kind == SPRITE) {
      p = vec4(p.xy + p.zw, p.z - p.x, 0) * 0.5;
      q = vec2(0, uintBitsToFloat(word(at_)).w - p.y);
    }
  }
  if (pixels && is(kind, RADIAL)) alpha = float(extra.w >> 16) / 65535.0;
  color = multiplied(paint, alpha);
  color1 = vec4(0);
  a = vec4(0);
  b = vec4(0);
  local = vec2(0);
  kinds = uvec3(kind, extra.yz);
  for (int i = 0; i < 8; i++) e[i] = vec4(0);
  if (is(kind, CAPSULE) || is(kind, BUTT)) {
    /* Pixel-space segment. Width scales with the matrix. */
    vec2 p0 = m * p.xy + t, p1 = m * p.zw + t;
    vec2 r = q * scale;
    vec2 d = p1 - p0;
    float len = length(d);
    d = len > 1e-5 ? d / len : vec2(1, 0);
    vec2 n = vec2(-d.y, d.x);
    float across = max(r.x, r.y) + 1.0;
    float along = is(kind, CAPSULE) ? across : 1.0;
    at = mix(p0 - d * along, p1 + d * along, corner.x) + n * across * (corner.y * 2.0 - 1.0);
    local = vec2(dot(at - p0, d), dot(at - p0, n));
    a = vec4(len, r, 0);
  } else if (is(kind, POLYGON) || is(kind, POLYLINE)) {
    /* The shape's bounds in its own units. Bands of one polygon share their
     * inner edges exactly, so only the outer sides grow for the soft edge. */
    float r = is(kind, POLYLINE) ? uintBitsToFloat(extra.z) : 0.0;
    vec2 pad = r + 1.5 / max(vec2(length(m[0]), length(m[1])), vec2(1e-3));
    if (pixels) pad = vec2(0); /* the box already holds every pixel */
    vec2 lo = p.xy - pad * vec2(1, float(flags & 1u)), hi = p.zw + pad * vec2(1, float((flags >> 1) & 1u));
    at = m * mix(lo, hi, corner) + t;
    a = vec4(m);
    b = vec4(t, r * scale, float(flags >> 2)); /* w: even-odd rule */
    kinds.yz = extra.xy;
    if (EDGES != 0u && extra.y <= EDGES) {
      /* From the corner of the box: y grows down a pixel's rows, 0 is its top. */
      uint first = extra.x, count = extra.y;
      bool line = is(kind, POLYLINE);
      vec2 origin = line ? lo : lo + 0.5;
      float reach = r + 1.0;
      local = at - origin;
      kinds = uvec3(kind | 256u, floatBitsToUint(r), floatBitsToUint(reach));
      a = side(kind, first, count, 0u, lo, reach, e[2].x);
      b = side(kind, first, count, 1u, lo, reach, e[2].y);
      e[0] = side(kind, first, count, 2u, lo, reach, e[2].z);
      e[1] = side(kind, first, count, 3u, lo, reach, e[2].w);
      if (EDGES > 4u) {
        e[3] = side(kind, first, count, 4u, lo, reach, e[7].x);
        e[4] = side(kind, first, count, 5u, lo, reach, e[7].y);
        e[5] = side(kind, first, count, 6u, lo, reach, e[7].z);
        e[6] = side(kind, first, count, 7u, lo, reach, e[7].w);
      }
    }
  } else {
    /* An affine unit frame: center, and two half axes. */
    vec2 x = m * p.zw, y = m * q;
    vec2 pad = vec2(1.5) / max(vec2(length(x), length(y)), vec2(0.01));
    float grow = is(kind, RING) ? uintBitsToFloat(extra.x) * scale : 0.0;
    if (is(kind, RADIAL) || picture) pad = vec2(0);
    if (is(kind, RING)) pad = (vec2(1.5) + grow) / max(vec2(length(x), length(y)), vec2(0.01));
    vec2 c = (corner * 2.0 - 1.0) * (1.0 + pad);
    at = m * p.xy + t + x * c.x + y * c.y;
    local = c;
    float det = determinant(mat2(x, y));
    a = abs(det) > 1e-9 ? vec4(y.y, -x.y, -y.x, x.x) / det : vec4(0); /* inverse frame: pixel gradient of local */
    if (is(kind, RING)) b.x = grow;
    if (is(kind, RECT)) color1 = premultiplied(extra.x, alpha);
    if (is(kind, RADIAL)) { /* four colours and two stops */
      vec4 c3 = premultiplied(extra.z, alpha);
      color1 = premultiplied(extra.x, alpha);
      a = premultiplied(extra.y, alpha);
      b = vec4(unpackUnorm4x8(extra.w).xy, c3.xy);
      kinds.yz = floatBitsToUint(c3.zw);
      if ((w1.z & GLOW) != 0u) { kinds.x |= GLOW; color.r = glow(uvec4(w1.w, extra.xyz), extra.w, alpha, a); }
    }
    if (picture) {
      vec4 uv = uintBitsToFloat(extra);
      local = mix(uv.xy, uv.zw, corner);
      kinds.y = flags; /* which image */
      color1.b = float(w1.z >> 16 & 255u) / 255.0;
      b = uv;
      a = vec4(0);
      if (tinted) {
        uvec2 over = (w1.z & TILTED) != 0u ? word(at_ + 3u).xy : w1.xy;
        float much = uintBitsToFloat(over.x);
        color *= 1.0 - much;
        a = vec4(unpackUnorm4x8(over.y).bgr, 1) * much;
      }
      if ((w1.z & 0x1000u) != 0u) b = vec4(min(uv.xy, uv.zw) - 1.0, max(uv.xy, uv.zw) + 1.0); /* the texels around the cell belong to it */
      if (is(kind, TILED)) local = p.xy + p.zw * c.x + q * c.y; /* the pattern is fixed to the origin of these units */
    }
  }
  if ((w1.z & 0x80000000u) != 0u) color.a = -color.a; /* additive */
  gl_Position = vec4(at / vec2(WIDTH, HEIGHT) * 2.0 - 1.0, 0, 1);
}
