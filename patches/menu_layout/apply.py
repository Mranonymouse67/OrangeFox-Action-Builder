#!/usr/bin/env python3
"""Menu page: every list shows whole rows, and all the added entries fit on the screen.
Usage: apply.py <bootable/recovery> build|plain     Run after the other patches that change advanced.xml.

A row is 144 high. build (no bottom bar): Additions 3 rows, Advanced 5 (Network, Browser, KDE Connect, Telegram,
Signal); Reflash and Copy log move to Other. plain (bottom bar, no messengers): Additions 5 rows, Advanced 3."""
import pathlib, re, sys

rec, kind = pathlib.Path(sys.argv[1]), sys.argv[2]
theme = rec / "gui/theme/portrait_hdpi"
ROW = 144
rows_add, rows_adv = {"build": (3, 5), "plain": (5, 3)}[kind]

def die(what):
    sys.exit("::error::menu_layout: " + what)

def read(p):
    raw = p.read_bytes().decode("utf-8")
    return raw.replace("\r\n", "\n"), "\r\n" in raw

def one(pattern, new, text, what):
    text, n = re.subn(pattern, new, text, flags=re.S)
    if n != 1:
        die(f"{what}: {n} matches")
    return text

adv, vars_ = theme / "pages/advanced.xml", theme / "resources/vars.xml"
text, crlf = read(adv)
v, v_crlf = read(vars_)
if "%fox_adv_y%" not in text:
    sys.exit(print("menu_layout: no Advanced list in this build, nothing to do"))

def page_of(name):
    return re.search(r'<page name="%s">.*?</page>' % name, text, re.S) or die("no page " + name)

menu = page_of("advanced")
body = one(r'(<placement x="0" y="%row5_1_y%" w="%screen_w%" h=")\d+("/>)', r"\g<1>%d\2" % (rows_add * ROW), menu[0], "Additions")
body = one(r'(<placement x="0" y="%fox_adv_y%" w="%screen_w%" h=")\d+("/>)', r"\g<1>%d\2" % (rows_adv * ROW), body, "Advanced")
moved = ""
if kind == "build":
    for name in ("{@reflash_twrp}", "{@copy_log_btn}"):
        item = re.search(r'[ \t]*<listitem name="%s">.*?</listitem>\n' % re.escape(name), body, re.S) or die("no row " + name)
        body = body.replace(item[0], "", 1)
        moved += item[0].replace("tw_back=advanced<", "tw_back=fox_other_additions<")
text = text[:menu.start()] + body + text[menu.end():]
if moved:
    other = page_of("fox_other_additions")
    at = other[0].index('<placement x="0" y="%ab_h%"')
    at = other[0].index("\n", at) + 1
    text = text[:other.start()] + other[0][:at] + moved + other[0][at:] + text[other.end():]

end = rows_add * ROW
for var, gap in (("fox_adv_cap_y", 30), ("fox_adv_y", 90)):
    v = one(r'(<variable name="%s" value="%%row5_1_y%%\+)\d+("/>)' % var, r"\g<1>%d\2" % (end + gap), v, var)
for p, s, c in ((adv, text, crlf), (vars_, v, v_crlf)):
    p.write_bytes((s.replace("\n", "\r\n") if c else s).encode("utf-8"))
print(f"menu_layout: Additions {rows_add} rows, Advanced {rows_adv} rows")
