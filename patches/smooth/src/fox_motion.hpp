// Time-based motion: results depend on elapsed time, never on frame rate.
#pragma once
#include <math.h>
#include <time.h>

namespace foxmotion {

inline double now() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec * 1e-9;
}

// Fling: velocity from recent touch samples, exponential friction.
struct Fling {
  static constexpr int kSamples = 16;
  static constexpr double kWindow = 0.1;    // s of touch history used
  static constexpr double kTau = 0.325;     // s; glide distance = velocity * kTau
  static constexpr double kMinStart = 200;  // px/s
  static constexpr double kStop = 40;       // px/s

  double t[kSamples] = {}, y[kSamples] = {};
  int count = 0;
  double v = 0, last = 0, rest = 0;

  void reset() { count = 0; v = 0; rest = 0; }

  void sample(double at, double pos) {
    t[count % kSamples] = at;
    y[count % kSamples] = pos;
    ++count;
  }

  bool start(double at) {
    v = 0;
    rest = 0;
    last = at;
    int newest = -1, oldest = -1;
    for (int i = count - 1; i >= 0 && i >= count - kSamples; --i) {
      const int k = i % kSamples;
      if (at - t[k] > kWindow) break;
      if (newest < 0) newest = k;
      oldest = k;
    }
    if (newest < 0 || t[newest] - t[oldest] < 0.004) return false;
    v = (y[newest] - y[oldest]) / (t[newest] - t[oldest]);
    if (fabs(v) > 20000) v = v > 0 ? 20000 : -20000;
    if (fabs(v) < kMinStart) v = 0;
    return v != 0;
  }

  // Whole pixels to move since the previous call; the fraction is carried over.
  int step(double at) {
    double dt = at - last;
    if (dt <= 0 || v == 0) return 0;
    if (dt > 0.1) dt = 0.1;  // a stall must not teleport the list
    last = at;
    const double k = exp(-dt / kTau);
    rest += v * kTau * (1 - k);
    v *= k;
    if (fabs(v) < kStop) v = 0;
    const int px = static_cast<int>(rest);
    rest -= px;
    return px;
  }

  bool active() const { return v != 0; }
};

// Damped spring, solved exactly so any time step is stable.
// Retargeting keeps the velocity, so animations can be interrupted.
struct Spring {
  double pos = 0, vel = 0, target = 0;
  double omega = 20;  // stiffness, rad/s
  double zeta = 1;    // damping ratio, (0, 1]; below 1 overshoots

  void step(double dt) {
    if (dt <= 0) return;
    const double x = pos - target;
    if (zeta >= 1) {
      const double b = vel + omega * x, e = exp(-omega * dt);
      pos = target + (x + b * dt) * e;
      vel = (vel - omega * b * dt) * e;
    } else {
      const double wd = omega * sqrt(1 - zeta * zeta);
      const double b = (vel + zeta * omega * x) / wd;
      const double e = exp(-zeta * omega * dt), c = cos(wd * dt), s = sin(wd * dt);
      pos = target + e * (x * c + b * s);
      vel = e * (vel * c - (x * wd + zeta * omega * b) * s);
    }
  }

  bool settled() const { return fabs(pos - target) < 0.5 && fabs(vel) < 5; }
};

}  // namespace foxmotion
