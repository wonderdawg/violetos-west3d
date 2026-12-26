#version 450
#extension GL_GOOGLE_include_directive : require
#include "images.glsl"
#include "stack.glsl"
layout(location = 0) in vec2 at;
layout(location = 1) flat in float strength;
layout(location = 2) flat in vec4 fill;
layout(location = 3) flat in uint which;
layout(location = 4) in vec2 light_at;
layout(location = 5) in vec2 grain_at;
layout(location = 0) out vec4 result;
/* A picture named by a constant costs the A610 half as much as one named by a
 * number, and a branch hardly anything. The usual pictures come first. */
vec4 texel() {
  if (which == LIGHT) return textureLod(images[LIGHT], at, 0.0);
  if (which == GRAIN) return textureLod(images[GRAIN], at, 0.0);
  if (which < 4u) {
    if (which < 2u) return which == 0u ? textureLod(images[0], at, 0.0) : textureLod(images[1], at, 0.0);
    return which == 2u ? textureLod(images[2], at, 0.0) : textureLod(images[3], at, 0.0);
  }
  if (which < 6u) return which == 4u ? textureLod(images[4], at, 0.0) : textureLod(images[5], at, 0.0);
  if (which < 8u) return which == 6u ? textureLod(images[6], at, 0.0) : textureLod(images[7], at, 0.0);
  return which == 8u ? textureLod(images[8], at, 0.0) : textureLod(images[9], at, 0.0);
}
/* The A610 reads these pictures before the shader starts: only with texture(). */
vec4 stacked() {
  vec4 c = vec4(0);
  if ((LAYERS & 1u) != 0u) c = vec4(texture(images[GROUND], at).rrr + vec3(0, 0, blue), 1);
  if ((LAYERS & 2u) != 0u) { vec4 l = texture(images[LIGHT], light_at) * light + over; c = l + c * (1.0 - l.a); }
  if ((LAYERS & 4u) != 0u) { vec4 g = texture(images[GRAIN], grain_at) * grain; c = g.rrra + c * (1.0 - g.a); }
  if ((LAYERS & 1u) != 0u) c.a = 1.0;
  return c;
}
void main() { result = LAYERS != 0u ? stacked() : texel() * strength + fill; }
