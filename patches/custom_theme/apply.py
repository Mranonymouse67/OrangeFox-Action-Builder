#!/usr/bin/env python3
"""Custom twres.zip support. Usage: apply.py <bootable/recovery>"""
import pathlib, shutil, sys
here, rec = pathlib.Path(__file__).resolve().parent, pathlib.Path(sys.argv[1])
done = {}
def edit(rel, old, new):
    p = rec / rel
    s = done.get(p) or p.read_bytes()
    crlf = b"\r\n" in s
    t = s.decode("utf-8", "surrogateescape").replace("\r\n", "\n")
    if t.count(old) != 1:
        sys.exit(f"::error::custom theme: anchor found {t.count(old)} times in {rel}: {old!r}")
    t = t.replace(old, new)
    done[p] = (t.replace("\n", "\r\n") if crlf else t).encode("utf-8", "surrogateescape")

g = "gui/gui.cpp"
edit(g, '#include "blanktimer.hpp"\n', '#include "blanktimer.hpp"\n#include "fox_theme.hpp"\n')
edit(g, 'theme_path = DataManager::GetSettingsStoragePath() + "/theme/ui.zip";\n\t\tif (check || ',
        'theme_path = fox_theme_pick(true);\n\t\tif (check || theme_path.empty() || ')
edit(g, 'theme_path += "/Fox/.bin./xd.zip";\n', 'theme_path += "/Fox/.bin./xd.zip";\n'
        '\tstd::string mine = fox_theme_pick(true);\n'
        '\tif (!mine.empty() && PageManager::ReloadPackage("OrangeFox", mine) == 0)\n'
        '\t\tPageManager::ChangePage("main");\n')
p = "gui/pages.cpp"
edit(p, '#include "blanktimer.hpp"\n', '#include "blanktimer.hpp"\n#include "fox_theme.hpp"\n#include "fox_preview.hpp"\n')
edit(p, 'theme_path += "/theme/ui.zip";\n\tif (ret_val != 0 || ',
        'theme_path = fox_theme_pick(false);\n\tif (ret_val != 0 || theme_path.empty() || ')
edit(p, '\t\telse if (type == "terminal")\n',
        '\t\telse if (type == "foxpreview")\n\t\t{\n\t\t\tGUIFoxPreview* element = new GUIFoxPreview(child);\n'
        '\t\t\tmObjects.push_back(element);\n\t\t\tmRenders.push_back(element);\n\t\t}\n'
        '\t\telse if (type == "terminal")\n')
edit("gui/objects.hpp", "\tint repackimage(std::string arg);\n", "\tint repackimage(std::string arg);\n\tint ftheme(std::string arg);\n")
a = "gui/action.cpp"
edit(a, '#include "blanktimer.hpp"\n', '#include "blanktimer.hpp"\n#include "fox_theme.hpp"\n')
edit(a, "ADD_ACTION(wlfx);\n", "ADD_ACTION(wlfx);\n      ADD_ACTION(ftheme);\n")
edit(a, "int GUIAction::repackimage(std::string arg __unused)\n", r'''int GUIAction::ftheme(std::string arg)
{
	const std::string zip = DataManager::GetStrValue("fox_ctheme_file");
	const std::string live = fox_theme_live(), flag = fox_theme_default_flag();
	const std::string dir = DataManager::GetSettingsStoragePath() + "/theme";
	if (arg == "inspect") {
		fox_theme_inspect(zip);
		return gui_changePage("fox_ctheme_preview");
	}
	if (arg == "load" || arg == "default") {
		TWFunc::Recursive_Mkdir(dir);
		if (arg == "load") {
			if (TWFunc::Exec_Cmd("cp -f " + fox_quote(zip) + " " + fox_quote(live)) != 0) {
				gui_print_color("error", "Could not copy the theme.\n");
				return 0;
			}
			unlink(flag.c_str());
		} else {
			unlink(live.c_str());
			TWFunc::Exec_Cmd("touch " + fox_quote(flag));
		}
		fox_theme_skipped() = false;
		DataManager::SetValue("of_reload_back", "fox_ctheme");
		PageManager::RequestReload();
		return 0;
	}
	operation_start("Theme rebuild");
	int failed = simulate ? 0 : (fox_theme_rebuild(zip) ? 0 : 1);
	operation_end(failed);
	return 0;
}

int GUIAction::repackimage(std::string arg __unused)
''')
edit("twrp-functions.cpp", '\t        AppendLineToFile (cmd_script2, "LOGINFO \\"- Flashing repacked image ...\\"");\n',
     '\t        AppendLineToFile (cmd_script2, "[ ! -f /tmp/fox_theme_guard ] || [ $(stat -c %s new-boot.img) -le $(blockdev --getsize64 \\"" + tmpstr + "\\") ] || abort \\"- Image too big for the partition. Nothing was flashed.\\"");\n'
     '\t        AppendLineToFile (cmd_script2, "LOGINFO \\"- Flashing repacked image ...\\"");\n')
x = "gui/theme/portrait_hdpi/pages/customization.xml"
edit(x, '<action function="page">ext_custom_theme</action>\n\t\t\t\t</listitem>\n',
        '<action function="page">ext_custom_theme</action>\n\t\t\t\t</listitem>\n'
        '\t\t\t\t<listitem name="Custom theme (twres)">\n\t\t\t\t\t<icon res="style"/>\n'
        '\t\t\t\t\t<action function="page">fox_ctheme</action>\n\t\t\t\t</listitem>\n')
edit(x, "</pages>", (here / "pages.xml").read_text() + "\t</pages>")

# rows for the theme pages, shifted with the status bar like the stock ones
rows = {"help1": 570, "help2": 630, "name": 270, "info1": 350, "info2": 420, "info3": 490, "list": 580, "shot": 900}
edit("gui/theme/portrait_hdpi/resources/vars.xml", '<variable name="row0_a_y" ',
     "".join(f'<variable name="fox_ct_{k}" value="{v}+%cutout_w%"/>\n\t\t' for k, v in rows.items())
     + '<variable name="row0_a_y" ')

for p_, data in done.items():
    p_.write_bytes(data)
for name in ("fox_theme.hpp", "fox_preview.hpp"):
    shutil.copy(here / name, rec / "gui" / name)
print("custom theme added")
