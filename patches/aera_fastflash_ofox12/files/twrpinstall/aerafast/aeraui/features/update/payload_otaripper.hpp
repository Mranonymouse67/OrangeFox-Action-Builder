/* Copyright (C) 2026 AERA Recovery Project contributors
 * SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include "payload_workers.hpp"

extern char **environ;
namespace aeraui::payload {
inline const char *OtaripperExecutable() {
#ifndef __ANDROID__
  // Host integration tests only. Recovery always uses its trusted ramdisk binary.
  if (const char *test = getenv("AERA_TEST_OTARIPPER")) return test;
#endif
  return "/system/bin/aera-otaripper";
}

} // namespace aeraui::payload
