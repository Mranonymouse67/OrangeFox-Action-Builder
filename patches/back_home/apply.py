#!/usr/bin/env python3
"""Make Back / Home leave the old bottom-bar tabs for the sliced home screen.

With the bottom bar gone, tab pages (template base_nav) still send Back and Home
to themselves, and have no back-swipe gesture. Usage: apply.py <bootable/recovery>
"""
import pathlib, re, sys

theme = pathlib.Path(sys.argv[1]) / "gui/theme/portrait_hdpi"
PAGE = re.compile(r'<page name="([^"]+)">.*?</page>', re.S)
KEY = re.compile(r'<action>\s*<touch key="(back|home)"\s*/>.*?</action>(?=\s*(?:<[^/]|</page>|<!--))', re.S)
TARGET = re.compile(r'(<action function="page">)([^<]+)(</action>)')

files = {f: f.read_bytes().decode("utf-8") for f in sorted(theme.rglob("*.xml"))}
tabs = {m[1] for s in files.values() for m in PAGE.finditer(s) if '<template name="base_nav"/>' in m[0]}
roots = tabs | {"filemanagerlist"}
changed = set()

def page(m):
    name, body = m[1], m[0]
    keys = set()

    def key(k):
        keys.add(k[1])
        block = k[0]
        if k[1] == "home":
            if name == "filemanagerlist" and 'function="page"' not in block:
                return block.replace("</action>\n", '</action>\n\t\t\t\t<action function="page">fox_home</action>\n', 1)
            return TARGET.sub(lambda t: t[1] + ("fox_home" if t[2] in roots else t[2]) + t[3], block)
        if name in tabs:
            return TARGET.sub(lambda t: t[1] + ("fox_home" if t[2] == name else t[2]) + t[3], block)
        return block

    out = KEY.sub(key, body)
    if name in tabs:
        out = out.replace('<template name="gestures_basic"/>', '<template name="gestures"/>')
        for k in ("back", "home"):
            if k not in keys:
                out = out.replace("</page>", f'\t<action>\n\t\t\t\t<touch key="{k}"/>\n'
                                  f'\t\t\t\t<action function="page">fox_home</action>\n\t\t\t</action>\n\t\t</page>')
    if out != body:
        changed.add(name)
    return out

for path, text in files.items():
    new = PAGE.sub(page, text)
    if new != text:
        path.write_bytes(new.encode("utf-8"))

if "advanced" not in changed:
    sys.exit("::error::back_home: the advanced page was not changed")
print("back_home: changed " + ", ".join(sorted(changed)))
