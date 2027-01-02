// g++ -std=c++17 -I../worker -I../src/minuitwrp/gpu cull_test.cpp && ./a.out
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include "cull.hpp"
using namespace ofgpu;
static Command draw(int l, int t, int r, int b, unsigned flags, float alpha, unsigned tex = 0) {
  Command c{};
  c.cmd = Cmd::kDraw; c.texture = tex;
  const float p[8] = {float(l), float(t), float(r), float(t), float(l), float(b), float(r), float(b)};
  for (int i = 0; i < 8; ++i) c.draw.p[i] = p[i];
  c.draw.color[3] = alpha; c.draw.flags = flags;
  c.draw.clip[0] = l; c.draw.clip[1] = t; c.draw.clip[2] = r; c.draw.clip[3] = b;
  return c;
}
int main() {
  auto all = [](unsigned) { return true; };
  std::vector<Command> v = {draw(0, 0, 100, 100, kBlend, 1), draw(10, 10, 20, 20, kBlend, .5f),
                            draw(0, 0, 100, 100, kBlend, 1), draw(90, 90, 110, 95, kBlend, 1)};
  auto h = hidden_draws(v.data(), v.size(), all);
  assert(h[0] && h[1] && !h[2] && !h[3]);
  v[2].draw.color[3] = .99f;                       // see-through: hides nothing
  h = hidden_draws(v.data(), v.size(), all);
  assert(!h[0] && !h[1]);
  v[2] = draw(0, 0, 100, 100, kBlend | kRounded, 1);
  assert(!hidden_draws(v.data(), v.size(), all)[0]);
  v[2] = draw(0, 0, 100, 100, kBlend | kTextured | kAlphaOnly, 1, 7);   // text
  assert(!hidden_draws(v.data(), v.size(), all)[0]);
  v[2] = draw(0, 0, 100, 100, kBlend | kTextured | kOpaqueTex, 1, 7);   // photo, browser
  assert(hidden_draws(v.data(), v.size(), all)[0]);
  assert(!hidden_draws(v.data(), v.size(), [](unsigned) { return false; })[0]);
  v[2] = draw(0, 0, 100, 100, kBlend, 1);
  v[2].draw.p[0] = 30;                             // slanted line: its box is not filled
  assert(!hidden_draws(v.data(), v.size(), all)[0]);
  puts("CULL PASS");
}
