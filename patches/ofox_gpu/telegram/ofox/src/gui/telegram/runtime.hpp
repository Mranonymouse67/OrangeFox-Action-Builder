// SPDX-License-Identifier: Apache-2.0
// Adapted from AERA Recovery's runtime unpacker (via the OrangeFox browser patch).
#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace foxtg {
struct Spec {
  uint64_t compressed_bytes = 0;
  uint64_t expanded_bytes = 0;
  uint32_t member_count = 0;
  std::string compressed_hash;
  std::string expanded_hash;
};
struct Preparation {
  std::atomic<bool> cancel{false};
  std::atomic<unsigned> progress{0};
  std::atomic<bool> done{false};
  bool verified = false;
  std::string directory;
  std::string error;
};
// Reads the size/hash fields of pack.py's metadata.json.
bool ReadSpec(const std::string &manifest, Spec &spec, std::string &error);
// Verifies payload against manifest and unpacks it into parent/fox-tg-XXXXXX.
// The manifest ships inside the recovery image, so a swapped payload is rejected.
void PrepareRuntime(Preparation &state, const std::string &manifest, const std::string &payload,
                    const std::string &parent = "/tmp");
void RemoveRuntime(const std::string &directory);
}  // namespace foxtg
