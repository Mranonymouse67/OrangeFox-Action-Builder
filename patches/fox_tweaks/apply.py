#!/usr/bin/env python3
"""Disable Fix Contexts and put Terminal on the Fox Addons page.
Usage: apply.py <bootable/recovery>. Run after patches/sliced_home."""
import pathlib, re, sys

rec = pathlib.Path(sys.argv[1])
done = {}

def edit(rel, pattern, new, count=1):
    """Regex edit. count=None means the match is optional."""
    p = rec / rel
    s = done.get(p) or p.read_bytes()
    crlf = b"\r\n" in s
    t = s.decode("utf-8", "surrogateescape").replace("\r\n", "\n")
    t, n = re.subn(pattern, new, t)
    if count is not None and n != count:
        sys.exit(f"::error::fox_tweaks: expected {count} match in {rel}, found {n}: {pattern}")
    done[p] = (t.replace("\n", "\r\n") if crlf else t).encode("utf-8", "surrogateescape")

adv = "gui/theme/portrait_hdpi/pages/advanced.xml"
# menu row (sliced_home may already have removed it) and the confirm page
edit(adv, r'[ \t]*<listitem name="\{@fix_contexts_hdr\}">(?:(?!</listitem>).)*?</listitem>\n'.replace("(?:", "(?s:"), "", None)
edit(adv, r'[ \t]*<page name="fixcontexts">(?s:.*?)</page>\n', "")

# every caller (menu action, "twrp fixperms"/"fixcontexts" scripts) now does nothing
edit("partitionmanager.cpp", r'(int TWPartitionManager::Fix_Contexts\(void\)\s*\{\n)',
     r'\1\tgui_print("Fix Contexts is disabled in this build.\\n");\n\treturn 0;\n')
edit("fixContexts.cpp", r'(int fixContexts::fixDataMediaContexts\([^)]*\)\s*\{\n)',
     r'\1\tLOGINFO("Fix Contexts is disabled, skipping %s\\n", Mount_Point.c_str());\n\treturn 0;\n')

# Terminal as the first row of Fox Addons > Other, no new section
term = ('\t\t\t\t<listitem name="{@terminal_btn}">\n'
        '\t\t\t\t\t<icon res="terminal"/>\n'
        '\t\t\t\t\t<action function="page">terminal</action>\n'
        '\t\t\t\t</listitem>\n')
edit(adv, r'([ \t]*<listitem name="\{@module_of_set\}">\n)', lambda m: term + m[1])

for p, data in done.items():
    p.write_bytes(data)
print("fox_tweaks: Fix Contexts disabled, Terminal added to Fox Addons")
