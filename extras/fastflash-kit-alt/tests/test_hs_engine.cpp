#include "twrpinstall/hs_aera_engine.hpp"
#include <cassert>
#include <cstdio>
using namespace hs_engine;
int main() {
  Progress p;
  assert(ParseProgress("AERA_PARTITION system writing 5 10", &p) && p.phase==Phase::kWriting && p.done==5);
  assert(ParseProgress("AERA_PARTITION system written 10 10", &p) && p.phase==Phase::kWritten);
  assert(!ParseProgress("AERA_PARTITION system written 9 10", &p));
  assert(!ParseProgress("AERA_PARTITION system writing 11 10", &p));
  assert(!ParseProgress("AERA_PARTITION system writing 1 10 junk", &p));
  assert(!ParseProgress("system:50", &p));
  assert(ParseProgress("AERA_PARTITION boot failed 0 10", &p) && p.phase==Phase::kFailed);
  assert(Hex(std::string("\x01\xab",2))=="01ab");
  assert(WorkerBudget(8ULL<<30, 4ULL<<30, 8)==14); assert(WorkerBudget(16ULL<<30, 12ULL<<30, 8)==16);
  assert(WorkerBudget(2ULL<<30, 600ULL<<20, 8)==1);
  std::atomic<int> c{0};
  assert(RunParallel(50, 4, [&](size_t){ c++; return true; }) && c==50);
  assert(!RunParallel(5, 2, [&](size_t i){ return i!=3; }));
  printf("hs_aera_engine host tests OK, workers here=%u\n", AvailableWorkers());
}
