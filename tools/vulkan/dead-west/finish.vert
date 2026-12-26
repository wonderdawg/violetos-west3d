#version 450
/* The picture in strips, one for each row of 8 units of the reduced copy the browser bends. */
layout(std430, set = 0, binding = 1) readonly buffer F { float haze, width, height, grey; vec4 under, over; float shift[]; };
/* Two shaders share the draw: one for menus without colour, one for the bent view alone. */
layout(constant_id = 0) const bool GREY = false;
layout(location = 0) out vec2 here;           /* in the scene */
layout(location = 1) out vec2 at;             /* in the reduced copy, where the haze is taken from */
layout(location = 2) flat out vec4 inside;    /* the middles of the strip's outer pixels there */
void main() {
  float strip = float(gl_VertexIndex >> 2);
  vec2 corner = vec2(gl_VertexIndex & 1, (gl_VertexIndex >> 1) & 1);
  at = vec2(corner.x * width - shift[int(strip)], (strip + corner.y) * 8.0) / vec2(384.0, 800.0);
  here = corner;
  if (haze > 0.0) {
    /* The bent part begins below the status icons. The strip after the last is what lies under them, as it is. */
    here.y = (VG_SAFE_TOP + (VG_H - VG_SAFE_TOP) * (strip + corner.y) * 8.0 / height) / VG_H;
    if (strip > 99.5) { here.y = corner.y * VG_SAFE_TOP / VG_H; at.x = -9.0; }
  }
  inside = vec4(0.5, strip * 8.0 + 0.5, width - 0.5, strip * 8.0 + 7.5) / vec4(384.0, 800.0, 384.0, 800.0);
  gl_Position = GREY == (grey > 0.5) ? vec4(here * 2.0 - 1.0, 0, 1) : vec4(-2, -2, 0, 1);
}
