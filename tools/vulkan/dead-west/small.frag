#version 450
layout(set = 0, binding = 0) uniform sampler2D scene;
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 result;
void main() { result = vec4(texture(scene, at).rgb, 1); }
