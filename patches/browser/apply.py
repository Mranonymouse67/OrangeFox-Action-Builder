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
for name in ("host.cpp", "host.hpp", "draw.hpp"):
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

# 2) zip loading, quick settings, swipe-down
src = (here / "files/gui/browser.cpp").read_text().replace("@FOX_APN@", apn)
src = src.replace("@FOX_ZIP_DIR@", zip_dir).replace("@FOX_DOWNLOAD_DIR@", download_dir)
(rec / "gui/browser.cpp").write_text(src)
# the theme engine silently reads math in <placement> as 0, so refuse it here
for tag in re.findall(r"<placement [^>]*>", (here / "files/theme/browser.xml").read_text()):
    for value in re.findall(r'\b[xywh]="([^"]*)"', tag):
        if not re.fullmatch(r"\d+|%\w+%", value):
            sys.exit(f"::error::browser.xml: math is not allowed in placement: {value}")
shutil.copy(here / "files/theme/browser.xml", theme / "pages/browser.xml")
shutil.copy(here / "files/theme/browser_nav.svg", theme / "images/SVG/NavPanel/browser.svg")

edit(rec / "gui/objects.hpp", "void fox_browser_shutdown();\n",
     "void fox_browser_shutdown();\nvoid fox_browser_refresh();\n")
edit(rec / "gui/pages.cpp", "\t\t\tfox_browser_shutdown();\n",
     "\t\t\tfox_browser_shutdown();\n\t\tfox_browser_refresh();\n")
edit(theme / "ui.xml", '<variable name="fox_browser_kb" value="0"/>\n',
     '<variable name="fox_browser_kb" value="0"/>\n'
     + "".join(f'\t\t<variable name="{n}" value="{v}"/>\n' for n, v in (
         ("fox_browser_ready", 0), ("fox_data_on", 0), ("fox_5g_only", 0),
         ("fox_data_text", "Mobile data is off"), ("fox_data_state", "Off"),
         ("fox_data_net", "-"), ("fox_data_signal", "-"), ("fox_data_ip", "-"),
         ("fox_data_error", "None"), ("fox_dl_label", "Browser"))))

# the tab object (tap / hold) and the toggle overlay drawn above every page
edit(rec / "gui/objects.hpp", "class GUIBrowser : public",
     """// The Browser tab: tap opens it, a one second hold shows the data toggles.
class GUIBrowserTab : public GUIObject, public RenderObject, public ActionObject
{
public:
	GUIBrowserTab(xml_node<>* node);

	virtual int Render(void);
	virtual int Update(void);
	virtual int NotifyTouch(TOUCH_STATE state, int x, int y);

protected:
	bool mPressed, mHeld;
	long long mSince;
};

class GUIBrowser : public""")
edit(rec / "gui/objects.hpp", "\tlong long mLastFrame;\n};", "\tlong long mLastFrame;\n\tint mMode;\n};")
pages = rec / "gui/pages.cpp"
edit(pages, '\t\telse if (type == "browser")\n',
     '\t\telse if (type == "browsertab")\n\t\t{\n'
     '\t\t\tGUIBrowserTab* element = new GUIBrowserTab(child);\n'
     '\t\t\tmObjects.push_back(element);\n\t\t\tmRenders.push_back(element);\n'
     '\t\t\tmActions.push_back(element);\n\t\t}\n'
     '\t\telse if (type == "browser")\n')
edit(pages, "int PageManager::Render(void)\n",
     "int fox_overlay_update();\nvoid fox_overlay_render();\n"
     "bool fox_overlay_touch(TOUCH_STATE state, int x, int y);\nbool fox_overlay_open();\n\n"
     "int PageManager::Render(void)\n")
edit(pages, "\tint res = (mCurrentSet ? mCurrentSet->Render() : -1);\n",
     "\tint res = (mCurrentSet ? mCurrentSet->Render() : -1);\n\tfox_overlay_render();\n")
edit(pages, "\tint res = (mCurrentSet ? mCurrentSet->Update() : -1);\n",
     """\tint res = (mCurrentSet ? mCurrentSet->Update() : -1);
	const int overlay_res = fox_overlay_update();
	if (overlay_res > res)
		res = overlay_res;
	if (res == 1 && fox_overlay_open())
		res = 2;  // partial page updates would paint over the overlay
""")
edit(pages, "\treturn (mCurrentSet ? mCurrentSet->NotifyTouch(state, x, y) : -1);\n",
     "\tif (fox_overlay_touch(state, x, y))\n\t\treturn 0;\n"
     "\treturn (mCurrentSet ? mCurrentSet->NotifyTouch(state, x, y) : -1);\n")

# background downloads: pump in the GUI loop, stop before any operation
edit(rec / "gui/objects.hpp", "void fox_browser_refresh();\n",
     "void fox_browser_refresh();\nvoid fox_browser_background();\n"
     "void fox_browser_stop_for_operation();\n")
edit(rec / "gui/gui.cpp", "\t\tloopTimer(input_timeout_ms);\n\t\tFD_ZERO",
     "\t\tloopTimer(input_timeout_ms);\n\t\tfox_browser_background();\n\t\tFD_ZERO")
edit(rec / "gui/action.cpp", "\tLOGINFO(\"operation_start: '%s'\\n\", operation_name.c_str());\n",
     "\tLOGINFO(\"operation_start: '%s'\\n\", operation_name.c_str());\n\tfox_browser_stop_for_operation();\n")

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

# 3) tab icon in every colour style, tinted like the Menu icon
styled = 0
for f in (theme / "themes").rglob("*.xml"):
    raw = f.read_bytes()
    new = re.sub(rb'([ \t]*<image name="nav_menu(_d)?" [^\n]*\n)',
                 lambda m: m[1] + m[1].replace(b"nav_menu", b"nav_browser").replace(b"menu.svg", b"browser.svg"),
                 raw)
    if new != raw:
        f.write_bytes(new)
        styled += 1
if not styled:
    sys.exit("::error::nav_menu icons not found")

# 4) bottom bar: 4 tabs normally, 5 tabs (Browser at the right) when a zip is present
base = theme / "pages/templates/base.xml"
s = base.read_text()
start = s.index('<template name="base_nav_basic">')
first = s.rindex("\n", 0, s.index("<image>", start)) + 1
end = s.index('<template name="navbar_home"/>', first)
block = s[first:end]
# closing tags are matched at the element's own indentation (<text> has a nested <text>)
elements = re.findall(r"^\t\t\t<(image|text|button|fill)\b([^>]*)>(.*?)^\t\t\t</\1>", block, re.S | re.M)
wide_x = {"%nav_item_1%": "146", "%nav_item_2%": "343", "%nav_item_3%": "540",
          "%nav_item_4%": "737", "%np_pill_x1%": "50", "%np_pill_x2%": "247",
          "%np_pill_x3%": "444", "%np_pill_x4%": "641"}
moving = re.compile("|".join(map(re.escape, wide_x)))


def element(tag, attrs, body, ready=None):
    cond = "" if ready is None else f'\n\t\t\t\t<condition var1="fox_browser_ready" var2="{ready}"/>'
    return f"\t\t\t<{tag}{attrs}>{cond}{body.rstrip()}\n\t\t\t</{tag}>\n\n"


out = ""
for tag, attrs, body in elements:
    if moving.search(body):
        out += element(tag, attrs, body, 0)
        out += element(tag, attrs, moving.sub(lambda m: wide_x[m[0]], body), 1)
    else:
        out += element(tag, attrs, body)
if len(elements) < 20 or not moving.search(block):
    sys.exit("::error::bottom bar layout changed upstream")
place = '\n\t\t\t\t<placement x="934" y="%{}%" placement="4"/>'
out += element("image", "", '\n\t\t\t\t<image resource="nav_browser_d"/>' + place.format("nav_icon_y"), 1)
out += element("text", ' style="nav_panel_d"', place.format("nav_text_y") + "\n\t\t\t\t<text>%fox_dl_label%</text>", 1)
out += element("browsertab", "", '\n\t\t\t\t<placement x="836" y="%nav_item_y%" w="196" h="150"/>', 1)
base.write_text(s[:first] + out + "\t\t\t" + s[end:])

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
# 5) speed: less waiting in Zink, keep compiled shaders for the session
edit(jail, '    const_cast<char *>("ZINK_DEBUG=sync,flushsync"),\n',
     '    const_cast<char *>("ZINK_DEBUG=flushsync"),\n')
edit(jail, '    const_cast<char *>("MESA_SHADER_CACHE_DISABLE=true"),\n',
     '    const_cast<char *>("MESA_SHADER_CACHE_MAX_SIZE=32M"),\n')
print("browser added")
