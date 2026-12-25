// SPDX-License-Identifier: Apache-2.0
// Small QR encoder for the Signal link address: byte mode, ECC level L, versions 1-15.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace foxqr {

struct Code {
  int size = 0;  // 0: the text did not fit
  std::vector<uint8_t> dots;
  bool At(int x, int y) const { return dots[y * size + x]; }
};

inline uint8_t Mul(uint8_t a, uint8_t b) {
  int r = 0;
  for (int i = 7; i >= 0; --i) {
    r = (r << 1) ^ ((r >> 7) * 0x11d);
    r ^= ((b >> i) & 1) * a;
  }
  return r;
}

inline Code Encode(const std::string &text) {
  static const int kEcc[] = {7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22};
  static const int kBlocks[] = {1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 6};
  int version = 0, total = 0, data = 0, ecc = 0, blocks = 0;
  for (int v = 1; v <= 15; ++v) {
    int bits = (16 * v + 128) * v + 64;
    if (v >= 2) {
      const int a = v / 7 + 2;
      bits -= (25 * a - 10) * a - 55;
      if (v >= 7) bits -= 36;
    }
    total = bits / 8;
    ecc = kEcc[v - 1];
    blocks = kBlocks[v - 1];
    data = total - ecc * blocks;
    const size_t need = 4 + (v < 10 ? 8 : 16) + 8 * text.size();
    if (need <= static_cast<size_t>(data) * 8) { version = v; break; }
  }
  Code code;
  if (!version) return code;

  std::vector<uint8_t> stream;
  int used = 0;
  auto put = [&](uint32_t value, int count) {
    for (int i = count - 1; i >= 0; --i, ++used) {
      if (used % 8 == 0) stream.push_back(0);
      stream.back() |= ((value >> i) & 1) << (7 - used % 8);
    }
  };
  put(4, 4);
  put(text.size(), version < 10 ? 8 : 16);
  for (unsigned char c : text) put(c, 8);
  put(0, std::min(4, data * 8 - used));
  for (uint8_t pad = 0xec; static_cast<int>(stream.size()) < data; pad ^= 0xec ^ 0x11)
    stream.push_back(pad);

  // Reed-Solomon, then interleave the blocks.
  std::vector<uint8_t> divisor(ecc, 0);
  divisor.back() = 1;
  uint8_t root = 1;
  for (int i = 0; i < ecc; ++i) {
    for (int j = 0; j < ecc; ++j) {
      divisor[j] = Mul(divisor[j], root);
      if (j + 1 < ecc) divisor[j] ^= divisor[j + 1];
    }
    root = Mul(root, 2);
  }
  const int shorts = blocks - total % blocks, short_data = total / blocks - ecc;
  std::vector<std::vector<uint8_t>> parts, checks;
  for (int b = 0, at = 0; b < blocks; ++b) {
    const int n = short_data + (b < shorts ? 0 : 1);
    parts.emplace_back(stream.begin() + at, stream.begin() + at + n);
    at += n;
    std::vector<uint8_t> rem(ecc, 0);
    for (uint8_t byte : parts.back()) {
      const uint8_t f = byte ^ rem[0];
      rem.erase(rem.begin());
      rem.push_back(0);
      for (int i = 0; i < ecc; ++i) rem[i] ^= Mul(divisor[i], f);
    }
    checks.push_back(rem);
  }
  std::vector<uint8_t> words;
  for (int i = 0; i <= short_data; ++i)
    for (auto &p : parts)
      if (i < static_cast<int>(p.size())) words.push_back(p[i]);
  for (int i = 0; i < ecc; ++i)
    for (auto &c : checks) words.push_back(c[i]);

  const int n = version * 4 + 17;
  code.size = n;
  code.dots.assign(n * n, 0);
  std::vector<uint8_t> fixed(n * n, 0);
  auto set = [&](int x, int y, bool dark) {
    if (x < 0 || y < 0 || x >= n || y >= n) return;
    code.dots[y * n + x] = dark;
    fixed[y * n + x] = 1;
  };
  for (int i = 0; i < n; ++i) { set(6, i, i % 2 == 0); set(i, 6, i % 2 == 0); }
  for (auto [cx, cy] : {std::pair<int, int>{3, 3}, {n - 4, 3}, {3, n - 4}})
    for (int dy = -4; dy <= 4; ++dy)
      for (int dx = -4; dx <= 4; ++dx) {
        const int d = std::max(std::abs(dx), std::abs(dy));
        set(cx + dx, cy + dy, d != 2 && d != 4);
      }
  if (version >= 2) {
    const int count = version / 7 + 2;
    const int step = (version * 4 + count * 2 + 1) / (count * 2 - 2) * 2;
    std::vector<int> pos(count, 6);
    for (int i = count - 1, p = n - 7; i > 0; --i, p -= step) pos[i] = p;
    for (int i = 0; i < count; ++i)
      for (int j = 0; j < count; ++j) {
        if ((!i && !j) || (!i && j == count - 1) || (i == count - 1 && !j)) continue;
        for (int dy = -2; dy <= 2; ++dy)
          for (int dx = -2; dx <= 2; ++dx)
            set(pos[i] + dx, pos[j] + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
      }
  }
  // Format bits for level L, mask 0.
  int rem = 1 << 3;
  for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
  const int format = ((1 << 3) << 10 | rem) ^ 0x5412;
  auto bit = [&](int i) { return (format >> i) & 1; };
  for (int i = 0; i <= 5; ++i) set(8, i, bit(i));
  set(8, 7, bit(6)); set(8, 8, bit(7)); set(7, 8, bit(8));
  for (int i = 9; i < 15; ++i) set(14 - i, 8, bit(i));
  for (int i = 0; i < 8; ++i) set(n - 1 - i, 8, bit(i));
  for (int i = 8; i < 15; ++i) set(8, n - 15 + i, bit(i));
  set(8, n - 8, true);
  if (version >= 7) {
    int r = version;
    for (int i = 0; i < 12; ++i) r = (r << 1) ^ ((r >> 11) * 0x1f25);
    const long bits = static_cast<long>(version) << 12 | r;
    for (int i = 0; i < 18; ++i) {
      const int a = n - 11 + i % 3, b = i / 3;
      set(a, b, (bits >> i) & 1);
      set(b, a, (bits >> i) & 1);
    }
  }
  size_t at = 0;
  for (int right = n - 1; right >= 1; right -= 2) {
    if (right == 6) right = 5;
    for (int step = 0; step < n; ++step)
      for (int j = 0; j < 2; ++j) {
        const int x = right - j;
        const int y = ((right + 1) & 2) == 0 ? n - 1 - step : step;
        if (fixed[y * n + x]) continue;
        bool dark = false;
        if (at < words.size() * 8) { dark = (words[at >> 3] >> (7 - (at & 7))) & 1; ++at; }
        code.dots[y * n + x] = dark ^ ((x + y) % 2 == 0);
      }
  }
  return code;
}

}  // namespace foxqr
