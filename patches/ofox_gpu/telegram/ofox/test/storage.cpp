// StateBase with folders standing in for the mounts. /dev/shm is tmpfs, which
// plays the part of an unmounted /virtual_sd.
#include <cstdio>
#include <string>
#include <sys/stat.h>
#include "../src/gui/telegram/storage.hpp"
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(int, char **argv) {
  const std::string disk = argv[1], data = disk + "/data", sd = disk + "/vsd";
  mkdir(data.c_str(), 0700); mkdir((data + "/media").c_str(), 0700); mkdir(sd.c_str(), 0700);
  CHECK(foxtg::StateBase(sd.c_str(), data.c_str()) == (foxtg::Usable(sd.c_str()) ? sd : data));
  CHECK(foxtg::StateBase("/dev/shm", data.c_str()) == data);
  CHECK(foxtg::StateBase("/nonexistent", data.c_str()) == data);
  CHECK(foxtg::StateBase(sd.c_str(), "/nonexistent").empty());  // Data locked
  puts("storage choice ok");
}
