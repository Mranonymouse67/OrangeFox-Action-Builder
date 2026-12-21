/* Copyright (C) 2026 AERA Recovery Project contributors
 * SPDX-License-Identifier: Apache-2.0 */
#include "payload_inspector.hpp"
#include "payload_extract.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>
#include <openssl/sha.h>
#include <ziparchive/zip_archive.h>

namespace aeraui::payload {
namespace {
using chromeos_update_engine::DeltaArchiveManifest;
using chromeos_update_engine::PartitionUpdate;
constexpr uint64_t kOperationLimit = 64ULL * 1024 * 1024;
struct Fd {
  int value;
  ~Fd() { if (value >= 0) close(value); }
};
struct Archive {
  ZipArchiveHandle value = nullptr;
  ~Archive() { if (value) CloseArchive(value); }
};
bool Read(int fd, uint64_t offset, void *data, size_t length) {
  auto *p = static_cast<uint8_t *>(data);
  while (length) {
    const auto n = pread64(fd, p, length, offset);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    p += n; length -= n; offset += n;
  }
  return true;
}
bool Hash(const void *data, size_t length, const std::string &expected) {
  uint8_t hash[SHA256_DIGEST_LENGTH];
  return expected.size() == sizeof(hash) && SHA256(static_cast<const uint8_t *>(data), length, hash) &&
      memcmp(hash, expected.data(), sizeof(hash)) == 0;
}
uint64_t Big(const uint8_t *p, unsigned bytes) {
  uint64_t value = 0;
  while (bytes--) value = (value << 8) | *p++;
  return value;
}
}

std::string ExtractionError(const PartitionUpdate &p, uint64_t block, uint64_t data_size) {
  const auto &name = p.partition_name();
  if (name.empty() || name.size() > 128 ||
      name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
    return "Invalid partition name";
  if (!block || block > 1024 * 1024 || (block & (block - 1))) return "Unsupported block size";
  if (p.has_old_partition_info()) return "Requires an existing source image";
  const auto size = p.new_partition_info().size();
  if (!size || size > INT64_MAX || size % block || p.new_partition_info().hash().size() != SHA256_DIGEST_LENGTH)
    return "Missing or unsupported image size / SHA-256";
  std::vector<std::pair<uint64_t, uint64_t>> ranges;
  for (const auto &op : p.operations()) {
    const int type = op.type();
    if ((type != 0 && type != 1 && type != 6 && type != 7 && type != 8 && type != 14) ||
        op.src_extents_size() || op.has_src_sha256_hash()) return "Requires an incremental update operation";
    uint64_t bytes = 0;
    for (const auto &e : op.dst_extents()) {
      if (!e.num_blocks() || e.start_block() >= size / block || e.num_blocks() > size / block - e.start_block())
        return "Invalid destination extent";
      const auto length = e.num_blocks() * block;
      if (length > size - bytes) return "Operation size overflow";
      bytes += length;
      ranges.emplace_back(e.start_block() * block, (e.start_block() + e.num_blocks()) * block);
      if (ranges.size() > 1000000) return "Too many image extents";
    }
    if (!bytes) return "Empty destination operation";
    if (type == 6 || type == 7) {
      if (op.data_length()) return "Unexpected data in a zero operation";
    } else {
      if (bytes > kOperationLimit || !op.data_length() || op.data_length() > kOperationLimit)
        return "Operation exceeds the bounded extraction buffer";
      if (op.data_offset() > data_size || op.data_length() > data_size - op.data_offset())
        return "Operation data is outside the payload";
      if (op.data_sha256_hash().size() != SHA256_DIGEST_LENGTH) return "Missing operation SHA-256";
    }
  }
  std::sort(ranges.begin(), ranges.end());
  uint64_t end = 0;
  for (const auto &range : ranges) {
    if (range.first != end) return "Image has overlapping or incomplete extents";
    end = range.second;
  }
  if (end != size) return "Image requires additional generated data";
  return {};
}

bool WithValidatedPayload(const std::string &path, const std::string &manifest_hash,
                          const std::vector<std::string> &names, std::string &error,
                          const std::function<bool(int, std::string &)> &write) {
  if (!write) { error = "Missing direct writer"; return false; }
  auto fail = [&](const std::string &message) { error = message; return false; };
  if (names.empty() || names.size() > 512) return fail("No valid partition selection");
  const std::set<std::string> selected(names.begin(), names.end());
  if (selected.size() != names.size()) return fail("Duplicate partition selection");
  Fd fd{open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)};
  struct stat st{};
  if (fd.value < 0 || fstat(fd.value, &st) || !S_ISREG(st.st_mode)) return fail("Cannot open package");
  Archive archive;
  if (OpenArchiveFd(fd.value, path.c_str(), &archive.value, false)) return fail("Invalid ZIP package");
  ZipEntry64 entry{};
  std::array<uint8_t, 24> header{};
  if (FindEntry(archive.value, "payload.bin", &entry) || entry.method != kCompressStored ||
      entry.offset < 0 || entry.uncompressed_length < header.size() ||
      uint64_t(entry.offset) > uint64_t(st.st_size) || entry.uncompressed_length > uint64_t(st.st_size) - entry.offset ||
      !Read(fd.value, entry.offset, header.data(), header.size()) || memcmp(header.data(), "CrAU", 4) ||
      Big(header.data() + 4, 8) != 2) return fail("Unsupported or truncated payload");
  const auto manifest_size = Big(header.data() + 12, 8);
  const auto data_start = header.size() + manifest_size + Big(header.data() + 20, 4);
  if (!manifest_size || manifest_size > kOperationLimit || data_start > entry.uncompressed_length)
    return fail("Invalid payload header");
  std::string bytes(manifest_size, '\0');
  if (!Read(fd.value, entry.offset + header.size(), bytes.data(), bytes.size()) ||
      !Hash(bytes.data(), bytes.size(), manifest_hash)) return fail("Package changed since review; open it again");
  DeltaArchiveManifest manifest;
  if (!manifest.ParseFromString(bytes) || manifest.partitions_size() > 512) return fail("Invalid payload manifest");
  std::vector<const PartitionUpdate *> partitions;
  std::set<std::string> unique;
  uint64_t total = 0;
  for (const auto &p : manifest.partitions()) {
    if (!unique.insert(p.partition_name()).second) return fail("Duplicate partition in manifest");
    for (const auto &op : p.operations())
      if (p.has_old_partition_info() || op.src_extents_size() || op.has_src_sha256_hash() ||
          (op.type() != 0 && op.type() != 1 && op.type() != 6 && op.type() != 7 && op.type() != 8 && op.type() != 14))
        return fail("Incremental payloads are not supported by High-speed flash");
    if (!selected.count(p.partition_name())) continue;
    auto reason = ExtractionError(p, manifest.block_size(), entry.uncompressed_length - data_start);
    if (!reason.empty()) return fail(p.partition_name() + ": " + reason);
    if (p.new_partition_info().size() > UINT64_MAX / 2 - total) return fail("Selected sizes overflow");
    total += p.new_partition_info().size(); partitions.push_back(&p);
  }
  if (partitions.size() != names.size()) return fail("Selected partition is missing from payload");
  // Keep the validated ZIP descriptor open for the entire direct transaction.
  // No extraction directory, temporary image, or free-space requirement.
  return write(fd.value, error);
}
} // namespace aeraui::payload
