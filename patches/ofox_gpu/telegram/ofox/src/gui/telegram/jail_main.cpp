// SPDX-License-Identifier: Apache-2.0
// Trusted, non-setuid launcher run by root recovery for the Telegram worker.
// Adapted from AERA Recovery's jail_main.cpp (via the OrangeFox browser patch).
// Usage: fox-telegram-jail /tmp/fox-tg-XXXXXX STATEBASE   (IPC on fd 4)
#include "jail_policy.hpp"
#include <libminijail.h>
#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <string>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/system_properties.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SYS_close_range
#define SYS_close_range 436
#endif

static constexpr uid_t kUid = 99091;
static constexpr gid_t kSdcardGid = 1015;
static constexpr gid_t kMediaRwGid = 1023;
static constexpr gid_t kInetGid = 3003;
static void Die(const char *message) { perror(message); _exit(78); }
static void Check(int result, const char *what) { if (result < 0) Die(what); }
static void CloseUnrelatedDescriptors() {
  if (!syscall(SYS_close_range, 5U, ~0U, 0)) return;
  if (errno != ENOSYS) Die("close unrelated descriptors");

  const int directory = open("/proc/self/fd",
      O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (directory < 0) Die("open descriptor directory");
  DIR *entries = fdopendir(directory);
  if (!entries) {
    close(directory);
    Die("read descriptor directory");
  }
  const int iterator = dirfd(entries);
  errno = 0;
  while (dirent *entry = readdir(entries)) {
    char *end = nullptr;
    const long descriptor = strtol(entry->d_name, &end, 10);
    if (*entry->d_name && end && !*end && descriptor >= 5 &&
        descriptor != iterator) {
      close(static_cast<int>(descriptor));
    }
    errno = 0;
  }
  if (errno) {
    closedir(entries);
    Die("enumerate descriptors");
  }
  closedir(entries);
}
static bool SupportsProcSubsetPid() {
  utsname version{};
  unsigned major = 0;
  unsigned minor = 0;
  return !uname(&version) &&
      sscanf(version.release, "%u.%u", &major, &minor) == 2 &&
      (major > 5 || (major == 5 && minor >= 8));
}
static volatile sig_atomic_t stopping;
static void Stop(int) { stopping = 1; }
static bool WriteFile(const std::string &path, const char *value) {
  int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) return false;
  const auto size = strlen(value);
  const bool ok = write(fd, value, size) == static_cast<ssize_t>(size);
  close(fd); return ok;
}
// Opens (creating if needed) parent/name without following symlinks.
static int Subdirectory(int parent, const char *name, mode_t mode) {
  if (parent < 0) return -1;
  if (mkdirat(parent, name, mode) && errno != EEXIST) { close(parent); return -1; }
  const int child = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  close(parent);
  return child;
}
static int Directory(const char *path) {
  return open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}
// Small data: base is /virtual_sd or /data, chosen by recovery (storage.hpp).
static std::string PrepareState(const std::string &base, const char *folder) {
  const int state = Subdirectory(Subdirectory(Directory(base.c_str()), folder, 0700),
                                 "state", 0700);
  if (state < 0 || fchown(state, kUid, kUid) || fchmod(state, 0700)) Die("Telegram state folder");
  // Mount point for the cache on /sdcard.
  if (mkdirat(state, "files", 0700) && errno != EEXIST) Die("Telegram cache mount point");
  close(state);
  return base + "/" + folder + "/state";
}
// /sdcard can be a link, and the no-follow opens below need the real folder.
static std::string RealFolder(const char *path) {
  char *real = realpath(path, nullptr);
  if (!real) Die("storage is not available");
  const std::string result = real;
  free(real);
  return result;
}
// Downloads, and TDLib's file cache, which holds a copy of every one of them.
// Fails rather than falling back to RAM, where "saved" files would disappear.
static void PrepareDownloads(const std::string &storage, const char *name) {
  const int downloads = Subdirectory(Subdirectory(Directory(storage.c_str()), "AERA", 0770),
                                     name, 0770);
  if (downloads < 0 || fchown(downloads, kUid, kMediaRwGid) || fchmod(downloads, 02770))
    Die("Telegram download folder");
  const int cache = Subdirectory(downloads, ".cache", 0700);  // closes downloads
  if (cache < 0 || fchown(cache, kUid, kUid) || fchmod(cache, 0700))
    Die("Telegram cache folder");
  close(cache);
}
static void WriteResolverConfig(int root) {
  const int etc = openat(root, "etc", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (etc < 0) Die("resolver directory");
  std::string contents;
  const char *keys[] = {"net.dns1", "net.dns2"};
  for (const char *key : keys) {
    char value[PROP_VALUE_MAX]{};
    if (__system_property_get(key, value) <= 0) continue;
    in_addr address4{};
    in6_addr address6{};
    if (inet_pton(AF_INET, value, &address4) != 1 &&
        inet_pton(AF_INET6, value, &address6) != 1) continue;
    const std::string line = std::string("nameserver ") + value + "\n";
    if (contents.find(line) == std::string::npos) contents += line;
  }
  if (contents.empty()) contents = "nameserver 1.1.1.1\nnameserver 8.8.8.8\n";
  const int output = openat(etc, "resolv.conf",
                            O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
  close(etc);
  if (output < 0) Die("resolver file");
  size_t offset = 0;
  while (offset < contents.size()) {
    const ssize_t written = write(output, contents.data() + offset, contents.size() - offset);
    if (written < 0 && errno == EINTR) continue;
    if (written <= 0) { close(output); Die("resolver write"); }
    offset += static_cast<size_t>(written);
  }
  close(output);
}
// Root supervisor runs no Telegram code and accepts no commands. Its only
// job is to bound memory and reclaim this exact process tree, even if WebKit
// crashes or the native UI disappears. No PID/user namespace is required.
static void Supervise(const std::string &root, const char *memory_limit) {
  const std::string name = root.substr(5) + "-" + std::to_string(getpid());
  const std::string tasks = "/dev/cg2_bpf/" + name;
  const std::string memory = "/dev/memcg/" + name;
  bool limited = !mkdir(tasks.c_str(), 0700);
  if (limited && mkdir(memory.c_str(), 0700)) { rmdir(tasks.c_str()); limited = false; }
  if (limited && !WriteFile(memory + "/memory.limit_in_bytes", memory_limit)) {
    rmdir(memory.c_str()); rmdir(tasks.c_str()); limited = false;
  }
  int killer = -1;
  if (limited) {
    WriteFile(memory + "/memory.memsw.limit_in_bytes", memory_limit);
    const int kill_file = open((tasks + "/cgroup.kill").c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (kill_file >= 0) { killer = fcntl(kill_file, F_DUPFD_CLOEXEC, 5); close(kill_file); }
  } else {
    fprintf(stderr, "Telegram: no memory cgroup, running without a memory limit\n");
  }
  struct sigaction action{}; action.sa_handler = Stop; sigemptyset(&action.sa_mask);
  for (int signal : {SIGTERM, SIGINT, SIGHUP}) Check(sigaction(signal, &action, nullptr), "supervisor signals");
  const pid_t parent = getppid();
  Check(prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0), "supervisor lifetime");
  if (getppid() != parent) stopping = 1;
  const pid_t child = fork();
  if (child < 0) {
    if (limited) { rmdir(memory.c_str()); rmdir(tasks.c_str()); }
    Die("Telegram fork");
  }
  if (!child) {
    for (int signal : {SIGTERM, SIGINT, SIGHUP}) ::signal(signal, SIG_DFL);
    Check(setsid(), "private Telegram process group");
    if (limited && (!WriteFile(tasks + "/cgroup.procs", "0") ||
                    !WriteFile(memory + "/cgroup.procs", "0")))
      Die("join Telegram resource groups");
    if (killer >= 0) close(killer);
    return;
  }
  // The supervisor must not keep the UI connection alive after worker exit.
  close(4);
  int status = 0;
  while (!stopping) {
    const auto result = waitpid(child, &status, WNOHANG);
    if (result == child) break;
    if (result < 0 && errno != EINTR) { stopping = 1; break; }
    usleep(100000);
  }
  // Newer kernels provide atomic cgroup tree termination. Linux 5.10 devices
  // use the dedicated process group instead; the seccomp policy denies
  // setsid/setpgid after sandbox entry, so descendants cannot escape it.
  if (killer >= 0) {
    if (write(killer, "1", 1) != 1) Die("stop Telegram process tree");
    close(killer);
  } else {
    if (kill(-child, SIGKILL) && errno != ESRCH) Die("stop Telegram process group");
    if (kill(child, SIGKILL) && errno != ESRCH) Die("stop Telegram leader");
  }
  if (stopping) while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
  if (limited) {
    bool removed_memory = false, removed_tasks = false;
    for (int attempt = 0; attempt < 50 && (!removed_memory || !removed_tasks); ++attempt) {
      if (!removed_memory) removed_memory = !rmdir(memory.c_str());
      if (!removed_tasks) removed_tasks = !rmdir(tasks.c_str());
      if (!removed_memory || !removed_tasks) usleep(100000);
    }
    if (!removed_memory || !removed_tasks) fprintf(stderr, "Telegram resource group cleanup incomplete\n");
  }
  _exit(!stopping && WIFEXITED(status) ? WEXITSTATUS(status) : 78);
}
int main(int argc, char **argv) {
  if ((argc != 3 && argc != 4) || getuid() || geteuid()) {
    fprintf(stderr, "Usage (root recovery only): fox-telegram-jail RUNTIME STATEBASE [telegram|signal]\n");
    return 78;
  }
  const std::string root = argv[1], base = argv[2];
  if (base != "/virtual_sd" && base != "/data") return 78;
  const std::string service = argc == 4 ? argv[3] : "telegram";
  if (service != "telegram" && service != "signal") return 78;
  const bool signal_service = service == "signal";
  const char *folder = signal_service ? "fox-signal" : "fox-telegram";
  const std::string title = signal_service ? "Signal" : "Telegram";
  const std::string expected = "/tmp/fox-tg-";
  if (root.size() != expected.size() + 6 || root.compare(0, expected.size(), expected) ||
      !std::all_of(root.begin() + expected.size(), root.end(),
                   [](unsigned char c) { return std::isalnum(c); })) return 78;
  const int directory = Directory(root.c_str());
  struct stat info{}; struct statfs filesystem{};
  if (directory < 0 || fstat(directory, &info)) Die("private RAM runtime");
  const mode_t runtime_mode = info.st_mode & 0777;
  if (info.st_uid || (runtime_mode != 0700 && runtime_mode != 0755) ||
      fstatfs(directory, &filesystem) ||
      (filesystem.f_type != 0x01021994 && filesystem.f_type != 0x858458f6)) Die("private RAM runtime");
  for (const char *name : {"etc", "proc", "tmp", "dev", "state", "sdcard", "downloads"}) {
    if (mkdirat(directory, name, 0755) && errno != EEXIST) Die("runtime directory");
    struct stat child{};
    if (fstatat(directory, name, &child, AT_SYMLINK_NOFOLLOW) || !S_ISDIR(child.st_mode) || child.st_uid)
      Die("unsafe runtime directory");
  }
  WriteResolverConfig(directory);
  Check(fchmod(directory, 0755), "runtime root permissions");
  close(directory);
  const std::string state = PrepareState(base, folder);
  const std::string storage = RealFolder("/sdcard");
  PrepareDownloads(storage, title.c_str());
  Supervise(root, "536870912");
  rlimit files{512U, 512U}, processes{96U, 96U}, core{0, 0}, size{4ULL << 30, 4ULL << 30};
  Check(setrlimit(RLIMIT_NOFILE, &files), "file descriptor limit");
  Check(setrlimit(RLIMIT_NPROC, &processes), "process limit");
  Check(setrlimit(RLIMIT_CORE, &core), "core limit");
  Check(setrlimit(RLIMIT_FSIZE, &size), "file size limit");
  close(3);
  CloseUnrelatedDescriptors();
  auto *jail = minijail_new();
  if (!jail) Die("minijail_new");
  minijail_namespace_vfs(jail);
  minijail_namespace_uts(jail);
  Check(minijail_namespace_set_hostname(jail, "fox-telegram"), "private hostname");
  Check(minijail_enter_chroot(jail, root.c_str()), "private filesystem");
  Check(minijail_bind(jail, root.c_str(), "/", 0), "read-only runtime");
  const unsigned long flags = MS_NOSUID | MS_NODEV | MS_NOEXEC;
  const char *proc_options = SupportsProcSubsetPid() ? "hidepid=2,subset=pid" : "hidepid=2";
  Check(minijail_mount_with_data(jail, "proc", "/proc", "proc", flags | MS_RDONLY, proc_options),
        "private proc view");
  Check(minijail_mount_with_data(jail, "tmpfs", "/tmp", "tmpfs", flags, "size=64M,mode=1777"),
        "private temporary storage");
  Check(minijail_mount_with_data(jail, "tmpfs", "/dev", "tmpfs", MS_NOSUID | MS_NOEXEC,
                                 "size=1M,mode=0755"), "private devices");
  for (const char *device : {"/dev/null", "/dev/zero", "/dev/urandom", "/dev/random"})
    Check(minijail_bind(jail, device, device, 1), "safe character device");
  Check(minijail_bind(jail, state.c_str(), "/state", 1), "Telegram state");
  const std::string cache = storage + "/AERA/" + title + "/.cache";
  Check(minijail_bind(jail, cache.c_str(), "/state/files", 1), "Telegram file cache");
  // Read-only: files the user picks to send.
  Check(minijail_bind(jail, storage.c_str(), "/sdcard", 0), "storage");
  const std::string downloads = storage + "/AERA/" + title;
  Check(minijail_bind(jail, downloads.c_str(), "/downloads", 1), "downloads");
  minijail_change_uid(jail, kUid);
  minijail_change_gid(jail, kUid);
  const gid_t groups[] = {kInetGid, kMediaRwGid, kSdcardGid};
  minijail_set_supplementary_gids(jail, 3, groups);
  minijail_use_caps(jail, 0);
  minijail_no_new_privs(jail);
  auto policy = foxtg_jail::Policy();
  sock_fprog filter{static_cast<unsigned short>(policy.size()), policy.data()};
  minijail_set_seccomp_filters(jail, &filter);
  minijail_use_seccomp_filter(jail);
  // Any failed mount, privilege drop or filter load terminates the helper.
  minijail_enter(jail);
  Check(prctl(PR_SET_DUMPABLE, 0, 0, 0, 0), "non-dumpable process");
  char *const environment[] = {
    const_cast<char *>("PATH=/usr/bin"), const_cast<char *>("HOME=/tmp"),
    const_cast<char *>("TMPDIR=/tmp"), const_cast<char *>("LANG=C.UTF-8"), nullptr};
  const char *program = "/usr/bin/aera-telegram";
  char *const arguments[] = {const_cast<char *>(program),
                             const_cast<char *>("--isolated-ipc-v1"), nullptr};
  execve(program, arguments, environment);
  Die("exec isolated Telegram");
}
