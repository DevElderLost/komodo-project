// Windows share modes on top of Linux files. Linux lets a file that is open be truncated, deleted or renamed;
// Windows refuses unless every handle shares that. Unity's asset cache relies on the refusal (its __lock files).
#pragma once
#include <sys/stat.h>
#include <map>
#include <mutex>
#include <utility>

namespace share {
enum { READ = 1, WRITE = 2, DEL = 4 };  // the values of FILE_SHARE_*
struct Key { dev_t dev = 0; ino_t ino = 0; bool operator<(const Key& o) const { return std::make_pair(dev, ino) < std::make_pair(o.dev, o.ino); } };
struct Use { unsigned access, mode; };
inline std::mutex g_m;  // held by the caller around check + open + add
inline std::multimap<Key, Use> g_open;

// GENERIC_ALL, GENERIC_READ/WRITE, FILE_READ_DATA, FILE_WRITE_DATA, FILE_APPEND_DATA, FILE_EXECUTE, DELETE
inline unsigned accessOf(unsigned a) {
  return ((a & 0x90000021) ? READ : 0) | ((a & 0x50000006) ? WRITE : 0) | ((a & 0x10010000) ? DEL : 0);
}
inline bool conflicts(const Key& k, unsigned access, unsigned mode) {
  if (!access) return false;  // a handle that only asks for attributes never conflicts
  auto r = g_open.equal_range(k);
  for (auto i = r.first; i != r.second; ++i)
    if ((access & ~i->second.mode) || (i->second.access & ~mode)) return true;
  return false;
}
inline void add(const Key& k, unsigned access, unsigned mode) { if (access) g_open.insert({k, {access, mode}}); }
inline void remove(const Key& k, unsigned access, unsigned mode) {
  auto r = g_open.equal_range(k);
  for (auto i = r.first; i != r.second; ++i)
    if (i->second.access == access && i->second.mode == mode) { g_open.erase(i); return; }
}
// may this path be deleted or renamed now?
inline bool busy(const char* path) {
  struct stat st;
  if (stat(path, &st)) return false;
  std::lock_guard<std::mutex> l(g_m);
  auto r = g_open.equal_range({st.st_dev, st.st_ino});
  for (auto i = r.first; i != r.second; ++i) if (!(i->second.mode & DEL)) return true;
  return false;
}
}  // namespace share
