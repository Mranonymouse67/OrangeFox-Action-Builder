#!/usr/bin/env bash
# Patch - defer /data size scan until after decryption
cd ${GITHUB_WORKSPACE}/OrangeFox/fox_${MANIFEST_BRANCH}/bootable/recovery

# Defer the recursive /data size scan until after decryption finishes
cat > "${RUNNER_TEMP}/defer-data-size.patch" <<'PATCH_EOF'
--- a/partition.cpp
+++ b/partition.cpp
@@ -3274,6 +3274,14 @@
 			        Used = Size - Free;
 			        Backup_Size = 0;
 			        LOGINFO("Skipping data backup size calculation until decryption.\n");
+			} else if (TWFunc::Fox_Property_Get("orangefox.defer_data_size") == "1") {
+			        /*
+			         * Set by Post_Decrypt(): the recursive scan is done afterwards,
+			         * in the background, so that it doesn't delay the end of decryption.
+			         */
+			        Used = Size - Free;
+			        Backup_Size = 0;
+			        LOGINFO("Deferring data backup size calculation until after decryption.\n");
 			} else {
 			        Used = backup_exclusions.Get_Folder_Size(Mount_Point);
 			        Backup_Size = Used;
--- a/partitionmanager.cpp
+++ b/partitionmanager.cpp
@@ -31,6 +31,8 @@
 #include <time.h>
 #include <errno.h>
 #include <fcntl.h>
+#include <atomic>
+#include <thread>
 #include <grp.h>
 #include <pwd.h>
 #include <zlib.h>
@@ -2210,8 +2212,24 @@
 		DataManager::SetValue("tw_settings_path", Fox_Home);
 		LOGINFO("New storage path after decryption: %s\n", dat->Storage_Path.c_str());

+		// Don't scan the whole of /data here; it delays the end of the decryption by many seconds
+		property_set("orangefox.defer_data_size", "1");
 		Update_System_Details();
+		property_set("orangefox.defer_data_size", "0");
 		Output_Partition(dat);
+
+		// Do the (slow) recursive backup size calculation in the background, after the decryption is done
+		static std::atomic<bool> data_size_scan_running(false);
+		if (!data_size_scan_running.exchange(true)) {
+			std::thread([dat]() {
+				uint64_t used = dat->backup_exclusions.Get_Folder_Size(dat->Mount_Point);
+				dat->Used = used;
+				dat->Backup_Size = used;
+				DataManager::SetValue(TW_BACKUP_DATA_SIZE, (int)(used / 1048576LLU));
+				LOGINFO("Data backup size is %iMB (calculated after decryption).\n", (int)(used / 1048576LLU));
+				data_size_scan_running = false;
+			}).detach();
+		}
 		if (!android::base::StartsWith(dat->Actual_Block_Device, "/dev/block/mmcblk")) {
 		if (!dat->Bind_Mount(false))
 			LOGERR("Unable to bind mount /sdcard to %s\n", dat->Storage_Path.c_str());
PATCH_EOF

if ! git apply --ignore-whitespace --check "${RUNNER_TEMP}/defer-data-size.patch"; then
  echo "::error::defer-data-size.patch does not apply to bootable/recovery (upstream changed?)"
  exit 1
fi
git apply --ignore-whitespace "${RUNNER_TEMP}/defer-data-size.patch"
git status --short
