// Starts foxkdc without root. It gets a socket and two folder descriptors and
// no group that could open the rest of /sdcard or /data.
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <string.h>
#include <string>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace foxkde {
constexpr uid_t kUid = 2950;      // OEM range, used by nothing else here
constexpr gid_t kInet = 3003;     // may open IPv4 sockets on Android kernels
constexpr gid_t kMedia = 1023;    // group of received files, so Android can read them

// Returns the child's pid and the command/event socket, or -1.
inline pid_t Spawn(const char* binary, int state_dir, int files_dir,
                   const std::vector<std::string>& extra, int* channel) {
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) return -1;
	std::vector<std::string> args = {binary, "--state", "/proc/self/fd/3",
	                                 "--downloads", "/proc/self/fd/4"};
	args.insert(args.end(), extra.begin(), extra.end());
	std::vector<char*> argv;
	for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
	argv.push_back(nullptr);

	const pid_t pid = fork();
	if (pid == 0) {  // only async-signal-safe calls from here
		// move everything out of the way before assigning 0..4
		const int sock = fcntl(pair[1], F_DUPFD, 16);
		const int state = fcntl(state_dir, F_DUPFD, 16);
		const int files = fcntl(files_dir, F_DUPFD, 16);
		if (sock < 0 || state < 0 || files < 0 || dup2(sock, 0) < 0 || dup2(sock, 1) < 0 ||
		    dup2(sock, 2) < 0 || dup2(state, 3) < 0 || dup2(files, 4) < 0)
			_exit(120);
		for (int fd = 5; fd < 1024; fd++) close(fd);
		const rlimit none = {0, 0}, few = {64, 64}, tasks = {32, 32};
		setrlimit(RLIMIT_CORE, &none);
		setrlimit(RLIMIT_NOFILE, &few);
		setrlimit(RLIMIT_NPROC, &tasks);
		const gid_t groups[] = {kInet};
		if (setgroups(1, groups)) _exit(121);
		for (int cap = 0; cap < 64; cap++) prctl(PR_CAPBSET_DROP, cap, 0, 0, 0);
		if (setresgid(kUid, kUid, kUid) || setresuid(kUid, kUid, kUid)) _exit(122);
		if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) _exit(123);
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		umask(007);
		execv(binary, argv.data());
		_exit(127);
	}
	close(pair[1]);
	if (pid < 0) {
		close(pair[0]);
		return -1;
	}
	*channel = pair[0];
	return pid;
}

// Sends one command line, with an open file attached when fd >= 0.
inline bool Command(int channel, const std::string& line, int fd = -1) {
	const std::string data = line + "\n";
	iovec io{const_cast<char*>(data.data()), data.size()};
	alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
	msghdr msg{};
	msg.msg_iov = &io;
	msg.msg_iovlen = 1;
	if (fd >= 0) {
		msg.msg_control = control;
		msg.msg_controllen = sizeof(control);
		cmsghdr* c = CMSG_FIRSTHDR(&msg);
		c->cmsg_level = SOL_SOCKET;
		c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(c), &fd, sizeof(int));
	}
	return sendmsg(channel, &msg, MSG_NOSIGNAL) == static_cast<ssize_t>(data.size());
}

// Run as root on a received file. The daemon is not trusted, so only a plain
// single-link file that it owns is touched.
inline bool ShareFile(int dir, const std::string& name) {
	if (name.empty() || name.find('/') != std::string::npos) return false;
	const int fd = openat(dir, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return false;
	struct stat st;
	const bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == kUid && st.st_nlink == 1 &&
	                !fchown(fd, kMedia, kMedia) && !fchmod(fd, 0664);
	close(fd);
	return ok;
}
}  // namespace foxkde
