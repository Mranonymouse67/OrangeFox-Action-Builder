// Skips draws that a later, opaque draw in the same batch covers completely.
#pragma once
#include <algorithm>
#include <cstddef>
#include <vector>
#include "protocol.hpp"

namespace ofgpu {
// Every pixel of the clip gets a colour that does not depend on what is below it.
inline bool opaque(const Command& c) {
  const auto& d = c.draw;
  if (d.flags & kRounded) return false;
  if (!(d.flags & kBlend)) return true;
  return (d.flags & kTextured) ? (d.flags & kOpaqueTex) != 0 : d.color[3] >= 1.f;
}

inline bool fills_clip(const Command& c) {
  const float* p = c.draw.p;  // top left, top right, bottom left, bottom right
  const int* k = c.draw.clip;
  return p[1] == p[3] && p[5] == p[7] && p[0] == p[4] && p[2] == p[6] &&
         p[0] <= k[0] && p[1] <= k[1] && p[6] >= k[2] && p[7] >= k[3];
}

// usable(texture): the texture exists, so the draw will really happen.
template <class F>
std::vector<bool> hidden_draws(const Command* list, size_t count, F usable) {
  std::vector<bool> hidden(count);
  const int* covers[8];  // the largest opaque areas drawn later
  size_t n = 0;
  auto area = [](const int* k) { return double(k[2] - k[0]) * (k[3] - k[1]); };
  for (size_t i = count; i-- > 0;) {
    const Command& c = list[i];
    if (c.cmd != Cmd::kDraw) continue;
    const int* k = c.draw.clip;
    for (size_t j = 0; j < n && !hidden[i]; ++j)
      hidden[i] = covers[j][0] <= k[0] && covers[j][1] <= k[1] && covers[j][2] >= k[2] && covers[j][3] >= k[3];
    if (hidden[i] || !opaque(c) || !fills_clip(c) || !usable(c.texture)) continue;
    if (n < 8) { covers[n++] = k; continue; }
    const int** least = std::min_element(covers, covers + n,
        [&](const int* a, const int* b) { return area(a) < area(b); });
    if (area(k) > area(*least)) *least = k;
  }
  return hidden;
}
}  // namespace ofgpu
