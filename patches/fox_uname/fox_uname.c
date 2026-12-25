/*
 * fox-uname <program> [args...]
 * Runs a zip installer so that uname() reports ro.orangefox.kernel (the kernel in
 * the boot partition) instead of the recovery's own kernel. Only that process tree
 * is affected. Any setup failure runs the program unchanged.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/elf.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#if defined(__aarch64__)
#define NATIVE_ARCH AUDIT_ARCH_AARCH64
#define COMPAT_ARCH AUDIT_ARCH_ARM
#define COMPAT_UNAME 122
#else
#define NATIVE_ARCH AUDIT_ARCH_X86_64
#define COMPAT_ARCH AUDIT_ARCH_I386
#define COMPAT_UNAME 122
#endif

/* address of the first syscall argument of a stopped tracee */
static uint64_t first_arg(pid_t pid) {
  uint64_t regs[64] = {0};
  struct iovec io = {regs, sizeof(regs)};
  if (ptrace(PTRACE_GETREGSET, pid, (void*)NT_PRSTATUS, &io)) return 0;
#if defined(__aarch64__)
  if (io.iov_len == 18 * 4) return ((uint32_t*)regs)[0]; /* 32-bit ARM: r0 */
  return regs[0];
#else
  if (io.iov_len == 17 * 4) return ((uint32_t*)regs)[0]; /* i386: ebx */
  return regs[14];                                       /* rdi */
#endif
}

static void trace(pid_t target, int ready, const char* release) {
  const long options = PTRACE_O_TRACESECCOMP | PTRACE_O_TRACEFORK | PTRACE_O_TRACEVFORK |
                       PTRACE_O_TRACECLONE | PTRACE_O_TRACEEXEC | PTRACE_O_TRACESYSGOOD;
  if (ptrace(PTRACE_SEIZE, target, 0, (void*)options)) _exit(1);
  if (write(ready, "y", 1) != 1) _exit(1);
  close(ready);

  static struct { pid_t pid; uint64_t buf; } pending[64];
  char value[65] = {0};
  strncpy(value, release, sizeof(value) - 1);

  for (;;) {
    int status;
    pid_t pid = waitpid(-1, &status, __WALL);
    if (pid < 0) {
      if (errno == EINTR) continue;
      _exit(0); /* every tracee is gone */
    }
    if (!WIFSTOPPED(status)) continue;
    const int sig = WSTOPSIG(status), event = status >> 16;
    if (event == PTRACE_EVENT_SECCOMP) {
      for (int i = 0; i < 64; i++)
        if (!pending[i].pid || pending[i].pid == pid) {
          pending[i].pid = pid;
          pending[i].buf = first_arg(pid);
          break;
        }
      ptrace(PTRACE_SYSCALL, pid, 0, 0); /* stop again when uname returns */
    } else if (sig == (SIGTRAP | 0x80)) {
      for (int i = 0; i < 64; i++)
        if (pending[i].pid == pid) {
          /* struct utsname: sysname[65], nodename[65], release[65] */
          struct iovec local = {value, sizeof(value)};
          struct iovec remote = {(void*)(uintptr_t)(pending[i].buf + 130), sizeof(value)};
          if (pending[i].buf) syscall(__NR_process_vm_writev, pid, &local, 1, &remote, 1, 0);
          pending[i].pid = 0;
          break;
        }
      ptrace(PTRACE_CONT, pid, 0, 0);
    } else if (event == PTRACE_EVENT_STOP) {
      if (sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU)
        ptrace(PTRACE_LISTEN, pid, 0, 0);
      else
        ptrace(PTRACE_CONT, pid, 0, 0);
    } else {
      ptrace(PTRACE_CONT, pid, 0, (void*)(long)(event ? 0 : sig));
    }
  }
}

/* The tracer is a detached grandchild, so the installer keeps our pid and exit status. */
static int start_tracer(const char* release) {
  int ready[2];
  const pid_t target = getpid();
  if (pipe2(ready, O_CLOEXEC)) return 0;
  const pid_t middle = fork();
  if (middle == 0) {
    if (fork() != 0) _exit(0);
    close(ready[0]);
    /* do not hold recovery's progress pipe open */
    const int out = fcntl(ready[1], F_DUPFD_CLOEXEC, 1000);
    for (int fd = 0; fd < 1000; fd++) close(fd);
    open("/dev/null", O_RDWR);
    trace(target, out, release);
  }
  close(ready[1]);
  if (middle > 0) waitpid(middle, 0, 0);
  char c = 0;
  const int ok = read(ready[0], &c, 1) == 1;
  close(ready[0]);
  return ok;
}

static void filter_uname(void) {
  struct sock_filter code[] = {
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, NATIVE_ARCH, 0, 3),
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_uname, 5, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, COMPAT_ARCH, 0, 2),
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, COMPAT_UNAME, 1, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRACE),
  };
  struct sock_fprog prog = {sizeof(code) / sizeof(code[0]), code};
  if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog)) perror("fox-uname: seccomp");
}

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  char release[92] = {0};
#ifdef __ANDROID__
  __system_property_get("ro.orangefox.kernel", release);
#else
  const char* env = getenv("FOX_UNAME_RELEASE"); /* host tests only */
  if (env) strncpy(release, env, sizeof(release) - 1);
#endif
  struct utsname now;
  if (release[0] && !uname(&now) && strcmp(now.release, release) && start_tracer(release))
    filter_uname();
  execv(argv[1], argv + 1);
  printf("E:Can't execute '%s': %s\n", argv[1], strerror(errno));
  return 127;
}
