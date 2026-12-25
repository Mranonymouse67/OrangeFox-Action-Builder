#!/usr/bin/env python3
"""Mount vendor at /vendor_root so the ramdisk's /vendor is never covered.
usage: apply.py <bootable/recovery>   (stops the build if the source no longer matches)"""
import os, re, sys

R = sys.argv[1]
if 'Local_Path = "/vendor_root";' in open(R + '/partitionmanager.cpp', errors='surrogateescape').read():
    sys.exit(print('vendor_root: already applied'))

def sub(f, old, new, count=1):
    s = open(f, encoding='utf-8', errors='surrogateescape', newline='').read()
    assert s.count(old) == count, (f, old, s.count(old))
    open(f, 'w', encoding='utf-8', errors='surrogateescape', newline='').write(s.replace(old, new))

P=R+'/partition.cpp'; M=R+'/partitionmanager.cpp'; F=R+'/twrp-functions.cpp'; K=R+'/kernel_module_loader.cpp'
sub(P,'''		} else if (Mount_Point == "/vendor") {
			Display_Name = "Vendor";
''','''		} else if (Mount_Point == "/vendor" || Mount_Point == "/vendor_root") {
			// Keep the partition off /vendor, which holds the ramdisk's own blobs
			Mount_Point = "/vendor_root";
			Backup_Path = Mount_Point;
			Storage_Path = Mount_Point;
			Backup_Name = "vendor";
			Make_Dir(Mount_Point, true);
			Display_Name = "Vendor";
''')
sub(P,'(Mount_Point == "/system_root" ? "/" : Mount_Point)','(Mount_Point == "/system_root" ? "/" : Mount_Point == "/vendor_root" ? "/vendor" : Mount_Point)')
# lookups: "/vendor" means the partition, as "/system" already does
s=open(M,encoding='utf-8',errors='surrogateescape').read()
for fn in ('Find_Partition_By_Path','Mount_By_Path','UnMount_By_Path'):
    m=re.search(r'\nint TWPartitionManager::%s\(|\nTWPartition\* TWPartitionManager::%s\('%(fn,fn),s)
    a=m.start(); b=s.index('\n}\n',a); body=s[a:b]
    line='string Local_Path = TWFunc::Get_Root_Path(Path);\n'
    assert body.count(line)==1
    body=body.replace(line,line+'\n\tif (Local_Path == "/vendor")\n\t\tLocal_Path = "/vendor_root";\n')
    s=s[:a]+body+s[b:]
open(M,'w',encoding='utf-8',errors='surrogateescape').write(s)
sub(M,'''		return "system";
	else''','''		return "system";
	else if (Mount_Point == "/vendor_root")
		return "vendor";
	else''')
sub(M,'PartitionManager, "/vendor", "build.prop")','PartitionManager, "/vendor_root", "build.prop")')
sub(M,'from /vendor/build.prop','from /vendor_root/build.prop')
# apex is excluded on this device: no reason to mount vendor here
sub(M,'''				if (ven) {
					ven->Mount(Display_Error);
				}
	#ifdef TW_EXCLUDE_APEX''','''	#ifndef TW_EXCLUDE_APEX
				if (ven) {
					ven->Mount(Display_Error);
				}
	#endif
	#ifdef TW_EXCLUDE_APEX''')
# real-vendor file paths
s=open(F,encoding='utf-8',errors='surrogateescape').read()
s=s.replace('static string fstab2 = "/vendor/etc";','static string fstab2 = "/vendor_root/etc";')
s=s.replace('"/odm/etc/fstab.", "/vendor/etc/fstab.",','"/odm/etc/fstab.", "/vendor_root/etc/fstab.",')
a=s.index('// using hardcoded /vendor/'); b=s.index('sync();',a)
s=s[:a]+s[a:b].replace('"/vendor/','"/vendor_root/').replace('hardcoded /vendor/','hardcoded /vendor_root/')+s[b:]
open(F,'w',encoding='utf-8',errors='surrogateescape').write(s)
sub(R+'/gui/action.cpp','umount2("/vendor", MNT_DETACH)','umount2("/vendor_root", MNT_DETACH)')
# modules are in the ramdisk: mount no partition for them
s=open(K).read()
a=s.index('	if (ven) {\n\t\tLOGINFO("Checking mounted /vendor'); b=s.index('	for (auto&& module_dir:vendor_module_dirs) {',a)
s=s[:a]+s[b:]
for old in ['\tmodules_loaded += Try_And_Load_Modules(vendor_dlkm_base_dir, true);\n\tif (modules_loaded >= expected_module_count) goto exit;\n\n',
            '\tif (ven)\n\t\tven->UnMount(false);\n\tif (ven_dlkm)\n\t\tven_dlkm->UnMount(false, MNT_DETACH);\n\n']:
    assert s.count(old) == 1, ('kernel_module_loader.cpp', old)
    s = s.replace(old, '')
for l in ['	std::string vendor_dlkm_base_dir(VENDOR_DLKM_MODULE_DIR);\n','	TWPartition* ven = PartitionManager.Find_Partition_By_Path("/vendor");\n','	TWPartition* ven_dlkm = PartitionManager.Find_Partition_By_Path("/vendor_dlkm");\n','	// check /vendor/lib/modules/N.N (vendor mounted)\n','	// check /vendor/lib/modules/N.N-gki (vendor mounted)\n','	// check /vendor_dlkm/lib/modules (vendor_dlkm mounted)\n']:
    assert s.count(l)==1,l; s=s.replace(l,'')
old='PartitionManager.UnMount_By_Path(module_dir.c_str(), false, MNT_DETACH);'
assert s.count(old)==1; s=s.replace(old,'umount2(module_dir.c_str(), MNT_DETACH);')
open(K,'w').write(s)
sub(M, 'if (Part->Mount_Point == "/vendor") {', 'if (Part->Mount_Point == "/vendor_root") {')
sub(F, '(root == "/vendor") ||', '(root == "/vendor_root") ||', 2)
print('vendor_root: applied')
