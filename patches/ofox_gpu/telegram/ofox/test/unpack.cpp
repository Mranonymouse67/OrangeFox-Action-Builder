#include <cstdio>
#include "../src/gui/telegram/runtime.hpp"
int main(int argc, char** argv) {
  if (argc != 4) return 2;
  foxtg::Preparation p;
  foxtg::PrepareRuntime(p, argv[1], argv[2], argv[3]);
  if (!p.verified) { printf("rejected: %s\n", p.error.c_str()); return 1; }
  printf("%s\n", p.directory.c_str());
}
