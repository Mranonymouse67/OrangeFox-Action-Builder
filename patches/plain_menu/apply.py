#!/usr/bin/env python3
"""Plain build menu: replace the "Other" row with the rows that were inside it
(Terminal, plus rows that only show when needed, such as decrypt).
Usage: apply.py <bootable/recovery>"""
import pathlib, re, sys

path = pathlib.Path(sys.argv[1]) / "gui/theme/portrait_hdpi/pages/advanced.xml"
raw = path.read_bytes().decode("utf-8")
text = raw.replace("\r\n", "\n")

def die(what):
    sys.exit("::error::plain_menu: " + what)

other_page = re.search(r'<page name="fox_other_additions">.*?</page>', text, re.S) or die("no Other page")
rows = re.findall(r'[ \t]*<listitem\b.*?</listitem>\n', other_page[0], re.S)
if not any('function="page">terminal<' in r for r in rows):
    rows.append('\t\t\t\t<listitem name="{@terminal_btn}">\n\t\t\t\t\t<icon res="terminal"/>\n'
                '\t\t\t\t\t<action function="page">terminal</action>\n\t\t\t\t</listitem>\n')
moved = "".join(rows).replace("tw_back=fox_other_additions<", "tw_back=advanced<")

menu = re.search(r'<page name="advanced">.*?</page>', text, re.S) or die("no menu page")
items = re.findall(r'[ \t]*<listitem\b.*?</listitem>\n', menu[0], re.S)
other = [i for i in items if 'function="page">fox_other_additions<' in i]
if len(other) != 1:
    die("expected one Other row, found %d" % len(other))

text = text[:menu.start()] + menu[0].replace(other[0], moved) + text[menu.end():]
path.write_bytes((text.replace("\n", "\r\n") if "\r\n" in raw else text).encode("utf-8"))
print("plain_menu: Other replaced by %d row(s)" % len(rows))
