#version 450
#extension GL_GOOGLE_include_directive : require
#include "paint.glsl"
layout(set = 0, binding = 4) uniform sampler2D mask;
#include "images.glsl"
/* Texel coordinates. Clamped half a texel inside the cell, so neighbours on
 * the same sheet never bleed in. */
vec4 texel(uint which, vec2 at) { return textureLod(images[nonuniformEXT(which)], at / vec2(textureSize(images[nonuniformEXT(which)], 0)), 0.0); }
vec2 inside(vec2 at, vec4 cell) { return clamp(at, min(cell.xy, cell.zw) + 0.5, max(cell.xy, cell.zw) - 0.5); }
#include "band.glsl"
layout(location = 0) in vec2 local;
layout(location = 1) flat in vec4 a;
layout(location = 2) flat in vec4 b;
layout(location = 3) flat in vec4 color;
layout(location = 4) flat in vec4 color1;
layout(location = 5) flat in uvec3 kinds;
layout(location = 6) flat in vec4 clip;
layout(location = 7) flat in vec4 e[8];
layout(location = 0) out vec4 result;
/* Integral of clamp(x, 0, 1). */
float ramp(float x) { return x <= 0.0 ? 0.0 : x >= 1.0 ? x - 0.5 : 0.5 * x * x; }
/* Exact area of this pixel inside a closed outline, by summing the signed area
 * to the right of each edge. No triangles, so no seams or lost slivers. */
float polygon(mat2 m, vec2 t, uint first, uint count, bool even_odd) {
  t -= gl_FragCoord.xy - 0.5;
  float area = 0.0;
  for (uint i = 0u; i < count; i++) {
    vec4 k = uintBitsToFloat(word(first + i));
    vec2 p = m * k.xy + t, q = m * k.zw + t;
    float y0 = clamp(p.y, 0.0, 1.0), y1 = clamp(q.y, 0.0, 1.0);
    if (y0 != y1 && min(p.x, q.x) < 1.0) {
      float slope = (q.x - p.x) / (q.y - p.y);
      float x0 = p.x + (y0 - p.y) * slope, x1 = p.x + (y1 - p.y) * slope, dx = x1 - x0;
      float mean = abs(dx) > 0.01 ? (ramp(x1) - ramp(x0)) / dx : clamp(0.5 * (x0 + x1), 0.0, 1.0);
      area += (y1 - y0) * (1.0 - mean);
    }
  }
  return even_odd ? 1.0 - abs(mod(area, 2.0) - 1.0) : min(abs(area), 1.0);
}
/* The same area for a few edges the vertex shader prepared (side()): the change
 * along each of the integral of 1 - clamp(x, 0, 1), over its slope. */
float left(float x) { float in_ = clamp(x, 0.0, 1.0); return min(x, 1.0) - 0.5 * in_ * in_; }
float part(vec4 k, float inverse) {
  float y0 = clamp(k.x - local.y, 0.0, 1.0), y1 = clamp(k.y - local.y, 0.0, 1.0), x = local.y * k.w + k.z - local.x;
  return (left(y1 * k.w + x) - left(y0 * k.w + x)) * inverse;
}
float few_edges() {
  float area = part(a, e[2].x) + part(b, e[2].y) + part(e[0], e[2].z) + part(e[1], e[2].w);
  if (EDGES > 4u) area += part(e[3], e[7].x) + part(e[4], e[7].y) + part(e[5], e[7].z) + part(e[6], e[7].w);
  return min(abs(area), 1.0);
}
/* Squared distance to a segment, in units beyond which there is no ink. */
float apart(vec4 k, float half_) {
  vec2 n = local - k.xy;
  float along = clamp(abs(dot(n, k.zw)) - half_, 0.0, 1.0), across = n.y * k.z - n.x * k.w;
  return along * along + across * across;
}
float few_lines() {
  float d = min(min(apart(a, e[2].x), apart(b, e[2].y)), min(apart(e[0], e[2].z), apart(e[1], e[2].w)));
  if (EDGES > 4u) d = min(d, min(min(apart(e[3], e[7].x), apart(e[4], e[7].y)), min(apart(e[5], e[7].z), apart(e[6], e[7].w))));
  return band(sqrt(d) * uintBitsToFloat(kinds.z), uintBitsToFloat(kinds.y));
}
/* Distance to the nearest segment: a bent stroke keeps one opacity. */
float polyline(mat2 m, vec2 t, uint first, uint count) {
  t -= gl_FragCoord.xy;
  float nearest = 1e12;
  for (uint i = 0u; i < count; i++) {
    vec4 k = uintBitsToFloat(word(first + i));
    vec2 p = m * k.xy + t, d = m * k.zw + t - p;
    vec2 n = p + d * clamp(-dot(p, d) / max(dot(d, d), 1e-9), 0.0, 1.0);
    nearest = min(nearest, dot(n, n));
  }
  return sqrt(nearest);
}
vec4 glowing() {
  float t = length(local), o = max(max(a.x + a.y * t, a.z + a.w * t) * sign(color.r), 0.0);
  return vec4(vec3(o * abs(color.r)), o);
}
void main() {
  uint kind = kinds.x;
  if (!CLIPS && (KINDS >> RADIAL & 1u) != 0u && (kind & GLOW) != 0u) { result = glowing(); return; }
  if (EDGES != 0u && (kind & 256u) != 0u) {
    result = color * (is(kind & 255u, POLYGON) ? few_edges() : few_lines());
    if (color.a < 0.0) result.a = 0.0;
    return;
  }
  vec4 c = vec4(color.rgb, abs(color.a));
  float cover = 1.0;
  if (is(kind, CAPSULE)) {
    float t = clamp(local.x, 0.0, a.x);
    float r = mix(a.y, a.z, a.x > 0.0 ? t / a.x : 0.0);
    cover = band(length(vec2(local.x - t, local.y)), r);
  } else if (is(kind, BUTT)) {
    float t = a.x > 0.0 ? clamp(local.x / a.x, 0.0, 1.0) : 0.0;
    cover = band(abs(local.y), mix(a.y, a.z, t)) * band(local.x - a.x * 0.5, a.x * 0.5);
  } else if (is(kind, POLYGON)) {
    cover = polygon(mat2(a.xy, a.zw), b.xy, kinds.y, kinds.z, b.w > 0.5);
  } else if (is(kind, POLYLINE)) {
    cover = band(polyline(mat2(a.xy, a.zw), b.xy, kinds.y, kinds.z), b.z);
  } else if (is(kind, ELLIPSE) || is(kind, RING)) {
    float r = length(local);
    /* local = (a.x dx + a.z dy, a.y dx + a.w dy), so this is r's gradient per pixel. */
    vec2 g = vec2(a.x * local.x + a.y * local.y, a.z * local.x + a.w * local.y) / max(r, 1e-5);
    float d = (r - 1.0) / max(length(g), 1e-6);
    cover = is(kind, RING) ? band(abs(d), b.x) : clamp(0.5 - d, 0.0, 1.0);
  } else if (is(kind, RECT)) {
    vec2 g = vec2(length(vec2(a.x, a.z)), length(vec2(a.y, a.w)));
    vec2 half_ = 1.0 / max(g, vec2(1e-6));
    cover = band(abs(local.x) * half_.x, half_.x) * band(abs(local.y) * half_.y, half_.y);
    c = mix(c, color1, clamp(local.y * 0.5 + 0.5, 0.0, 1.0));
  } else if (CLIPS && (kind & GLOW) != 0u) {
    c = glowing();
  } else if (is(kind, RADIAL)) {
    float t = length(local);
    vec4 c3 = vec4(b.zw, uintBitsToFloat(kinds.yz));
    /* Canvas interpolates before multiplying; stops here share a colour, so both agree. */
    c = t < b.x ? mix(c, color1, t / max(b.x, 1e-4))
      : t < b.y ? mix(color1, a, (t - b.x) / max(b.y - b.x, 1e-4))
      : mix(a, c3, clamp((t - b.y) / max(1.0 - b.y, 1e-4), 0.0, 1.0));
  } else if (is(kind, SPRITE)) {
    vec4 v = texel(kinds.y, inside(local, b));
    c = vec4(v.rg, v.b + color1.b * v.a, v.a) * c;
    if (CLIPS) c += a;
  } else if (is(kind, TILED)) {
    /* local counts texels from the pattern's origin; the sheet holds one
     * repeat with a one-texel border copied from the opposite side. */
    c = texel(kinds.y, b.xy + mod(local, b.zw)) * c;
  } else if (is(kind, MASK)) {
    cover = textureLod(mask, inside(local, b) / vec2(textureSize(mask, 0)), 0.0).r;
  }
  if (CLIPS && clip.z > 0.0 && (any(lessThan(gl_FragCoord.xy, clip.xy)) || any(greaterThan(gl_FragCoord.xy, clip.zw)))) cover = 0.0;
  c *= cover;
  if (color.a < 0.0) c.a = 0.0;
  result = c;
}
