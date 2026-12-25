// Offline stand-in for aera-telegram: same packets on fd 4, made-up data.
#include <string>
#include <cstdio>
#include <sys/socket.h>
#include <fcntl.h>
#include "../source/protocol.hpp"
namespace tg = aera::telegram;

static void emit(tg::Kind kind, uint32_t value = 0, int64_t primary = 0,
                 int64_t secondary = 0, const std::string &text = "") {
  tg::Message m;
  m.kind = kind; m.value = value; m.primary = primary; m.secondary = secondary;
  snprintf(m.text, sizeof(m.text), "%s", text.c_str());
  send(4, &m, sizeof(m), MSG_NOSIGNAL);
}
// flags: bit0 outgoing, bits1-2 status (1 sent, 2 read), bit3 text, bit4 photo
static void say(int64_t chat, int64_t id, uint32_t flags, const char *who, const std::string &text) {
  emit(tg::Kind::kMessage, flags, chat, id, std::string(who) + "\n\n" + text);
}

int main() {
  if (fcntl(4, F_GETFD) < 0) return 78;
  emit(tg::Kind::kState, static_cast<uint32_t>(tg::AuthState::kReady), 0, 0, "Fake data");
  tg::Message in;
  while (recv(4, &in, sizeof(in), 0) == sizeof(in) && tg::Valid(in, false)) {
    const int64_t chat = in.primary;
    if (in.kind == tg::Kind::kClose) break;
    if (in.kind == tg::Kind::kLoadChats) {
      // 200 rows, enough to test scrolling
      for (int i = 1; i <= 200; ++i)
        emit(tg::Kind::kChat, i % 7 ? 0 : i % 13, i, 0,
             "Test chat " + std::to_string(i) + "\nPreview line " + std::to_string(i) + "\n");
      emit(tg::Kind::kChatsDone);
    } else if (in.kind == tg::Kind::kOpenChat) {
      for (int i = 1; i <= 100; ++i) {
        const bool out = i % 3 == 0;
        say(chat, i, out ? 1 | (2 << 1) | 8 : 8, out ? "You" : "Meera",
            i % 9 ? "Message " + std::to_string(i)
                  : "A longer message that has to wrap onto several lines to test bubble layout.");
      }
      say(chat, 101, 0, "Meera", "Document");
      emit(tg::Kind::kAttachment, 1, chat, 101, "recovery.log\n421888\nfile\n");
      emit(tg::Kind::kMessagesDone, 101);
    } else if (in.kind == tg::Kind::kSendText) {
      static int64_t next = 1000;
      say(chat, ++next, 1 | (1 << 1) | 8, "You", in.text);
    } else if (in.kind == tg::Kind::kDownloadFile) {
      for (int p = 0; p < 100; p += 20)
        emit(tg::Kind::kFileProgress, p, in.primary, 0, "recovery.log");
      emit(tg::Kind::kFileReady, 100, in.primary, 0, "/tmp/recovery.log");
    }
  }
}
