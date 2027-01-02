#!/usr/bin/env python3
"""Add the browser to bootable/recovery.  Usage: apply.py <bootable/recovery> <apn> <zip dir> <download dir>"""
import pathlib, re, shutil, subprocess, sys

here = pathlib.Path(__file__).resolve().parent
rec = pathlib.Path(sys.argv[1]).resolve()
apn = sys.argv[2]
zip_dir, download_dir = (a.strip("/") for a in sys.argv[3:5])
theme = rec / "gui/theme/portrait_hdpi"
if not re.fullmatch(r"[A-Za-z0-9._-]{0,100}", apn):
    sys.exit("::error::invalid APN")
for d in (zip_dir, download_dir):
    if not all(re.fullmatch(r"[A-Za-z0-9._-]+", part) and part not in (".", "..")
               for part in d.split("/")):
        sys.exit(f"::error::invalid storage folder {d!r}")


def edit(path, old, new, count=1):
    s = path.read_text(encoding="utf-8", errors="surrogateescape")
    if s.count(old) != count:
        sys.exit(f"::error::{path.name}: expected {count}x {old!r}, found {s.count(old)}")
    path.write_text(s.replace(old, new), encoding="utf-8", errors="surrogateescape")


# 1) base browser patch (its Advanced menu entry is left out: the tab replaces it)
subprocess.run(["git", "apply", "--ignore-whitespace",
                "--exclude=gui/theme/portrait_hdpi/pages/advanced.xml",
                str(here / "orangefox-browser.patch")], cwd=rec, check=True)
for name in ("host.cpp", "host.hpp", "draw.hpp", "wifi.hpp", "foxnet.hpp", "kde_spawn.hpp"):
    text = (here / "files/gui/browser" / name).read_text()
    (rec / "gui/browser" / name).write_text(text.replace("@FOX_DOWNLOAD_DIR@", download_dir))

# 1:1 fast path: at native size skip the two divisions per pixel
loop = ("    for (int y = y0; y < y1; y++) {\n"
        "        const unsigned char* row =\n")
fast = """    if (gr_rotation == 0 && sw == dw && sh == dh && gr_draw->pixel_bytes == 4 && x1 > x0) {
        const size_t count = (size_t)(x1 - x0);
        for (int y = y0; y < y1; y++) {
            const unsigned char* in = src + (size_t)(y - dy) * src_row_bytes + (size_t)(x0 - dx) * 4;
            unsigned char* out = gr_draw->data + (size_t)y * gr_draw->row_bytes + (size_t)x0 * 4;
            if (red == 2) {
                memcpy(out, in, count * 4);
                continue;
            }
            for (size_t i = 0; i < count; i++) {
                uint32_t v;
                memcpy(&v, in + i * 4, 4);
                v = 0xFF000000u | (v & 0x0000FF00u) | ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16);
                memcpy(out + i * 4, &v, 4);
            }
        }
        return;
    }
"""
edit(rec / "minuitwrp/graphics.cpp", loop, fast + loop)

# downloads go to /sdcard/<download dir> instead of /sdcard/Fox/Downloads
jail = rec / "gui/browser/jail_main.cpp"
steps = "".join(f'Subdirectory(' for _ in download_dir.split("/"))
chain = 'Directory("/sdcard")' + "".join(f', "{part}", 0770)' for part in download_dir.split("/"))
edit(jail, 'int downloads = Subdirectory(Subdirectory(Directory("/sdcard"), "Fox", 0770),\n',
     f'int downloads = {steps}{chain};\n')
s = jail.read_text()
start = s.index(f'int downloads = {steps}{chain};\n') + len(f'int downloads = {steps}{chain};\n')
jail.write_text(s[:start] + s[s.index("\n", start) + 1:])
edit(jail, '"/sdcard/Fox/Downloads"', f'"/sdcard/{download_dir}"')

# 2) zip loading, Browser Manager, swipe-up
src = (here / "files/gui/browser.cpp").read_text().replace("@FOX_APN@", apn)
src = src.replace("@FOX_ZIP_DIR@", zip_dir).replace("@FOX_DOWNLOAD_DIR@", download_dir)
(rec / "gui/browser.cpp").write_text(src)
shutil.copy(here / "files/gui/foxnet.cpp", rec / "gui/foxnet.cpp")
edit(rec / "gui/Android.bp", '"browser.cpp",\n', '"browser.cpp",\n        "foxnet.cpp",\n')

# the theme engine silently reads math in <placement> as 0, so refuse it here
for tag in re.findall(r"<placement [^>]*>", (here / "files/theme/browser.xml").read_text()):
    for value in re.findall(r'\b[xywh]="([^"]*)"', tag):
        if not re.fullmatch(r"\d+|%\w+%", value):
            sys.exit(f"::error::browser.xml: math is not allowed in placement: {value}")
shutil.copy(here / "files/theme/browser.xml", theme / "pages/browser.xml")
shutil.copy(here / "files/theme/browser_nav.svg", theme / "images/SVG/NavPanel/browser.svg")

edit(theme / "ui.xml", '<variable name="fox_browser_kb" value="0"/>\n',
     '<variable name="fox_browser_kb" value="0"/>\n'
     + "".join(f'\t\t<variable name="{n}" value="{v}"/>\n' for n, v in (
         ("fox_net_cmd", 0), ("fox_data_on", 0), ("fox_5g_only", 0),
         ("fox_data_text", "Mobile data is off"), ("fox_data_state", "Off"),
         ("fox_data_net", "-"), ("fox_data_signal", "-"), ("fox_data_ip", "-"),
         ("fox_data_error", "None"), ("fox_wifi_text", "Wi-Fi is off"),
         ("fox_wifi_ssid", ""), ("fox_kde_summary", "Off"),
         ("fox_wifi_name", ""), ("fox_wifi_pass", ""), ("fox_data_summary", "Mobile data is off"),
         ("fox_browser_state", "Not unpacked yet"), ("fox_wifi_back", "netmanager"),
         ("fox_net_back", "netmanager"), ("fox_browser_ok", 0))))

edit(rec / "gui/objects.hpp", "\tlong long mLastFrame;\n};", "\tlong long mLastFrame;\n\tint mMode;\n};")

# background downloads: pump in the GUI loop, stop before any operation
edit(rec / "gui/objects.hpp", "void fox_browser_shutdown();\n",
     "void fox_browser_shutdown();\nvoid fox_browser_background();\n"
     "void fox_browser_stop_for_operation(const std::string& operation);\n")
edit(rec / "gui/gui.cpp", "\t\tloopTimer(input_timeout_ms);\n\t\tFD_ZERO",
     "\t\tloopTimer(input_timeout_ms);\n\t\tfox_browser_background();\n\t\tFD_ZERO")
edit(rec / "gui/action.cpp", "\tLOGINFO(\"operation_start: '%s'\\n\", operation_name.c_str());\n",
     "\tLOGINFO(\"operation_start: '%s'\\n\", operation_name.c_str());\n\tfox_browser_stop_for_operation(operation_name);\n")

# native list widget used by the Wi-Fi and KDE Connect pages
edit(rec / "gui/objects.hpp", "class GUIPartitionList : public GUIScrollList\n",
     """struct FoxRow
{
\tstd::string text;
\tint icon;
\tstd::function<void()> tap;
	int glyph, bars;
	std::function<void()> tap2;
};

class GUIFoxList : public GUIScrollList
{
public:
\tGUIFoxList(xml_node<>* node);
\tvirtual int Update(void);
\tvirtual int Render(void);
\tvirtual size_t GetItemCount() const;
\tvirtual void RenderItem(size_t itemindex, int yPos, bool selected);
\tvirtual void NotifySelect(size_t item_selected);
\tvirtual void SetPageFocus(int inFocus);
	virtual int NotifyTouch(TOUCH_STATE state, int x, int y);

protected:
\tbool Rebuild();
\tint mType;
\tlong long mLastBuild;
	int mTouchX, mTouchY;
\tstd::vector<FoxRow> mRows;
};

class GUIPartitionList : public GUIScrollList
""")
s = (rec / "gui/objects.hpp").read_text(errors="surrogateescape")
(rec / "gui/objects.hpp").write_text(s.replace("#include", "#include <functional>\n#include", 1),
                                    errors="surrogateescape")
edit(rec / "gui/pages.cpp", '\t\telse if (type == "partitionlist")\n',
     '\t\telse if (type == "foxlist")\n\t\t{\n\t\t\tGUIFoxList* element = new GUIFoxList(child);\n'
     '\t\t\tmObjects.push_back(element);\n\t\t\tmRenders.push_back(element);\n'
     '\t\t\tmActions.push_back(element);\n\t\t}\n\t\telse if (type == "partitionlist")\n')

# status bar signal indicators
edit(rec / "gui/objects.hpp", "class GUIPartitionList : public GUIScrollList\n",
     """class GUIFoxSignal : public GUIObject, public RenderObject
{
public:
\tGUIFoxSignal(xml_node<>* node);
\tvirtual int Render(void);
\tvirtual int Update(void);

protected:
\tint mState;
\tlong long mChecked;
};

class GUIPartitionList : public GUIScrollList
""")
edit(rec / "gui/pages.cpp", '\t\telse if (type == "partitionlist")\n',
     '\t\telse if (type == "foxsignal")\n\t\t{\n\t\t\tGUIFoxSignal* element = new GUIFoxSignal(child);\n'
     '\t\t\tmObjects.push_back(element);\n\t\t\tmRenders.push_back(element);\n\t\t}\n'
     '\t\telse if (type == "partitionlist")\n')
added = 0
for xml in theme.rglob("*.xml"):
    s = xml.read_text(errors="surrogateescape")
    s, n = re.subn(r'(<template name="statusbarinfo">.*?)(</template>)',
                   r'\1<foxsignal><placement x="0" y="0" w="%screen_w%" h="%status_h%"/></foxsignal>\n\t\t\2',
                   s, flags=re.S)
    if n:
        xml.write_text(s, errors="surrogateescape")
        added += n
if not added:
    sys.exit("::error::statusbarinfo template not found in the theme")

# DuckDuckGo: anything in the address box that isn't an address is searched
proto = rec / "gui/browser/protocol.hpp"
edit(proto, "// Deliberately no file:, javascript:, data:, shell handling or implicit search.\n",
     """inline std::string Search(const std::string &query) {
  static const char hex[] = "0123456789ABCDEF";
  std::string url = "https://duckduckgo.com/?q=";
  for (unsigned char c : query) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '.' || c == '_' || c == '~') url += static_cast<char>(c);
    else if (c == ' ') url += '+';
    else { url += '%'; url += hex[c >> 4]; url += hex[c & 15]; }
  }
  return url.size() < 2048 ? url : std::string();
}
// No file:, javascript:, data: or shell handling.
""")
edit(proto, '  for (unsigned char c : value) if (c <= 32 || c == 127 || c == \'\\\\\') return {};\n',
     '  if (value.find("://") == std::string::npos &&\n'
     '      (value.find(\' \') != std::string::npos ||\n'
     '       (value.find(\'.\') == std::string::npos && value.compare(0, 9, "localhost") != 0)))\n'
     '    return Search(value);\n'
     '  for (unsigned char c : value) if (c <= 32 || c == 127 || c == \'\\\\\') return {};\n')
edit(theme / "ui.xml", '<variable name="fox_browser_url" value="https://"/>',
     '<variable name="fox_browser_url" value=""/>')

# 3) one "Advanced" section at the bottom of the Menu page
edit(theme / "resources/vars.xml", '<variable name="row5_1_y" value="1020+%cutout_w%"/>',
     '<variable name="row5_1_y" value="1020+%cutout_w%"/>' + "".join(
         f'\n\t\t<variable name="{n}" value="{v}"/>' for n, v in (
             ("fox_adv_cap_y", "%row5_1_y%+366"), ("fox_adv_y", "%row5_1_y%+426"))))
menu = theme / "pages/advanced.xml"
# Additions shows two rows and scrolls, which leaves room for four Advanced rows
edit(menu, 'h="%adv_additions_h%"', 'h="336"')
# no lock condition here: the rows themselves decide what a locked phone gets
edit(menu, '<action function="page">fox_other_additions</action>\n\t\t\t\t</listitem>\n\t\t\t</listbox>\n',
     '<action function="page">fox_other_additions</action>\n\t\t\t\t</listitem>\n\t\t\t</listbox>\n'
     '''
\t\t\t<text style="caption">
\t\t\t\t<placement x="%gl_text_x%" y="%fox_adv_cap_y%"/>
\t\t\t\t<text>Advanced</text>
\t\t\t</text>

\t\t\t<foxlist style="group_list" type="menu">
\t\t\t\t<placement x="0" y="%fox_adv_y%" w="%screen_w%" h="684"/>
\t\t\t</foxlist>
''')

# 5) faster frame copy (no per-pixel divide or rotation maths when unrotated)
g = rec / "minuitwrp/graphics.cpp"
edit(g, "    for (int y = y0; y < y1; y++) {\n        const unsigned char* row =\n",
     """    if (x1 <= x0) return;
    if (gr_draw->pixel_bytes == 4 && ROTATION_X_DISP(1, 2, gr_draw->width) == 1 &&
        ROTATION_Y_DISP(1, 2, gr_draw->height) == 2) {
        std::vector<int> column(x1 - x0);
        for (int x = x0; x < x1; x++)
            column[x - x0] = (int)((long long)(x - dx) * sw / dw);
        for (int y = y0; y < y1; y++) {
            const uint32_t* in = reinterpret_cast<const uint32_t*>(
                src + (size_t)((long long)(y - dy) * sh / dh) * src_row_bytes);
            uint32_t* to = reinterpret_cast<uint32_t*>(
                gr_draw->data + (size_t)y * gr_draw->row_bytes) + x0;
            for (int i = 0; i < x1 - x0; i++) {
                const uint32_t p = in[column[i]];
                to[i] = red == 2 ? (p | 0xff000000u)
                                 : (0xff000000u | (p & 0x0000ff00u) |
                                    ((p >> 16) & 0xffu) | ((p & 0xffu) << 16));
            }
        }
        return;
    }
    for (int y = y0; y < y1; y++) {
        const unsigned char* row =
""")
s = g.read_text()
g.write_text(s.replace("#include", "#include <stdint.h>\n#include <vector>\n#include", 1))
# 5) speed: keep compiled shaders for the session
edit(jail, '    const_cast<char *>("MESA_SHADER_CACHE_DISABLE=true"),\n',
     '    const_cast<char *>("MESA_SHADER_CACHE_MAX_SIZE=32M"),\n')
# ZINK_DEBUG=sync stalls the GPU around every draw. It is off unless asked for:
# setprop persist.fox.browser.sync 1, then reopen the browser (if layers flicker or go missing)
edit(jail, '  auto *jail = minijail_new();\n',
     '  char zink_sync[PROP_VALUE_MAX]{};\n'
     '  __system_property_get("persist.fox.browser.sync", zink_sync);\n'
     '  auto *jail = minijail_new();\n')
edit(jail, '    const_cast<char *>("ZINK_DEBUG=sync,flushsync"),\n',
     '    const_cast<char *>(zink_sync[0] == \'1\' ? "ZINK_DEBUG=sync,flushsync" : "ZINK_DEBUG=flushsync"),\n'
     # page content is painted by four CPU threads, the GPU puts the layers together
     '    const_cast<char *>("WEBKIT_SKIA_ENABLE_CPU_RENDERING=1"),\n'
     '    const_cast<char *>("WEBKIT_SKIA_CPU_PAINTING_THREADS=4"),\n')
# same frame size as the worker in the browser zip
subprocess.run([sys.executable, str(here / "engine/patch_worker.py"), str(proto)], check=True)
# the menu rows use the same font as the native rows above them (not bolder)
s = menu.read_text(errors="surrogateescape")
box = [m for m in re.findall(r"<listbox\b.*?</listbox>", s, re.S) if "fox_other_additions" in m]
font = box and re.search(r"<font [^>]*/>", box[0])
style = box and re.search(r'<listbox[^>]*style="([^"]+)"', box[0])
if not font and style:
    for xml in theme.rglob("*.xml"):
        d = re.search(r'<style name="%s".*?</style>' % re.escape(style[1]),
                      xml.read_text(errors="surrogateescape"), re.S)
        font = d and re.search(r"<font [^>]*/>", d[0])
        if font:
            break
if font:
    s = re.sub(r'(<foxlist style="group_list" type="menu">)',
               lambda m: m[1] + "\n\t\t\t\t" + font[0], s)
    menu.write_text(s, errors="surrogateescape")
    print("menu rows font:", font[0])
else:
    print("::warning::native menu font not found; menu rows keep the list font")
print("browser added")
