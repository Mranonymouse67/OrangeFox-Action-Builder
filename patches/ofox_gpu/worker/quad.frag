#version 450
layout(push_constant) uniform P {
  vec4 p01, p23, color; vec2 origin, scale, screen; uint flags;
} pc;
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(location = 0) out vec4 o;
void main() {
  if ((pc.flags & 16u) != 0u) {                                 // rounded rectangle
    float r = float((pc.flags >> 8) & 4095u);
    vec2 p = gl_FragCoord.xy - pc.origin, size = pc.scale;
    bool left = p.x < r, right = p.x > size.x - r, top = p.y < r, bottom = p.y > size.y - r;
    uint corner = top ? (left ? 1u : right ? 2u : 0u) : bottom ? (left ? 4u : right ? 8u : 0u) : 0u;
    float a = 1.0;
    if ((corner & (pc.flags >> 20)) != 0u)
      a = clamp(r + 0.5 - length(p - vec2(left ? r : size.x - r, top ? r : size.y - r)), 0.0, 1.0);
    o = vec4(pc.color.rgb, pc.color.a * a);
    return;
  }
  if ((pc.flags & 1u) == 0u) { o = pc.color; return; }
  ivec2 at = ivec2(floor((gl_FragCoord.xy - pc.origin) * pc.scale));
  vec4 t = texelFetch(tex, clamp(at, ivec2(0), textureSize(tex, 0) - 1), 0);
  if ((pc.flags & 2u) != 0u) o = vec4(pc.color.rgb, t.r);      // A8 text: coverage
  else o = (pc.flags & 4u) != 0u ? vec4(t.rgb, 1.0) : t;
}
