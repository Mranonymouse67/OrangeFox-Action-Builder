// Drives the real screens against fake_worker (or a scripted sender for login).
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>
#include "../src/gui/telegram/app.hpp"
#include "../src/gui/telegram/host.hpp"
#include "minuitwrp/minui.h"

namespace tg = aera::telegram;
extern int W, H;
extern std::vector<uint8_t> canvas;
void* load_font(const char*, int);

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static foxtg::App app;
static foxtg::Fonts fonts;
static std::vector<tg::Message> sent;
static long long now = 1000;

static void draw() { canvas.assign(W * H * 3, 0); app.Draw(0, 0, W, H, fonts); }
static void shot(const char* name) {
    draw();
    FILE* f = fopen((std::string("out/") + name + ".ppm").c_str(), "wb");
    fprintf(f, "P6 %d %d 255\n", W, H);
    fwrite(canvas.data(), 1, canvas.size(), f);
    fclose(f);
}
static void tap(int x, int y) { draw(); app.TouchDown(x, y); app.TouchUp(); draw(); }
static void type(const char* s) { while (*s) app.Key(*s++); draw(); }
static void pump(foxtg::Host& host) {
    for (int idle = 0; idle < 30;) {
        tg::Message m;
        const int got = host.Receive(m);
        if (got > 0) { app.Handle(m); idle = 0; }
        else { CHECK(got == 0); usleep(5000); ++idle; }
    }
    app.Tick(now += 100);
}
static tg::Message msg(tg::Kind k, uint32_t value = 0, int64_t a = 0, int64_t b = 0, const std::string& t = "") {
    tg::Message m;
    m.kind = k; m.value = value; m.primary = a; m.secondary = b;
    snprintf(m.text, sizeof(m.text), "%s", t.c_str());
    return m;
}

int main(int argc, char** argv) {
    CHECK(argc == 3);
    const char* regular = argv[2];
    fonts.title = load_font(regular, 56);
    fonts.body = load_font(regular, 44);
    fonts.small = load_font(regular, 36);
    const int u = W;  // design units are width/390
    auto px = [&](int dp) { return dp * u / 390; };

    CHECK(foxtg::CleanUtf8("a\xe2\x9c") == "a??");
    CHECK(foxtg::CleanUtf8("ok \xc3\xa9\n") == "ok \xc3\xa9\n");

    // ---- login, with a recording sender
    app.SetSender([](const tg::Message& m) { sent.push_back(m); return true; });
    app.SetPaths({"/nonexistent", "test/sdcard"});
    app.Handle(msg(tg::Kind::kState, (uint32_t)tg::AuthState::kNeedVault, 0, 1, "Unlock the encrypted AERA Telegram session"));
    CHECK(app.WantsKeyboard());
    type("hunter2"); shot("login");
    app.Key(13);
    CHECK(sent.size() == 1 && sent[0].kind == tg::Kind::kConfigure && !strcmp(sent[0].text, "hunter2"));
    app.Key(13); type("x"); app.Key(13);
    CHECK(sent.size() == 1);  // nothing while waiting
    app.Handle(msg(tg::Kind::kError, 0, 0, 0, "Could not unlock the Telegram vault."));
    type("abcd"); app.Key(13);
    CHECK(sent.size() == 2 && !strcmp(sent[1].text, "abcd"));
    app.Handle(msg(tg::Kind::kState, (uint32_t)tg::AuthState::kNeedPhone, 0, 1, "Enter your phone number with country code"));
    type("+910000000000"); app.Key(13);
    CHECK(sent.back().kind == tg::Kind::kPhone && !strcmp(sent.back().text, "+910000000000"));

    // ---- ids: edit and delete an own message, delivery state
    sent.clear();
    app.Handle(msg(tg::Kind::kState, (uint32_t)tg::AuthState::kReady, 0, 1));
    CHECK(!sent.empty() && sent[0].kind == tg::Kind::kLoadChats);
    app.Handle(msg(tg::Kind::kChat, 0, 7, 0, "Meera\ntwo\nline preview\n"));
    app.Handle(msg(tg::Kind::kChatsDone));
    draw(); tap(W / 2, px(90));
    CHECK(sent.back().kind == tg::Kind::kOpenChat && sent.back().primary == 7);
    app.Handle(msg(tg::Kind::kMessage, 1 | 8 | 2, 7, 500, "You\n\nhello"));
    app.Handle(msg(tg::Kind::kMessagesDone, 1));
    tap(W - px(40), H - px(100));  // the bubble at the bottom
    shot("actions");
    // sheet from the bottom: Reply, Edit, Delete, Cancel
    const int bh = 44 * 5 / 4 + 2 + px(14) > px(48) ? 44 * 5 / 4 + 2 + px(14) : px(48);
    const int sheet = 4 * (bh + px(8)) + px(8);
    auto item = [&](int i) { return H - sheet + px(8) + i * (bh + px(8)) + bh / 2; };
    tap(W / 2, item(1));  // Edit
    type("!"); app.Key(13);
    CHECK(sent.back().kind == tg::Kind::kEditMessage && sent.back().secondary == 500 && !strcmp(sent.back().text, "hello!"));
    app.SetKeyboard(false);
    tap(W - px(40), H - px(100));
    tap(W / 2, item(2));  // Delete asks twice
    CHECK(sent.back().kind == tg::Kind::kEditMessage);
    tap(W / 2, item(2));
    CHECK(sent.back().kind == tg::Kind::kDeleteMessage && sent.back().secondary == 500);
    app.Handle(msg(tg::Kind::kMessageDeleted, 0, 7, 500));

    // ---- file picker
    tap(px(20), H - px(20));
    shot("files");
    tap(W / 2, px(56) + px(20));  // first entry: the folder
    tap(W / 2, px(56) + px(20));  // the file inside
    CHECK(sent.back().kind == tg::Kind::kSendFile && !strcmp(sent.back().text, "/sdcard/Logs/recovery.log"));

    // ---- menu: clearing asks twice and only then raises the request
  app.Handle(msg(tg::Kind::kState, (uint32_t)tg::AuthState::kReady, 0, 0));
  app.Handle(msg(tg::Kind::kChatsDone));
  while (app.WantsKeyboard()) app.SetKeyboard(false);
  for (int i = 0; i < 3 && !app.TakeClear(); ++i) {}
  {
    const int bh2 = std::max(px(48), 44 * 5 / 4 + 2 + px(14));
    const int clear_y = H - px(8) - bh2 - px(8) - bh2 / 2;  // above Cancel
    tap(W - px(24), px(28));        // menu
    shot("menu");
    tap(W / 2, clear_y);
    CHECK(!app.TakeClear());
    tap(W / 2, clear_y);
    CHECK(app.TakeClear());
  }

  // ---- storage is shown under its recovery name
  app.Handle(msg(tg::Kind::kFileReady, 100, 5, 0, "/sdcard/AERA/Telegram/a.txt"));
  shot("saved");

  // ---- end to end with the fake backend
    app.Reset();
    foxtg::Host host;
    app.SetSender([&](const tg::Message& m) { return host.Send(m); });
    CHECK(host.Start({argv[1], "--isolated-ipc-v1"}));
    pump(host); pump(host);
    shot("chats");
    tap(W / 2, px(90));
    pump(host);
    shot("chat");
    tap(W / 2, H - px(20));  // composer
    CHECK(app.WantsKeyboard());
    type("About 6 s after the fix, going to measure again"); app.Key(13);
    pump(host);
    shot("sent");
    // scroll back and fling
    app.TouchDown(W / 2, H / 3); app.TouchMove(W / 2, H / 2); app.TouchMove(W / 2, H * 2 / 3); app.TouchUp();
    CHECK(app.Animating());
    for (int i = 0; i < 100; ++i) app.Tick(now += 16);
    CHECK(!app.Animating());
    host.Stop();
    CHECK(!host.Running());
    puts("all checks passed");
}
