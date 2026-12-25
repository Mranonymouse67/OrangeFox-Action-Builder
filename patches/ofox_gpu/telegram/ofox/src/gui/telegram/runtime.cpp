// SPDX-License-Identifier: Apache-2.0
// Adapted from AERA Recovery's runtime unpacker (via the OrangeFox Telegram patch).
#include "runtime.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <mutex>
#include <openssl/evp.h>
#include <set>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <unistd.h>
#include <vector>
extern "C" {
#include <xz.h>
}

namespace foxtg {
namespace {
constexpr unsigned long kTmpfs = 0x01021994, kRamfs = 0x858458f6;
struct FD {
  int value;
  explicit FD(int v = -1) : value(v) {}
  ~FD() { if (value >= 0) close(value); }
  FD(const FD &) = delete;
  FD &operator=(const FD &) = delete;
};
struct Hash {
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  bool ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1;
  ~Hash() { EVP_MD_CTX_free(ctx); }
  void Add(const void *data, size_t bytes) {
    ok = ok && EVP_DigestUpdate(ctx, data, bytes) == 1;
  }
  bool Matches(const char *expected) {
    unsigned char result[EVP_MAX_MD_SIZE]; unsigned length = 0;
    if (!ok || EVP_DigestFinal_ex(ctx, result, &length) != 1 || length != 32) return false;
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < length; ++i)
      if (expected[i * 2] != hex[result[i] >> 4] ||
          expected[i * 2 + 1] != hex[result[i] & 15]) return false;
    return expected[64] == '\0';
  }
};
bool PathSafe(const std::string &path) {
  if (path.empty() || path.size() >= 240 || path.front() == '/' ||
      path.back() == '/' || path.find('\0') != std::string::npos) return false;
  size_t pos = 0;
  while (pos < path.size()) {
    auto end = path.find('/', pos);
    const auto part = path.substr(pos, end - pos);
    if (part.empty() || part == "." || part == "..") return false;
    if (end == std::string::npos) break;
    pos = end + 1;
  }
  return true;
}
// Traversal is relative to our private root. No existing symlink is followed.
int Parent(int root, const std::string &path) {
  int directory = dup(root);
  size_t pos = 0;
  while (directory >= 0) {
    auto end = path.find('/', pos);
    if (end == std::string::npos) return directory;
    const auto part = path.substr(pos, end - pos);
    if (mkdirat(directory, part.c_str(), 0755) != 0 && errno != EEXIST) {
      close(directory); return -1;
    }
    const int next = openat(directory, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(directory); directory = next; pos = end + 1;
  }
  return -1;
}
void ClearDirectory(int root) {
  DIR *directory = fdopendir(dup(root));
  if (!directory) return;
  while (auto *entry = readdir(directory)) {
    if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
    struct stat info{};
    if (fstatat(root, entry->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0) continue;
    if (S_ISDIR(info.st_mode)) {
      FD sub(openat(root, entry->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
      if (sub.value >= 0) ClearDirectory(sub.value);
      unlinkat(root, entry->d_name, AT_REMOVEDIR);
    } else unlinkat(root, entry->d_name, 0);
  }
  closedir(directory);
}
struct Reader {
  struct xz_dec *decoder = nullptr;
  struct xz_buf buffer{};
  Preparation &state;
  Hash hash;
  const Spec &spec;
  uint64_t total = 0;
  bool ended = false;
  Reader(const uint8_t *data, size_t size, Preparation &s,
         const Spec &runtime) : state(s), spec(runtime) {
    static std::once_flag crc_initialized;
    std::call_once(crc_initialized, xz_crc32_init);
    decoder = xz_dec_init(XZ_DYNALLOC, 64U * 1024 * 1024);
    buffer.in = data; buffer.in_size = size;
  }
  ~Reader() { if (decoder) xz_dec_end(decoder); }
  bool Read(void *output, size_t size) {
    if (!decoder || ended || total + size > spec.expanded_bytes) return false;
    buffer.out = static_cast<uint8_t *>(output); buffer.out_pos = 0; buffer.out_size = size;
    while (buffer.out_pos < size) {
      if (state.cancel.load()) return false;
      const size_t old_in = buffer.in_pos, old_out = buffer.out_pos;
      auto result = xz_dec_run(decoder, &buffer);
      if (result == XZ_STREAM_END) { ended = true; break; }
      if (result != XZ_OK || (old_in == buffer.in_pos && old_out == buffer.out_pos)) return false;
    }
    if (buffer.out_pos != size) return false;
    total += size; hash.Add(output, size);
    state.progress.store(static_cast<unsigned>(total * 100 / spec.expanded_bytes));
    return true;
  }
  bool Finish() {
    if (total != spec.expanded_bytes) return false;
    uint8_t extra;
    buffer.out = &extra; buffer.out_pos = 0; buffer.out_size = 1;
    if (!ended) ended = xz_dec_run(decoder, &buffer) == XZ_STREAM_END;
    return ended && !buffer.out_pos && buffer.in_pos == buffer.in_size &&
           hash.Matches(spec.expanded_hash.c_str());
  }
};
uint64_t Little(const uint8_t *p, unsigned count) {
  uint64_t result = 0;
  for (unsigned i = 0; i < count; ++i) result |= uint64_t(p[i]) << (8 * i);
  return result;
}
bool Extract(Reader &reader, int root, const Spec &spec) {
  std::array<uint8_t, 12> header{};
  if (!reader.Read(header.data(), header.size()) || memcmp(header.data(), "AERAWEB1", 8) ||
      Little(header.data() + 8, 4) != spec.member_count || spec.member_count > 4096) return false;
  std::set<std::string> names;
  std::vector<std::pair<std::string, std::string>> aliases;
  for (uint32_t i = 0; i < spec.member_count; ++i) {
    if (!reader.Read(header.data(), header.size())) return false;
    size_t length = Little(header.data(), 2);
    unsigned mode = Little(header.data() + 2, 2);
    uint64_t size = Little(header.data() + 4, 8);
    if (!length || length >= 240 || size > 512ULL * 1024 * 1024 ||
        size > spec.expanded_bytes ||
        (mode != 0 && mode != 0644 && mode != 0755)) return false;
    std::string name(length, '\0');
    if (!reader.Read(name.data(), length) || !PathSafe(name) || !names.insert(name).second) return false;
    const size_t padding = (4 - reader.total % 4) % 4;
    uint8_t zero[3]{};
    if (padding && (!reader.Read(zero, padding) || zero[0] || zero[1] || zero[2])) return false;
    FD parent(Parent(root, name));
    if (parent.value < 0) return false;
    const auto leaf = name.substr(name.find_last_of('/') + 1);
    if (!mode) {
      if (!size || size >= 240) return false;
      std::string target(size, '\0');
      if (!reader.Read(target.data(), size) || !PathSafe(target)) return false;
      aliases.emplace_back(name, target);
      continue;
    }
    FD file(openat(parent.value, leaf.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode));
    if (file.value < 0) return false;
    std::array<uint8_t, 65536> chunk{};
    while (size) {
      const size_t bytes = std::min<uint64_t>(chunk.size(), size);
      if (!reader.Read(chunk.data(), bytes)) return false;
      size_t offset = 0;
      while (offset < bytes) {
        const auto written = write(file.value, chunk.data() + offset, bytes - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        offset += written;
      }
      size -= bytes;
    }
    if (fchmod(file.value, mode) != 0) return false;
  }
  if (!reader.Finish()) return false;
  for (const auto &alias : aliases) {
    if (!names.count(alias.second)) return false;
    struct stat info{};
    if (fstatat(root, alias.second.c_str(), &info, AT_SYMLINK_NOFOLLOW) || !S_ISREG(info.st_mode)) return false;
    if (linkat(root, alias.second.c_str(), root, alias.first.c_str(), 0)) return false;
  }
  return true;
}
// Value following "key": at the top level of the manifest. Keys used here are
// unique in AERA's plugin.json.
std::string Field(const std::string &json, const char *key) {
  const std::string name = std::string("\"") + key + "\"";
  auto pos = json.find(name);
  if (pos == std::string::npos) return {};
  pos = json.find_first_not_of(" \t\r\n", pos + name.size());
  if (pos == std::string::npos || json[pos] != ':') return {};
  pos = json.find_first_not_of(" \t\r\n", pos + 1);
  if (pos == std::string::npos) return {};
  if (json[pos] == '"') {
    const auto end = json.find('"', pos + 1);
    return end == std::string::npos ? std::string() : json.substr(pos + 1, end - pos - 1);
  }
  const auto end = json.find_first_not_of("0123456789", pos);
  return json.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
}
}  // namespace

bool ReadSpec(const std::string &manifest, Spec &spec, std::string &error) {
  FD file(open(manifest.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
  if (file.value < 0) { error = "Missing " + manifest; return false; }
  std::string json;
  char chunk[4096];
  ssize_t count;
  while ((count = read(file.value, chunk, sizeof(chunk))) > 0 && json.size() < 256 * 1024)
    json.append(chunk, count);
  spec.compressed_bytes = strtoull(Field(json, "compressed").c_str(), nullptr, 10);
  spec.expanded_bytes = strtoull(Field(json, "expanded").c_str(), nullptr, 10);
  spec.member_count = strtoul(Field(json, "files").c_str(), nullptr, 10);
  spec.compressed_hash = Field(json, "sha256");
  spec.expanded_hash = Field(json, "expanded_sha256");
  if (!spec.compressed_bytes ||
      spec.compressed_bytes > 128ULL << 20 || !spec.expanded_bytes ||
      spec.expanded_bytes > 256ULL << 20 || !spec.member_count ||
      spec.compressed_hash.size() != 64 || spec.expanded_hash.size() != 64) {
    error = "The Telegram manifest in this recovery is not valid.";
    return false;
  }
  return true;
}

void RemoveRuntime(const std::string &directory) {
  const auto leaf = directory.substr(directory.find_last_of('/') + 1);
  if (leaf.size() != 13 || leaf.compare(0, 7, "fox-tg-")) return;
  FD root(open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  if (root.value < 0) return;
  ClearDirectory(root.value);
  rmdir(directory.c_str());
}

void PrepareRuntime(Preparation &state, const std::string &manifest, const std::string &selected,
                    const std::string &parent) {
  // Publishes completion on every return path. The worker never touches the GUI.
  struct Completion { Preparation &s; ~Completion() { s.done.store(true, std::memory_order_release); } } done{state};
  state.error = "Telegram runtime could not be prepared.";
  Spec spec;
  if (!ReadSpec(manifest, spec, state.error)) return;
  FD file(open(selected.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
  struct stat info{};
  if (file.value < 0 || fstat(file.value, &info) || !S_ISREG(info.st_mode) ||
      static_cast<uint64_t>(info.st_size) != spec.compressed_bytes) {
    state.error = "runtime.xz does not match this recovery build (size)."; return;
  }
  FD ram(open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  struct statfs filesystem{}; struct statvfs capacity{}; struct sysinfo memory{};
  if (ram.value < 0 || fstatfs(ram.value, &filesystem) ||
      (static_cast<unsigned long>(filesystem.f_type) != kTmpfs &&
       static_cast<unsigned long>(filesystem.f_type) != kRamfs)) {
    state.error = "Telegram expansion requires a RAM-backed temporary directory."; return;
  }
  const uint64_t reserve = spec.expanded_bytes + 128ULL * 1024 * 1024;
  if (sysinfo(&memory) || uint64_t(memory.freeram) * memory.mem_unit < reserve ||
      (static_cast<unsigned long>(filesystem.f_type) == kTmpfs &&
       (fstatvfs(ram.value, &capacity) ||
        uint64_t(capacity.f_bavail) * capacity.f_frsize < spec.expanded_bytes))) {
    state.error = "Not enough free RAM to prepare the Telegram."; return;
  }
  void *mapped = mmap(nullptr, spec.compressed_bytes, PROT_READ, MAP_PRIVATE, file.value, 0);
  if (mapped == MAP_FAILED) return;
  struct Mapping {
    void *data;
    size_t size;
    ~Mapping() { munmap(data, size); }
  } mapping{mapped, static_cast<size_t>(spec.compressed_bytes)};
  Hash compressed;
  for (uint64_t pos = 0; pos < spec.compressed_bytes; pos += 65536) {
    if (state.cancel.load()) { state.error = "Telegram preparation cancelled."; return; }
    compressed.Add(static_cast<const uint8_t *>(mapped) + pos,
                   std::min<uint64_t>(65536, spec.compressed_bytes - pos));
  }
  if (!compressed.Matches(spec.compressed_hash.c_str())) {
    state.error = "runtime.xz does not match this recovery build (hash)."; return;
  }
  std::string temporary = parent + "/fox-tg-XXXXXX";
  if (!mkdtemp(temporary.data())) return;
  FD root(open(temporary.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  Reader reader(static_cast<const uint8_t *>(mapped), spec.compressed_bytes, state, spec);
  if (root.value < 0 || !Extract(reader, root.value, spec) || state.cancel.load()) {
    RemoveRuntime(temporary);
    state.error = state.cancel.load() ? "Telegram preparation cancelled." : "Telegram runtime validation or extraction failed.";
    return;
  }
  // Publish only the complete verified tree. Ownership is still recovery root;
  // only the fixed userspace jail may execute programs from it.
  state.directory = temporary; state.verified = true; state.error.clear();
}

}  // namespace foxtg
