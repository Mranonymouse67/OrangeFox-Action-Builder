// Deletes what can be fetched again: the message database, avatars, photo
// previews and TDLib's file cache. The login (td.binlog) and saved files stay.
// Call only while the worker is stopped. The worker can write in these folders,
// so nothing here follows a link it may have left behind.
#pragma once
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace foxtg {
inline int OpenFolder(int parent, const char *name) {
  return openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

// Removes what is inside the folder, not the folder. Consumes the descriptor.
inline bool EmptyFolder(int folder, int depth = 0) {
  DIR *entries = fdopendir(folder);
  if (!entries) { close(folder); return false; }
  bool ok = true;
  while (const dirent *e = readdir(entries)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    struct stat info{};
    if (fstatat(folder, e->d_name, &info, AT_SYMLINK_NOFOLLOW)) { ok = false; continue; }
    if (S_ISDIR(info.st_mode)) {
      const int sub = depth < 8 ? OpenFolder(folder, e->d_name) : -1;
      if (sub < 0 || !EmptyFolder(sub, depth + 1) || unlinkat(folder, e->d_name, AT_REMOVEDIR))
        ok = false;
    } else if (unlinkat(folder, e->d_name, 0)) {
      ok = false;
    }
  }
  closedir(entries);
  return ok;
}

// state is the worker's /state, cache its /state/files. Both are recovery paths.
inline bool ClearCache(const std::string &state, const std::string &cache) {
  const int root = OpenFolder(AT_FDCWD, state.c_str());
  if (root < 0) return false;
  bool ok = true;
  const int database = OpenFolder(root, "database");
  if (database >= 0) {
    for (const char *name : {"db.sqlite", "db.sqlite-wal", "db.sqlite-shm", "db.sqlite-journal"})
      if (unlinkat(database, name, 0) && errno != ENOENT) ok = false;
    close(database);
  } else if (errno != ENOENT) {
    ok = false;
  }
  for (const char *name : {"avatars", "previews"}) {
    const int folder = OpenFolder(root, name);
    if (folder >= 0) ok = EmptyFolder(folder) && ok;
    else if (errno != ENOENT) ok = false;
  }
  close(root);
  const int files = OpenFolder(AT_FDCWD, cache.c_str());
  if (files >= 0) ok = EmptyFolder(files) && ok;
  else if (errno != ENOENT) ok = false;
  return ok;
}
}  // namespace foxtg
