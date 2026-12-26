#version 450
/* The reduced copy the browser bends, in the strips of the last pass. Nothing without haze. */
layout(std430, set = 0, binding = 1) readonly buffer F { float haze, width, height; };
layout(location = 0) out vec2 at;
void main() {
  vec2 pixel = vec2(float(gl_VertexIndex & 1) * width, float((gl_VertexIndex >> 2) + (gl_VertexIndex >> 1 & 1)) * 8.0);
  at = pixel / vec2(width, height);
  at.y = (VG_SAFE_TOP + (VG_H - VG_SAFE_TOP) * at.y) / VG_H;
  gl_Position = haze > 0.0 ? vec4(pixel / vec2(384.0, 800.0) * 2.0 - 1.0, 0, 1) : vec4(-2, -2, 0, 1);
}
