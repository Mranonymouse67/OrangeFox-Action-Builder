#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include "../src/fox_motion.hpp"
using namespace foxmotion;

static int glide(int hz) {
  Fling f;
  for (int i = 0; i <= 12; ++i) f.sample(i / 240.0, i * 10.0);  // 2400 px/s
  double t = 12 / 240.0;
  assert(f.start(t));
  int total = 0;
  while (f.active()) total += f.step(t += 1.0 / hz);
  return total;
}

int main() {
  const int a = glide(30), b = glide(60), c = glide(90);
  printf("glide px at 30/60/90 Hz: %d %d %d\n", a, b, c);
  assert(abs(a - c) <= 3 && abs(b - c) <= 3);

  Fling held;  // finger stops, then lifts: no fling
  held.sample(0, 0); held.sample(0.02, 100);
  assert(!held.start(0.5));

  for (double z : {1.0, 0.7}) {
    Spring one, many;
    one.target = many.target = 1000;
    one.zeta = many.zeta = z;
    one.step(0.2);
    for (int i = 0; i < 18; ++i) many.step(0.2 / 18);
    assert(fabs(one.pos - many.pos) < 1e-6);
    for (int i = 0; i < 200; ++i) many.step(1.0 / 90);
    assert(many.settled());
  }
  puts("ok");
}
