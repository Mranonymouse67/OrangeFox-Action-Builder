#!/usr/bin/env python3
"""Add the Telegram pages to bootable/recovery.  usage: apply.py <bootable/recovery>
Works with or without the browser and GPU patches, in any order after the browser
patch. Writes nothing unless every anchor matches."""
import re, shutil, sys
from pathlib import Path

here = Path(__file__).resolve().parent
rec = Path(sys.argv[1]).resolve()
files = {}

def load(p):
    if p not in files:
        files[p] = (rec / p).read_text(encoding="utf-8", errors="surrogateescape")
    return files[p]

def edit(p, anchor, new, where="after"):
    s = load(p)
    m = list(re.finditer(anchor, s, re.M))
    if len(m) != 1:
        sys.exit(f"::error::{p}: expected one match for {anchor!r}, found {len(m)}")
    a, b = m[0].span()
    cut = b if where == "after" else a
    files[p] = s[:cut] + new + s[cut:]

if "fox_telegram_shutdown" in load("gui/pages.cpp"):
    sys.exit("Telegram is already applied")

edit("Android.mk", r'^LOCAL_REQUIRED_MODULES \+= \$\(TWRP_REQUIRED_MODULES\)[^\n]*',
     " fox-telegram-jail")
if not re.search(r'^LOCAL_STATIC_LIBRARIES \+= libxz$', load("Android.mk"), re.M):
    edit("Android.mk", r'^LOCAL_STATIC_LIBRARIES \+= libguitwrp libvold\n',
         "LOCAL_STATIC_LIBRARIES += libxz\n")

BP = "gui/Android.bp"
edit(BP, r'^ *"gesture\.cpp",\n',
     '        "telegram.cpp",\n        "telegram/app.cpp",\n        "telegram/host.cpp",\n'
     '        "telegram/runtime.cpp",\n', where="before")
if "xz-embedded" not in load(BP):
    edit(BP, r'"external/libpng"', ',\n        "external/xz-embedded/linux/include/linux"')
if '"libcrypto"' not in load(BP):
    edit(BP, r'^ *"libaosprecovery",\n', '        "libcrypto",\n')
if '"libxz"' not in load(BP):
    edit(BP, r'"libotautil",\n', '        "libxz",\n')
files[BP] += '''
cc_binary {
    name: "fox-telegram-jail",
    recovery: true,
    srcs: ["telegram/jail_main.cpp"],
    static_executable: true,
    stl: "libc++_static",
    static_libs: ["libminijail", "libcap"],
    cpp_std: "c++17",
    cflags: ["-Wall", "-Wextra", "-Werror"],
}
'''

edit("gui/objects.hpp", r'^class GUIPatternPassword : ', '''// GUITelegram - Telegram screens, see telegram.cpp
void fox_telegram_shutdown();

class GUITelegram : public GUIObject, public RenderObject, public ActionObject, public InputObject
{
public:
	GUITelegram(xml_node<>* node);

	virtual int Render(void);
	virtual int Update(void);
	virtual int NotifyTouch(TOUCH_STATE state, int x, int y);
	virtual int NotifyCharInput(int ch);

protected:
	FontResource *mFontTitle, *mFontBody, *mFontSmall;
};

''', where="before")

edit("gui/pages.cpp", r'^\t\telse if \(type == "patternpassword"\)\n', '''		else if (type == "telegram")
		{
			GUITelegram* element = new GUITelegram(child);
			mObjects.push_back(element);
			mRenders.push_back(element);
			mActions.push_back(element);
			mInputs.push_back(element);
		}
''', where="before")
edit("gui/pages.cpp", r'^\t\tif \(mCurrentPage\)   mCurrentPage->SetPageFocus\(0\);\n',
     '''		// Leaving the Telegram pages stops the worker before anything else
		// (wipe, format, flash) can run. Overlays do not pass through here.
		if (page.compare(0, 8, "telegram") != 0)
			fox_telegram_shutdown();
''', where="before")

T = "gui/theme/portrait_hdpi/"
# With the browser patch, its Advanced list adds these rows itself (foxnet.cpp).
if 'type="menu"' not in load(T + "pages/advanced.xml"):
    edit(T + "pages/advanced.xml", r'^[ \t]*<listitem name="\{@adb_sideload_btn\}">\n',
     '''				<listitem name="Telegram">
					<icon res="devices"/>
					<condition var1="fileexists" var2="/system/bin/fox-telegram-jail"/>
					<action function="set">fox_tg_service=Telegram</action>
					<action function="set">fox_tg_kb=0</action>
					<action function="set">fox_tg_exit=0</action>
					<action function="page">telegram</action>
				</listitem>
				<listitem name="Signal">
					<icon res="devices"/>
					<condition var1="fileexists" var2="/system/bin/fox-telegram-jail"/>
					<action function="set">fox_tg_service=Signal</action>
					<action function="set">fox_tg_kb=0</action>
					<action function="set">fox_tg_exit=0</action>
					<action function="page">telegram</action>
				</listitem>
''', where="before")
edit(T + "ui.xml", r'^[ \t]*<xml name="/twres/pages/fox\.xml"/>\n',
     '\t\t<xml name="/twres/pages/telegram.xml"/>\n')
edit(T + "ui.xml", r'^[ \t]*<variable name="fox_theme_version"',
     '\t\t<variable name="fox_tg_kb" value="0"/>\n\t\t<variable name="fox_tg_exit" value="0"/>\n\t\t<variable name="fox_tg_service" value="Telegram"/>\n',
     where="before")

# decoder for avatars and photos; it lives next to the other libjpeg user
edit("minuitwrp/Android.bp", r'static_libs: \["libpixelflinger_twrp"', ', "libjpeg"')
files["minuitwrp/resources.cpp"] = load("minuitwrp/resources.cpp") + \
    (here / "src/minuitwrp_photo.inc").read_text()
edit("minuitwrp/include/minuitwrp/minui.h", r'^void res_free_surface\(gr_surface surface\);\n',
     'int res_load_photo_fd(int fd, int w, int h, int mode, gr_surface* out);\n')

for p, s in files.items():
    (rec / p).write_text(s, encoding="utf-8", errors="surrogateescape")
shutil.copytree(here / "src/gui", rec / "gui", dirs_exist_ok=True)
shutil.copy(here.parent / "recovery-telegram-kit/source/protocol.hpp", rec / "gui/telegram/protocol.hpp")
print(f"telegram: patched {len(files)} files")
