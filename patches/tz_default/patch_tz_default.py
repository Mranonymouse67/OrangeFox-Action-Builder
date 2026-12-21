#!/usr/bin/env python3
"""OrangeFox 12.1: make the default time zone come from the source, and only
let a saved time zone win once the user has actually chosen one.

Stock behaviour (why the clock is wrong until you open the time zone page):
  * the default tw_time_zone is OF_DEFAULT_TIMEZONE verbatim. That string is
    in the GUI list format "<zone>;<dst zone>", which is not the string the
    GUI builds when you pick it (setguitimezone), so the DST rule is lost,
    and for a zone without DST the default DST flag of 1 adds an hour.
  * the settings file (.foxs, in /persist and /sdcard/Fox) is written at
    boot (theme check, other flushes) with whatever default the build had,
    so that default is frozen as if the user had chosen it, and a later
    build's default never applies.

  * the time zone is only applied by update_tz_environment_variables(), which
    runs after a settings file is loaded. LoadPersistValues() returns early
    when /persist/.foxs does not exist, and ReadSettingsFile() runs only once
    storage is mounted (after decryption). On a first boot there is no file,
    so TZ stayed unset (UTC) until something saved .foxs (for example picking
    a theme) and the next boot loaded it.

This patch:
  * applies the default TZ at the end of SetDefaultValues(), so it does not
    wait for a settings file
  * derives a valid TZ string and DST flag from OF_DEFAULT_TIMEZONE
  * adds fox_time_zone_user_set, written as 1 only by the time zone page
  * after the settings are loaded, ignores a saved time zone unless that
    flag is 1, so the source default applies until someone sets one
  * optionally sets the fallback default in orangefox.mk (--default)
  * makes the 12-hour clock the default

usage: patch_tz_default.py <bootable/recovery> [--default "IST-5:30;IST"]
Idempotent. Exits non-zero if upstream changed and an anchor is not found
exactly once.
"""
import os, sys

def die(msg):
    print("::error::" + msg); sys.exit(1)

def read(p):
    return open(p, encoding="utf-8").read()

def write(p, s):
    open(p, "w", encoding="utf-8").write(s)

def replace_once(s, old, new, what):
    n = s.count(old)
    if n != 1:
        die("%s: anchor found %d times (upstream changed?)" % (what, n))
    return s.replace(old, new, 1)

args = sys.argv[1:]
if not args:
    die("usage: patch_tz_default.py <bootable/recovery> [--default ZONE;DSTZONE]")
root = args[0]
default = None
if "--default" in args:
    default = args[args.index("--default") + 1]

HDR = '''/* OrangeFox: default time zone helpers (see patch_tz_default.py)
 * SPDX-License-Identifier: GPL-3.0-or-later
 * OF_DEFAULT_TIMEZONE uses the GUI list format "<zone>;<dst zone>", e.g.
 * "CET-1;CEST,M3.5.0,M10.5.0" or "IST-5:30;IST".
 */
#pragma once
#include <string>

namespace fox_tz {

// the TZ string the time zone page would build for this list entry.
// A DST part only counts when it carries a rule (it has a comma); a bare
// name such as "IST" means "no DST" and must not be appended.
inline std::string TzFromGuiSel(const std::string& sel) {
	const size_t semi = sel.find(';');
	if (semi == std::string::npos)
		return sel;
	const std::string zone = sel.substr(0, semi), dst = sel.substr(semi + 1);
	return dst.find(',') != std::string::npos ? zone + dst : zone;
}

// default for tw_time_zone_guidst: DST on only when the entry has a rule
inline const char* DstFlagFromGuiSel(const std::string& sel) {
	const size_t semi = sel.find(';');
	return (semi != std::string::npos && sel.find(',', semi) != std::string::npos) ? "1" : "0";
}

}  // namespace fox_tz
'''
hdr_path = os.path.join(root, "fox_tz.hpp")
write(hdr_path, HDR)

# ---- data.hpp: declare the new static
p = os.path.join(root, "data.hpp")
s = read(p)
if "apply_default_time_zone" not in s:
    s = replace_once(s, "static void update_tz_environment_variables();",
        "static void update_tz_environment_variables();\n"
        "\t// keep the source default until the user has set a time zone\n"
        "\tstatic void apply_default_time_zone(void);", "data.hpp")
    write(p, s)

# ---- data.cpp
p = os.path.join(root, "data.cpp")
s = read(p)
if "apply_default_time_zone" not in s:
    # include
    s = replace_once(s, '#include "data.hpp"', '#include "data.hpp"\n#include "fox_tz.hpp"', "data.cpp include")

    # defaults: valid TZ string + matching DST flag + not-user-set marker
    s = replace_once(s,
'''  mPersist.SetValue(TW_TIME_ZONE_VAR, OF_DEFAULT_TIMEZONE);
  mPersist.SetValue(TW_TIME_ZONE_GUISEL, OF_DEFAULT_TIMEZONE);
  mPersist.SetValue(TW_TIME_ZONE_GUIOFFSET, "0");
  mPersist.SetValue(TW_TIME_ZONE_GUIDST, "1");
''',
'''  mPersist.SetValue(TW_TIME_ZONE_VAR, fox_tz::TzFromGuiSel(OF_DEFAULT_TIMEZONE));
  mPersist.SetValue(TW_TIME_ZONE_GUISEL, OF_DEFAULT_TIMEZONE);
  mPersist.SetValue(TW_TIME_ZONE_GUIOFFSET, "0");
  mPersist.SetValue(TW_TIME_ZONE_GUIDST, fox_tz::DstFlagFromGuiSel(OF_DEFAULT_TIMEZONE));
  mPersist.SetValue("fox_time_zone_user_set", "0");
''', "data.cpp defaults")

    # the function itself, next to update_tz_environment_variables
    s = replace_once(s, "void DataManager::update_tz_environment_variables(void)\n{",
'''// A saved time zone only counts if the user chose it (the time zone page
// sets fox_time_zone_user_set). Otherwise the file just holds whatever
// default an older build wrote at boot, so put the source default back.
void DataManager::apply_default_time_zone(void)
{
	if (mPersist.GetIntValue("fox_time_zone_user_set") == 1)
		return;
	mPersist.SetValue(TW_TIME_ZONE_VAR, fox_tz::TzFromGuiSel(OF_DEFAULT_TIMEZONE));
	mPersist.SetValue(TW_TIME_ZONE_GUISEL, OF_DEFAULT_TIMEZONE);
	mPersist.SetValue(TW_TIME_ZONE_GUIOFFSET, "0");
	mPersist.SetValue(TW_TIME_ZONE_GUIDST, fox_tz::DstFlagFromGuiSel(OF_DEFAULT_TIMEZONE));
}

void DataManager::update_tz_environment_variables(void)
{''', "data.cpp function")

    # apply the default right away: SetDefaultValues() holds m_valuesLock, so set the
    # environment directly instead of going through GetStrValue()
    s = replace_once(s,
"""\tpthread_mutex_unlock(&m_valuesLock);
}

// Magic Values""",
"""\tpthread_mutex_unlock(&m_valuesLock);

\t// Don't wait for a settings file to get the time zone right: on a first boot
\t// there is no .foxs, so nothing else applies TZ until one has been saved.
\t// A saved time zone that the user chose still wins when the file is loaded.
\t{
\t\tconst std::string tz = fox_tz::TzFromGuiSel(OF_DEFAULT_TIMEZONE);
\t\tsetenv("TZ", tz.c_str(), 1);
\t\ttzset();
\t\tproperty_set("persist.sys.timezone", tz.c_str());
\t}
}

// Magic Values""", "data.cpp SetDefaultValues end")

    # call it after each load, before the TZ is applied (2 places)
    old = "  update_tz_environment_variables();\n"
    if s.count(old) != 2:
        die("data.cpp: expected 2 update_tz_environment_variables() call sites, found %d" % s.count(old))
    s = s.replace(old, "  apply_default_time_zone();\n" + old)
    write(p, s)

# ---- data.cpp: 12-hour clock by default (a saved user setting still wins)
p = os.path.join(root, "data.cpp")
s = read(p)
new_clock = 'mPersist.SetValue("tw_military_time", "0");'
if new_clock not in s:
    s = replace_once(s, 'mPersist.SetValue("tw_military_time", "1");', new_clock, "data.cpp clock format")
    write(p, s)

# ---- gui/action.cpp: the user picking a zone is what marks it as chosen
p = os.path.join(root, "gui/action.cpp")
s = read(p)
if "fox_time_zone_user_set" not in s:
    s = replace_once(s,
'''  DataManager::SetValue(TW_TIME_ZONE_VAR, NewTimeZone);
  DataManager::update_tz_environment_variables();''',
'''  DataManager::SetValue(TW_TIME_ZONE_VAR, NewTimeZone);
  DataManager::SetValue("fox_time_zone_user_set", "1");
  DataManager::update_tz_environment_variables();''', "action.cpp")
    write(p, s)

# ---- orangefox.mk: optional source-level fallback
if default:
    p = os.path.join(root, "orangefox.mk")
    s = read(p)
    new_line = "    LOCAL_CFLAGS += -DOF_DEFAULT_TIMEZONE='\"%s\"'" % default
    cur = None
    for line in s.split("\n"):
        if "OF_DEFAULT_TIMEZONE='\"" in line and "$(OF_DEFAULT_TIMEZONE)" not in line:
            cur = line
    if cur is None:
        die("orangefox.mk: fallback OF_DEFAULT_TIMEZONE line not found")
    if cur != new_line:
        s = replace_once(s, cur, new_line, "orangefox.mk fallback")
        write(p, s)
print("tz default patch applied%s" % (" (fallback %s)" % default if default else ""))
