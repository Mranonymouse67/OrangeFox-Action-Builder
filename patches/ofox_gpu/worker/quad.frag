#version 450
layout(location = 0) flat in vec4 vColor;
layout(location = 1) flat in vec4 vOriginScale;
layout(location = 2) flat in ivec4 vClip;
layout(location = 3) flat in uint vFlags;
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(location = 0) out vec4 o;
void main() {
  ivec2 px = ivec2(gl_FragCoord.xy);  // the clip is per draw, so test it here
  if (any(lessThan(px, vClip.xy)) || any(greaterThanEqual(px, vClip.zw))) discard;
  if ((vFlags & 16u) != 0u) {                                 // rounded rectangle
    float r = float((vFlags >> 8) & 4095u);
    vec2 p = gl_FragCoord.xy - vOriginScale.xy, size = vOriginScale.zw;
    bool left = p.x < r, right = p.x > size.x - r, top = p.y < r, bottom = p.y > size.y - r;
    uint corner = top ? (left ? 1u : right ? 2u : 0u) : bottom ? (left ? 4u : right ? 8u : 0u) : 0u;
    float a = 1.0;
    if ((corner & (vFlags >> 20)) != 0u)
      a = clamp(r + 0.5 - length(p - vec2(left ? r : size.x - r, top ? r : size.y - r)), 0.0, 1.0);
    o = vec4(vColor.rgb, vColor.a * a);
    return;
  }
  if ((vFlags & 1u) == 0u) { o = vColor; return; }
  vec2 at = (gl_FragCoord.xy - vOriginScale.xy) * vOriginScale.zw;
  vec4 t = (vFlags & 32u) != 0u ? textureLod(tex, at / vec2(textureSize(tex, 0)), 0.0)
      : texelFetch(tex, clamp(ivec2(floor(at)), ivec2(0), textureSize(tex, 0) - 1), 0);
  if ((vFlags & 2u) != 0u) o = vec4(vColor.rgb, t.r);      // A8 text: coverage
  else o = (vFlags & 4u) != 0u ? vec4(t.rgb, 1.0) : t;
}
