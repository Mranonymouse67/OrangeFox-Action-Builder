/* SPDX-License-Identifier: Apache-2.0
 *
 * AERA's image-zip (fastboot-style images in a zip) inspector is not part of
 * the fast-flash path. The payload inspector only calls it when a package has
 * no payload.bin, which the OrangeFox glue already excludes.
 */
#pragma once
#include "payload_inspector.hpp"
#include <ziparchive/zip_archive.h>

namespace aeraui::payload {
inline Info InspectImageZip(ZipArchiveHandle, const std::string &) {
  Info info;
  info.error = "No payload.bin in this package.";
  return info;
}
}  // namespace aeraui::payload
