#include "fox_tz.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <ctime>
using namespace fox_tz;
static long off(const std::string& tz, time_t t) { setenv("TZ", tz.c_str(), 1); tzset(); struct tm m; localtime_r(&t,&m); return m.tm_gmtoff/60; }
int main() {
  assert(TzFromGuiSel("IST-5:30;IST") == "IST-5:30");
  assert(std::string(DstFlagFromGuiSel("IST-5:30;IST")) == "0");
  assert(TzFromGuiSel("CET-1;CEST,M3.5.0,M10.5.0") == "CET-1CEST,M3.5.0,M10.5.0");
  assert(std::string(DstFlagFromGuiSel("CET-1;CEST,M3.5.0,M10.5.0")) == "1");
  assert(TzFromGuiSel("UTC0") == "UTC0");
  assert(std::string(DstFlagFromGuiSel("UTC0")) == "0");
  // derived default equals what the time zone page builds for the same entry
  time_t summer = 1782000000, winter = 1767225600;
  assert(off(TzFromGuiSel("CET-1;CEST,M3.5.0,M10.5.0"), summer) == 120);
  assert(off(TzFromGuiSel("CET-1;CEST,M3.5.0,M10.5.0"), winter) == 60);
  assert(off(TzFromGuiSel("IST-5:30;IST"), summer) == 330);
  puts("fox_tz host tests OK");
}
