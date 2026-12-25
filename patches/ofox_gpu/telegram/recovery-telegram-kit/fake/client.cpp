// Starts a worker the way the recovery does and prints what it sends.
#include <cstdio>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../source/protocol.hpp"
namespace tg = aera::telegram;

int main(int argc, char **argv) {
  int s[2];
  if (argc != 2 || socketpair(AF_UNIX, SOCK_SEQPACKET, 0, s)) return 1;
  if (!fork()) {
    dup2(s[1], 4);
    if (s[0] != 4) close(s[0]);
    execl(argv[1], argv[1], "--isolated-ipc-v1", static_cast<char *>(nullptr));
    _exit(127);
  }
  close(s[1]);
  const auto ask = [&](tg::Kind kind, int64_t primary, const char *text = "") {
    tg::Message m;
    m.kind = kind; m.primary = primary;
    snprintf(m.text, sizeof(m.text), "%s", text);
    send(s[0], &m, sizeof(m), 0);
  };
  ask(tg::Kind::kLoadChats, 0);
  ask(tg::Kind::kOpenChat, 1);
  ask(tg::Kind::kSendText, 1, "hello");
  ask(tg::Kind::kClose, 0);
  int chats = 0, messages = 0;
  tg::Message m;
  while (recv(s[0], &m, sizeof(m), 0) == sizeof(m) && tg::Valid(m, true)) {
    chats += m.kind == tg::Kind::kChat;
    messages += m.kind == tg::Kind::kMessage;
  }
  wait(nullptr);
  printf("chats=%d messages=%d\n", chats, messages);
  return chats == 200 && messages == 102 ? 0 : 1;
}
