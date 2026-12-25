#include <cstdio>
#include <string>
#include "../src/gui/telegram/cache.hpp"
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
static void dir(const std::string &p) { mkdir(p.c_str(), 0700); }
static void file(const std::string &p) { if (FILE *f = fopen(p.c_str(), "w")) { fputs("x", f); fclose(f); } }
static bool has(const std::string &p) { struct stat s{}; return !lstat(p.c_str(), &s); }
int main(int, char **argv) {
  const std::string top = argv[1], state = top + "/state", cache = top + "/cache", keep = top + "/keep";
  for (const auto &d : {state, state + "/database", state + "/avatars", state + "/previews", cache,
                        cache + "/documents", keep}) dir(d);
  for (const auto &f : {state + "/database/td.binlog", state + "/database/db.sqlite",
                        state + "/database/db.sqlite-wal", state + "/client.conf",
                        state + "/avatars/a.jpg", state + "/previews/p.jpg",
                        cache + "/documents/big", keep + "/precious"}) file(f);
  CHECK(!symlink(keep.c_str(), (cache + "/link").c_str()));
  CHECK(foxtg::ClearCache(state, cache));
  CHECK(has(state + "/database/td.binlog") && has(state + "/client.conf"));
  CHECK(!has(state + "/database/db.sqlite") && !has(state + "/database/db.sqlite-wal"));
  CHECK(!has(state + "/avatars/a.jpg") && !has(state + "/previews/p.jpg"));
  CHECK(!has(cache + "/documents") && !has(cache + "/link"));
  CHECK(has(keep + "/precious"));
  CHECK(foxtg::ClearCache(state, cache));  // nothing left is fine
  // a planted link in place of a whole folder is refused, not followed
  CHECK(!rmdir((state + "/avatars").c_str()) && !symlink(keep.c_str(), (state + "/avatars").c_str()));
  CHECK(!foxtg::ClearCache(state, cache));
  CHECK(has(keep + "/precious"));
  puts("cache clearing ok");
}
