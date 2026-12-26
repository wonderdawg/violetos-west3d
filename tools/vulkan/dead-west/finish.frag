#version 450
layout(set = 0, binding = 0) uniform sampler2D scene; /* pixel for pixel */
layout(set = 0, binding = 3) uniform sampler2D small;
layout(std140, set = 0, binding = 2) uniform F { float haze, width, height, grey; vec4 under, over; };
layout(constant_id = 0) const bool GREY = false;
layout(location = 0) in vec2 here;
layout(location = 1) in vec2 at;
layout(location = 2) flat in vec4 inside;
layout(location = 0) out vec4 result;
void main() {
  vec3 c = texture(scene, here).rgb;
  /* Beside the shifted strip the scene stays as it is. */
  if ((!GREY || haze > 0.0) && abs(at.x - width / 768.0) < width / 768.0) c = mix(c, textureLod(small, clamp(at, inside.xy, inside.zw), 0.0).rgb, haze);
  /* A colour over all of the scene; in menus no colour, and another over that. */
  c = c * under.a + under.rgb;
  if (GREY) c = dot(c, vec3(0.2126, 0.7152, 0.0722)) * over.a + over.rgb;
  result = vec4(c, 1);
}
