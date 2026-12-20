/* SPDX-License-Identifier: Apache-2.0
 *
 * Stand-in for AERA's aera_image_flash_geometry.hpp (not part of the upload).
 * Only BlockRequiresExactCapacity() is used by payload_targets.cpp. Policy as
 * documented in payload_targets.hpp:
 *   - a real kernel partition has a fixed capacity: the image may be smaller
 *   - a device-mapper node (Super logical partition) must match the image size
 *     exactly
 *   - anything else (whole disk, unknown node) is rejected
 */
#pragma once
#include <string>
#include <unistd.h>

namespace aera {
inline bool BlockRequiresExactCapacity(const std::string &sysfs_node, bool &exact) {
  if (access((sysfs_node + "/partition").c_str(), F_OK) == 0) { exact = false; return true; }
  if (access((sysfs_node + "/dm").c_str(), F_OK) == 0) { exact = true; return true; }
  return false;
}
}  // namespace aera
