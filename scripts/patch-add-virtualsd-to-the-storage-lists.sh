#!/usr/bin/env bash
# Patch - add VirtualSD to the storage lists
cd ${GITHUB_WORKSPACE}/OrangeFox/fox_${MANIFEST_BRANCH}/bootable/recovery
python3 - <<'PY_EOF'
import re, sys
p = "gui/theme/portrait_hdpi/pages/templates/templates.xml"
s = open(p, encoding="utf-8").read()
if 'name="VirtualSD"' in s:
    print("VirtualSD entry already present, nothing to do")
    sys.exit(0)

def entry(var, page):
    return ('\t\t\t\t<listitem name="VirtualSD">\n'
            '\t\t\t\t\t<icon res="sd_card"/>\n'
            '\t\t\t\t\t<condition var1="fileexists" var2="/virtual_sd"/>\n'
            '\t\t\t\t\t<action function="mount">/virtual_sd</action>\n'
            '\t\t\t\t\t<action function="set">' + var + '=/virtual_sd</action>\n'
            '\t\t\t\t\t<action function="set">tw_reload_fm=1</action>\n'
            '\t\t\t\t\t<action function="page">' + page + '</action>\n'
            '\t\t\t\t</listitem>\n')

# Insert a VirtualSD item right after each USB-Storage (/usb_otg) item:
# file manager list (tw_file_location1) and zip location list (tw_zip_location_tmp)
pat = re.compile(r'[ \t]*<listitem name="\{@usb_storage\}">.*?</listitem>\n', re.S)
done = {"tw_file_location1": False, "tw_zip_location_tmp": False}
def add(m):
    block = m.group(0)
    for var, page in (("tw_file_location1", "filemanagerlist"),
                      ("tw_zip_location_tmp", "%sp_back%")):
        if var + "=/usb_otg" in block:
            done[var] = True
            return block + entry(var, page)
    return block
s = pat.sub(add, s)
if not all(done.values()):
    print("::error::could not find the USB-Storage items in templates.xml (upstream changed?)")
    sys.exit(1)
open(p, "w", encoding="utf-8").write(s)
print("VirtualSD entries added:", ", ".join(done))
PY_EOF
git diff --stat -- gui/theme/portrait_hdpi/pages/templates/templates.xml || true
