// Wi-Fi and KDE Connect behind the OrangeFox list pages, see foxnet.cpp
#pragma once
#include <string>

namespace foxnet {
void Tick();              // every GUI loop pass
void StopForOperation(const std::string& operation);  // releases /data before partitions change
std::string WifiText();
bool WifiUp();
}  // namespace foxnet
