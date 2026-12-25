// Where Telegram keeps its small data (login, message database, avatars and
// photo previews): /virtual_sd when it can be used, else /data. Downloads and
// TDLib's file cache are always on /sdcard, so /data has to be mounted.
#pragma once
#include <string>
#include <sys/statfs.h>
#include <unistd.h>

namespace foxtg {
// Writable, and a filesystem with owners and permissions. That rules out FAT,
// exFAT and the empty ramdisk folder left when /virtual_sd is not mounted.
inline bool Usable(const char *path) {
  struct statfs fs{};
  if (statfs(path, &fs) || access(path, W_OK)) return false;
  const unsigned long type = static_cast<unsigned long>(fs.f_type);
  return type == 0xEF53 || type == 0xF2F52010;  // ext4, f2fs
}

// The folder that gets fox-telegram/state. Empty when /data is not available.
inline std::string StateBase(const char *virtual_sd = "/virtual_sd", const char *data = "/data") {
  if (access((std::string(data) + "/media").c_str(), F_OK)) return "";
  return Usable(virtual_sd) ? virtual_sd : data;
}
}  // namespace foxtg
