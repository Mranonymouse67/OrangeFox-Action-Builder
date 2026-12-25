#version 450
layout(push_constant) uniform P {
  vec4 p01, p23, color; vec2 origin, scale, screen; uint flags;
} pc;
void main() {
  vec4 c = gl_VertexIndex < 2 ? pc.p01 : pc.p23;
  vec2 v = (gl_VertexIndex & 1) == 0 ? c.xy : c.zw;
  gl_Position = vec4(v / pc.screen * 2.0 - 1.0, 0.0, 1.0);
}
