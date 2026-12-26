#version 450
#extension GL_GOOGLE_include_directive : require
#include "paint.glsl"
#include "images.glsl"
#include "stack.glsl"
/* Large pictures and flat fills, in target pixels. The A610 is limited by shader
 * length, not by memory: each instruction costs about 0.1 ms over the whole
 * screen at 320 MHz. So the painter sends only what needs no soft edge. */
layout(constant_id = 0) const float WIDTH = 720.0;
layout(constant_id = 1) const float HEIGHT = 1528.0;
layout(std430, set = 0, binding = 2) readonly buffer O { uint order[]; };
layout(location = 0) out vec2 at;
layout(location = 1) flat out float strength;
layout(location = 2) flat out vec4 fill;  /* added */
layout(location = 3) flat out uint which;
layout(location = 4) out vec2 light_at;
layout(location = 5) out vec2 grain_at;
/* Where a pixel of the target lies in picture `prim`. */
vec2 place(uint prim, uint image, vec2 pixel) {
  vec4 box = uintBitsToFloat(word(prim * 3u)), cell = uintBitsToFloat(word(prim * 3u + 2u));
  return mix(cell.xy, cell.zw, (pixel - box.xy) / (box.zw - box.xy)) / vec2(textureSize(images[nonuniformEXT(image)], 0));
}
layout(push_constant) uniform Pass { uint earlier; };
void main() {
  uint group = gl_InstanceIndex;
  if (PASSES) {
    if ((group & 512u) != earlier) { gl_Position = vec4(-2, -2, 0, 1); return; }
    group &= 511u;
  }
  uint first = (order[group * 64 + (gl_VertexIndex >> 2)] & 0x3ffffu) * 3u;
  uvec4 w1 = word(first + 1u), extra = word(first + 2u);
  vec4 box = uintBitsToFloat(word(first));
  vec2 corner = vec2(gl_VertexIndex & 1, (gl_VertexIndex >> 1) & 1), pixel = mix(box.xy, box.zw, corner), q = uintBitsToFloat(w1.xy);
  uint kind = w1.z & 255u;
  which = LIGHT; strength = 0.0; fill = vec4(0); at = light_at = grain_at = vec2(0);
  if (LAYERS != 0u) {
    if (LAYERS == 1u && (w1.z & TILTED) != 0u) { /* the picture itself */
      vec4 cell = uintBitsToFloat(extra);
      pixel = box.xy + box.zw * corner.x + q * corner.y;
      at = mix(cell.xy, cell.zw, corner) / vec2(textureSize(images[GROUND], 0));
    } else if ((LAYERS & 1u) != 0u) at = place(extra.x, GROUND, pixel);
    if ((LAYERS & 2u) != 0u) light_at = place(extra.y, LIGHT, pixel);
    if ((LAYERS & 4u) != 0u) grain_at = place(extra.z, GRAIN, pixel);
  } else if (kind == SPRITE) {
    which = w1.z >> 8 & 15u;
    strength = uintBitsToFloat(w1.w);
    fill.b = strength * (float(w1.z >> 16 & 255u) / 255.0);
    bool tilted = (w1.z & TILTED) != 0u;
    if ((w1.z & TINTED) != 0u) {
      uvec2 over = tilted ? word(first + 3u).xy : w1.xy;
      float much = uintBitsToFloat(over.x);
      strength *= 1.0 - much;
      fill = fill * (1.0 - much) + vec4(unpackUnorm4x8(over.y).bgr, 1) * much;
    }
    vec4 cell = uintBitsToFloat(extra);
    if (tilted) pixel = box.xy + box.zw * corner.x + q * corner.y;
    at = mix(cell.xy, cell.zw, corner) / vec2(textureSize(images[nonuniformEXT(which)], 0));
  } else { /* one colour */
    vec4 color = unpackUnorm4x8(w1.w).bgra;
    color.a *= q.x;
    fill = vec4(color.rgb * color.a, (w1.z & 0x80000000u) != 0u ? 0.0 : color.a); /* or additive */
  }
  gl_Position = vec4(pixel / vec2(WIDTH, HEIGHT) * 2.0 - 1.0, 0, 1);
}
