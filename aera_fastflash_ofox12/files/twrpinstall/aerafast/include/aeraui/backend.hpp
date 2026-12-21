/* SPDX-License-Identifier: Apache-2.0
 *
 * Minimal stand-in for AERA's aeraui/backend.hpp.
 *
 * The AERA payload pipeline (payload_*.hpp / payload_*.cpp) is copied into this
 * tree, with the unused extract-to-file code removed. The only thing it needs from the rest of AERA is the
 * handful of plain types below, so they are provided here instead of dragging
 * the whole AERA UI/backend into OrangeFox.
 */
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace aeraui {

enum class PayloadPhase { Queued, Preparing, Writing, Written, Verifying, Verified, Failed, NotFlashed };

struct PayloadPartitionProgress {
  std::string name;
  uint64_t bytes = 0;
  uint64_t done = 0;
  PayloadPhase phase = PayloadPhase::Queued;
};

struct PayloadFlashProgress {
  bool available = false;
  unsigned lanes = 0;
  std::vector<PayloadPartitionProgress> partitions;
};

// One resolved flash destination for one payload image.
struct PayloadFlashTarget {
  std::string name;    // bare payload partition name
  std::string path;    // block node (raw) or mapped dm node (logical)
  std::string reason;  // why there is no target, when path is empty
  uint64_t bytes = 0;  // capacity of a raw target
  uint64_t device = 0; // st_rdev of a raw target
  bool raw = false;    // true: physical partition, false: logical (Super) node
};

// AERA's "keep my abl / recovery / splash" user preferences. OrangeFox has its
// own recovery-preservation flow (pre/post ROM flash scripts), so none of these
// are active here.
enum class Preference { kPreserveAbl, kPreserveRecovery, kPreserveSplash };
inline bool RecoveryPreference(Preference) { return false; }
inline bool RecoveryAblPreservationSupported() { return false; }
inline bool RecoveryPreservationSupported() { return false; }
inline bool RecoverySplashPreservationSupported() { return false; }

}  // namespace aeraui
