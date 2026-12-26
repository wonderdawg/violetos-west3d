#version 450
layout(location=0) in vec3 p; layout(location=1) in vec4 n; layout(location=2) in vec2 uv; layout(location=3) in vec4 c;
struct I{vec4 v[8];}; layout(std430,set=0,binding=1) readonly buffer B{I i[];} b;
layout(set=0,binding=0) uniform F{vec4 t;} f;
layout(location=0) out vec2 o_uv; layout(location=1) out vec3 o_n;
void main(){ mat2 r=mat2(f.t.x,f.t.y,-f.t.y,f.t.x); vec3 q=p; q.xz=r*q.xz; o_n=n.xyz; o_n.xz=r*o_n.xz; q+=b.i[gl_InstanceIndex].v[0].xyz; o_uv=uv;
  float near=.5,far=60; gl_Position=vec4(q.x/f.t.w*.9,q.y*.9,(q.z-near)*far/(far-near),q.z); }
