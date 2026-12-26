#version 450
layout(location=0) in vec2 uv; layout(location=1) in vec3 n; layout(location=0) out vec4 o;
layout(set=0,binding=2) uniform sampler2D s;
void main(){ o=vec4(texture(s,uv).rgb*(.35+.65*max(0,dot(normalize(n),normalize(vec3(.4,-.7,-.6))))),1); }
