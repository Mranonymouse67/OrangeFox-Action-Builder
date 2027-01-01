// Helpers of patches/fixes. See patches/fixes/README.md
#ifndef FOX_FIXES_HPP
#define FOX_FIXES_HPP
#include <atomic>
#include <string>

// The folder size scan that runs in the background after decryption (exclude.cpp)
extern std::atomic<bool> fox_scan_stop;
extern std::atomic<int> fox_scans_running;

// Before /data is wiped: stop the size scan. For a format also end the programs that keep /data busy
// and undo what is mounted inside it.
void fox_release_data(bool format);
// Unmount everything below this folder (it ends with a slash), the newest first
void fox_unmount_below(const std::string& prefix);
// The file manager opens this folder: mount its storage if that has not been done
void fox_mount_storage(const std::string& folder);
// After a ROM was installed: put this recovery in the other slot if the option is on and it is not there
void fox_reflash_recovery();
#endif
