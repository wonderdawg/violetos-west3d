#version 450
layout(location=0) in vec2 uv; layout(location=0) out vec4 o;
layout(set=0,binding=0) uniform F{vec4 t;} f;
void main(){ o=vec4(mix(vec3(.10,.08,.22),vec3(.95,.45,.2),uv.y)+.03*sin(uv.x*20+f.t.z),1); }
