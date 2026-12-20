/* SPDX-License-Identifier: Apache-2.0
 *
 * Header-only DecodeZstd() with the call shape payload_extract.cpp uses, built on libzstd (already linked into recovery).
 * Placed first on the include path so the build never depends on whether the
 * tree's update_engine ships its own copy.
 */
#pragma once
#include <cstddef>
#include <vector>
#include <zstd.h>

namespace chromeos_update_engine {
template <typename Sink>
inline bool DecodeZstd(const void *in, size_t in_size, size_t out_size, Sink &&sink) {
  if (!in || !in_size || !out_size) return false;
  std::vector<unsigned char> out(out_size);
  const size_t got = ZSTD_decompress(out.data(), out.size(), in, in_size);
  if (ZSTD_isError(got) || got != out_size) return false;
  return sink(out.data(), out.size());
}
}  // namespace chromeos_update_engine
