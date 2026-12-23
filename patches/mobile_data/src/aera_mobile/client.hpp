/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
// Local control channel of aera-cellular-provider (root only).
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstring>
#include <string>

namespace aera::mobile {
inline constexpr const char *kSocket = "/tmp/aera-cellular/control";
inline constexpr const char *kStatus = "/tmp/aera-cellular/status.json";
inline constexpr const char *kLease = "/tmp/aera-storage.lock";

inline bool Request(const std::string &command, std::string *reply,
                    int timeout_ms = 5000) {
  int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (fd < 0) return false;
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  strcpy(address.sun_path, kSocket);
  char buffer[512];
  ssize_t count = -1;
  if (!connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) &&
      send(fd, command.data(), command.size(), MSG_NOSIGNAL) ==
          static_cast<ssize_t>(command.size())) {
    pollfd waiting{fd, POLLIN, 0};
    if (poll(&waiting, 1, timeout_ms) > 0) count = recv(fd, buffer, sizeof(buffer), 0);
  }
  close(fd);
  if (count <= 0) {
    if (reply) *reply = "Mobile data service is not responding";
    return false;
  }
  if (reply) reply->assign(buffer, count);
  return true;
}
}  // namespace aera::mobile
