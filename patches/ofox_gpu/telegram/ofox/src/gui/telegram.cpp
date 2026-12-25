/*
	Telegram pages for OrangeFox: connects the <telegram> theme object to the
	screens in telegram/app.cpp and to the sandboxed TDLib worker.

	This file is free software: you can redistribute it and/or modify it under
	the terms of the GNU General Public License as published by the Free
	Software Foundation, either version 3 of the License, or (at your option)
	any later version.
*/
#include <string>
#include <thread>
#include <time.h>
#include <unistd.h>

extern "C" {
#include "../twcommon.h"
}
#include "minuitwrp/minui.h"
#include "rapidxml.hpp"
#include "objects.hpp"
#include "telegram/app.hpp"
#include "telegram/cache.hpp"
#include "telegram/host.hpp"
#include "telegram/runtime.hpp"
#include "telegram/storage.hpp"

namespace {
const char* const kJail = "/system/bin/fox-telegram-jail";
const char* const kManifest = "/system/etc/ofox-telegram/metadata.json";

// One session shared by the Telegram pages, so opening the keyboard page keeps
// it. Only the GUI thread touches this, except `preparation`.
struct Session {
	foxtg::Host host;
	foxtg::App app;
	foxtg::Preparation* preparation = nullptr;
	std::thread worker;
	std::string runtime;
	std::string state_base;
	bool failed = false;
	int keyboard = 0;    // what fox_tg_kb was last set to
	long long active = 0;
} session;

long long Now() {
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

void Fail(const std::string& why) {
	LOGINFO("Telegram: %s\n", why.c_str());
	session.failed = true;
	session.app.SetNotice(why, true);
}

void JoinWorker() {
	if (session.worker.joinable()) session.worker.join();
	delete session.preparation;
	session.preparation = nullptr;
}

void StartWorker() {
	if (!session.host.Start({kJail, session.runtime, session.state_base})) {
		Fail("Could not start Telegram.");
		return;
	}
	session.app.SetNotice("", false);
}

void Start() {
	session.state_base = foxtg::StateBase();
	if (session.state_base.empty()) {
		Fail("Downloads go to /sdcard. Decrypt or mount Data, then open this page again.");
		return;
	}
	LOGINFO("Telegram: login on %s\n", session.state_base.c_str());
	session.app.SetPaths({session.state_base + "/fox-telegram/state", "/sdcard"});
	if (!session.runtime.empty()) {
		StartWorker();
		return;
	}
	std::string payload = "/virtual_sd/Fox/telegram/runtime.xz";
	if (access(payload.c_str(), R_OK)) payload = "/sdcard/Fox/telegram/runtime.xz";
	if (access(payload.c_str(), R_OK)) {
		Fail("Put the runtime.xz built with this recovery in /virtual_sd/Fox/telegram "
		     "or /sdcard/Fox/telegram");
		return;
	}
	session.preparation = new foxtg::Preparation;
	foxtg::Preparation* state = session.preparation;
	session.worker = std::thread([state, payload] { foxtg::PrepareRuntime(*state, kManifest, payload); });
}

// The worker is stopped first; the next Pump starts it again, locked.
void ClearMessageCache() {
	session.host.Stop();
	const bool ok = foxtg::ClearCache(session.state_base + "/fox-telegram/state",
	                                  "/sdcard/AERA/Telegram/.cache");
	session.app.Reset();
	session.app.Tick(Now());
	session.app.Toast(ok ? "Message cache cleared" : "Some cached files could not be removed");
}

// Moves the session forward. Returns true when the screen needs drawing.
bool Pump() {
	if (session.preparation) {
		if (!session.preparation->done.load(std::memory_order_acquire)) {
			session.app.SetNotice("Unpacking Telegram " +
			        std::to_string(session.preparation->progress.load()) + "%", false);
		} else {
			const bool verified = session.preparation->verified;
			const std::string directory = session.preparation->directory;
			const std::string error = session.preparation->error;
			JoinWorker();
			if (verified) {
				session.runtime = directory;
				StartWorker();
			} else {
				Fail(error);
			}
		}
	} else if (!session.host.Running()) {
		if (!session.failed) Start();
	} else {
		// Bounded per frame; a full history is about 200 messages.
		for (int i = 0; i < 64; ++i) {
			aera::telegram::Message message;
			const int got = session.host.Receive(message);
			if (got > 0) {
				session.app.Handle(message);
				session.active = Now();
				continue;
			}
			if (got < 0) Fail("Telegram stopped. See /tmp/recovery.log");
			break;
		}
	}
	if (session.app.TakeClear()) ClearMessageCache();
	session.app.Tick(Now());
	return session.app.TakeDirty();
}

void SyncKeyboard() {
	const int shown = DataManager::GetIntValue("fox_tg_kb");
	if (shown != session.keyboard) {             // the user hid it
		session.keyboard = shown;
		session.app.SetKeyboard(shown);
	} else if (session.app.WantsKeyboard() != (shown != 0)) {
		session.keyboard = session.app.WantsKeyboard();
		DataManager::SetValue("fox_tg_kb", session.keyboard);
	}
}
}  // namespace

// Stops the worker and frees the unpacked runtime. Called when the GUI leaves
// the Telegram pages, before anything can wipe or unmount /data.
void fox_telegram_shutdown() {
	if (session.preparation) session.preparation->cancel = true;
	JoinWorker();
	session.host.Stop();
	if (!session.runtime.empty()) foxtg::RemoveRuntime(session.runtime);
	session.runtime.clear();
	session.app.Reset();
	session.failed = false;
	session.keyboard = 0;
}

GUITelegram::GUITelegram(xml_node<>* node) : GUIObject(node) {
	mFontTitle = mFontBody = mFontSmall = nullptr;
	int x = 0, y = 0, w = 0, h = 0;
	if (node) {
		LoadPlacement(FindNode(node, "placement"), &x, &y, &w, &h);
		mFontTitle = LoadAttrFont(FindNode(node, "titlefont"), "resource");
		mFontBody = LoadAttrFont(FindNode(node, "bodyfont"), "resource");
		mFontSmall = LoadAttrFont(FindNode(node, "smallfont"), "resource");
	}
	SetActionPos(x, y, w, h);
	SetRenderPos(x, y, w, h);
	session.app.SetSender([](const aera::telegram::Message& m) { return session.host.Send(m); });
}

int GUITelegram::Render(void) {
	if (!isConditionTrue() || mRenderW <= 0 || mRenderH <= 0) return 0;
	foxtg::Fonts fonts;
	fonts.title = mFontTitle ? mFontTitle->GetResource() : nullptr;
	fonts.body = mFontBody ? mFontBody->GetResource() : nullptr;
	fonts.small = mFontSmall ? mFontSmall->GetResource() : nullptr;
	session.app.Draw(mRenderX, mRenderY, mRenderW, mRenderH, fonts);
	return 0;
}

int GUITelegram::Update(void) {
	if (!isConditionTrue()) return 0;
	const bool dirty = Pump();
	SyncKeyboard();
	if (session.app.TakeExit()) DataManager::SetValue("fox_tg_exit", 1);
	if (dirty) {
		session.active = Now();
		return 2;
	}
	// Non-zero keeps the GUI loop from idling while things are moving.
	return session.preparation || session.app.Animating() || Now() - session.active < 3000 ? 1 : 0;
}

int GUITelegram::NotifyTouch(TOUCH_STATE state, int x, int y) {
	if (!isConditionTrue()) return -1;
	if (state == TOUCH_START) {
		if (x < mRenderX || y < mRenderY || x >= mRenderX + mRenderW || y >= mRenderY + mRenderH)
			return 0;
		session.app.TouchDown(x, y);
	} else if (state == TOUCH_DRAG && x >= 0 && y >= 0) {
		session.app.TouchMove(x, y);
	} else if (state == TOUCH_RELEASE) {
		session.app.TouchUp();
	}
	session.active = Now();
	return 0;
}

int GUITelegram::NotifyCharInput(int ch) {
	if (ch <= 0) return 1;
	session.app.Key(ch);
	session.active = Now();
	return 0;
}
