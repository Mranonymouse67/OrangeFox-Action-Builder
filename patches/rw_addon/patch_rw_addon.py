#!/usr/bin/env python3
"""Add an "rw" section (Mount super as rw / Unmount) under "Other" in the Fox Addons page.
usage: patch_rw_addon.py <path to bootable/recovery>
The buttons run /system/bin/rw (from the device tree) and show its output in the console page.
The whole section is hidden if /system/bin/rw does not exist in the recovery.
"""
import sys, re
rec = sys.argv[1].rstrip("/")
theme = rec + "/gui/theme/portrait_hdpi"
adv, vars_ = theme + "/pages/advanced.xml", theme + "/resources/vars.xml"
MARK = "<!-- rw_section -->"

def item(title, cmd, busy, done):
    return f'''\t\t\t\t<listitem name="{title}">
\t\t\t\t\t<icon res="archive"/>
\t\t\t\t\t<action function="set">tw_back=fox_modules</action>
\t\t\t\t\t<action function="set">tw_action=terminalcommand</action>
\t\t\t\t\t<action function="set">tw_action_param={cmd}</action>
\t\t\t\t\t<action function="set">tw_text1={title}</action>
\t\t\t\t\t<action function="set">tw_action_text1={busy}</action>
\t\t\t\t\t<action function="set">tw_action_text2=super</action>
\t\t\t\t\t<action function="set">tw_complete_text1={done}</action>
\t\t\t\t\t<action function="set">tw_slider_text={{@swipe_to_confirm}}</action>
\t\t\t\t\t<action function="page">confirm_action</action>
\t\t\t\t</listitem>
'''

def block(ksu_op, cap_y, list_y):
    cond = f'''\t\t\t\t<condition var1="fox_support_ksu" op="{ksu_op}" var2="1"/>
\t\t\t\t<condition var1="fileexists" var2="/system/bin/rw"/>
'''
    return f'''\t\t\t<text style="caption">
{cond}\t\t\t\t<placement x="%gl_text_x%" y="%{cap_y}%"/>
\t\t\t\t<text>rw</text>
\t\t\t</text>

\t\t\t<listbox style="group_list">
{cond}\t\t\t\t<placement x="0" y="%{list_y}%" w="%screen_w%" h="%bl_h2%"/>
''' + item("Mount super as rw", "/system/bin/rw", "Mounting", "Mounted") \
    + item("Unmount super", "/system/bin/rw unmount", "Unmounting", "Unmounted") + "\t\t\t</listbox>\n"

s = open(adv, encoding="utf-8").read()
if MARK in s:
    print("rw section already present"); sys.exit(0)
p = s.index('<page name="fox_modules">')
t = s.index('\t\t\t<template name="base"/>', p)
new = (f"\t\t\t{MARK}\n"
       "\t\t\t<!-- no KernelSU section: right under \"Other\" -->\n" + block("!=", "row7_1a_y", "row7_2a_y") +
       "\n\t\t\t<!-- KernelSU section is shown: go below it -->\n" + block("==", "rw_b_cap_y", "rw_b_list_y") + "\n")
open(adv, "w", encoding="utf-8").write(s[:t] + new + s[t:])

v = open(vars_, encoding="utf-8").read()
anchor = re.search(r'^[ \t]*<variable name="row9_1_y"[^\n]*\n', v, re.M)
if not anchor:
    sys.exit("::error::row9_1_y not found in vars.xml (upstream changed?)")
extra = ('\t\t<variable name="rw_b_cap_y" value="2070+%cutout_w%"/>\n'
         '\t\t<variable name="rw_b_list_y" value="2130+%cutout_w%"/>\n')
open(vars_, "w", encoding="utf-8").write(v[:anchor.end()] + extra + v[anchor.end():])
print("rw section added to Fox Addons")
