#version 450
layout(push_constant) uniform P { vec2 screen; } pc;
layout(location = 0) in vec4 p01;
layout(location = 1) in vec4 p23;
layout(location = 2) in vec4 color;
layout(location = 3) in vec4 originScale;
layout(location = 4) in ivec4 clip;
layout(location = 5) in uint flags;
layout(location = 0) flat out vec4 vColor;
layout(location = 1) flat out vec4 vOriginScale;
layout(location = 2) flat out ivec4 vClip;
layout(location = 3) flat out uint vFlags;
void main() {
  vec4 c = gl_VertexIndex < 2 ? p01 : p23;
  vec2 v = (gl_VertexIndex & 1) == 0 ? c.xy : c.zw;
  gl_Position = vec4(v / pc.screen * 2.0 - 1.0, 0.0, 1.0);
  vColor = color; vOriginScale = originScale; vClip = clip; vFlags = flags;
}
