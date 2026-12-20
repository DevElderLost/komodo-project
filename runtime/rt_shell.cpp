// shell32, shlwapi, winsock basics, interlocked lists and the Local/Global allocators.
#include "rt.h"
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <vector>

static std::string nar(const u16* w) { std::string s; for (; w && *w; w++) s += *w < 128 ? (char)*w : '?'; return s; }
static void putW(u16* d, const std::string& s) { size_t i = 0; for (; i < s.size(); i++) d[i] = (u8)s[i]; d[i] = 0; }
static u16* newW(const std::string& s) { u16* d = (u16*)galloc(s.size() * 2 + 2); putW(d, s); return d; }
static std::string canon(std::string p) {  // \ and / both separate; "." and ".." are resolved
  std::vector<std::string> out; std::string part, prefix;
  if (p.size() > 1 && p[1] == ':') { prefix = p.substr(0, 2); p = p.substr(2); }
  for (size_t i = 0; i <= p.size(); i++) {
    if (i == p.size() || p[i] == '\\' || p[i] == '/') { if (part == "..") { if (!out.empty()) out.pop_back(); } else if (!part.empty() && part != ".") out.push_back(part); part.clear(); }
    else part += p[i];
  }
  std::string r = prefix + "\\";
  for (size_t i = 0; i < out.size(); i++) { r += out[i]; if (i + 1 < out.size()) r += "\\"; }
  return r;
}
static std::mutex g_sl;

void reg_shell() {
  DEF("CommandLineToArgvW", [](const u16* cl, int* argc) -> u16** {
    std::vector<std::string> v; std::string cur; bool q = false, has = false;
    std::string s = nar(cl);
    for (char c : s) {
      if (c == '"') { q = !q; has = true; }
      else if ((c == ' ' || c == '\t') && !q) { if (has || !cur.empty()) v.push_back(cur); cur.clear(); has = false; }
      else cur += c;
    }
    if (has || !cur.empty()) v.push_back(cur);
    u16** a = (u16**)galloc(8 * (v.size() + 1));
    for (size_t i = 0; i < v.size(); i++) a[i] = newW(v[i]);
    a[v.size()] = nullptr; if (argc) *argc = (int)v.size(); return a;
  });
  DEF("LocalFree", [](void* p) -> void* { gfree(p); return nullptr; });
  DEF("LocalAlloc", [](u32 f, u64 n) -> void* { void* p = galloc(n); if (p && (f & 0x40)) memset(p, 0, n); return p; });
  DEF("GlobalAlloc", [](u32 f, u64 n) -> void* { void* p = galloc(n); if (p && (f & 0x40)) memset(p, 0, n); return p; });
  DEF("GlobalFree", [](void* p) -> void* { gfree(p); return nullptr; });
  DEF("SystemTimeToFileTime", [](const u16* t, u64* f) -> int {
    struct tm x = {}; x.tm_year = t[0] - 1900; x.tm_mon = t[1] - 1; x.tm_mday = t[3]; x.tm_hour = t[4]; x.tm_min = t[5]; x.tm_sec = t[6];
    *f = ((u64)timegm(&x) + 11644473600ull) * 10000000ull + t[7] * 10000ull; return 1;
  });
  // ---- shlwapi
  DEF("PathFileExistsW", [](const u16* p) -> int { struct stat st; return stat(hostPath(nar(p).c_str()).c_str(), &st) == 0; });
  DEF("PathFileExistsA", [](const char* p) -> int { struct stat st; return stat(hostPath(p).c_str(), &st) == 0; });
  DEF("PathIsDirectoryW", [](const u16* p) -> int { struct stat st; return stat(hostPath(nar(p).c_str()).c_str(), &st) == 0 && S_ISDIR(st.st_mode); });
  DEF("PathCanonicalizeW", [](u16* d, const u16* s) -> int { putW(d, canon(nar(s))); return 1; });
  DEF("PathCombineW", [](u16* d, const u16* a, const u16* b) -> u16* { std::string x = nar(a), y = nar(b); std::string r = (!y.empty() && (y[0] == '\\' || (y.size() > 1 && y[1] == ':'))) ? y : x + "\\" + y; putW(d, canon(r)); return d; });
  DEF("PathAppendW", [](u16* d, const u16* b) -> int { std::string x = nar(d); putW(d, canon(x + "\\" + nar(b))); return 1; });
  DEF("PathFindFileNameW", [](const u16* p) -> const u16* { const u16* r = p; for (const u16* q = p; *q; q++) if (*q == '\\' || *q == '/') r = q + 1; return r; });
  DEF("PathFindExtensionW", [](const u16* p) -> const u16* { const u16* r = nullptr; const u16* q = p; for (; *q; q++) { if (*q == '.') r = q; if (*q == '\\' || *q == '/') r = nullptr; } return r ? r : q; });
  DEF("PathRemoveFileSpecW", [](u16* p) -> int { u16* last = nullptr; for (u16* q = p; *q; q++) if (*q == '\\' || *q == '/') last = q; if (!last) return 0; *last = 0; return 1; });
  DEF("PathIsRelativeW", [](const u16* p) -> int { return !(p[0] == '\\' || p[0] == '/' || (p[0] && p[1] == ':')); });
  DEF("PathAddBackslashW", [](u16* p) -> u16* { size_t n = 0; while (p[n]) n++; if (n && p[n - 1] != '\\' && p[n - 1] != '/') { p[n] = '\\'; p[n + 1] = 0; n++; } return p + n; });
  DEF("PathRemoveBackslashW", [](u16* p) -> u16* { size_t n = 0; while (p[n]) n++; if (n > 1 && (p[n - 1] == '\\' || p[n - 1] == '/')) p[--n] = 0; return p + n; });
  // ---- known folders: everything the game writes ends up under the save directory
  DEF("SHGetFolderPathW", [](u64, int, u64, u32, u16* d) -> int32_t { putW(d, "C:\\Users\\player\\AppData\\Roaming"); return 0; });
  DEF("SHGetKnownFolderPath", [](const u8*, u32, u64, u16** out) -> int32_t { *out = newW("C:\\Users\\player\\AppData\\Roaming"); return 0; });
  DEF("CoTaskMemFree", [](void* p) { gfree(p); });
  // ---- interlocked singly linked list: a lock instead of cmpxchg16b is plenty here
  DEF("InitializeSListHead", [](u64* h) { h[0] = h[1] = 0; });
  DEF("InterlockedPushEntrySList", [](u64* h, u64* e) -> u64 { std::lock_guard<std::mutex> l(g_sl); u64 old = h[0]; e[0] = old; h[0] = (u64)e; h[1]++; return old; });
  DEF("InterlockedPopEntrySList", [](u64* h) -> u64 { std::lock_guard<std::mutex> l(g_sl); u64 e = h[0]; if (e) { h[0] = *(u64*)e; h[1]--; } return e; });
  DEF("InterlockedFlushSList", [](u64* h) -> u64 { std::lock_guard<std::mutex> l(g_sl); u64 e = h[0]; h[0] = 0; h[1] = 0; return e; });
  DEF("QueryDepthSList", [](u64* h) -> u16 { return (u16)h[1]; });
  // ---- winsock (just enough to start; real sockets come later)
  DEF("#115", [](u16 v, u8* d) -> int { memset(d, 0, 408); *(u16*)d = v; *(u16*)(d + 2) = 0x202; return 0; });  // WSAStartup
  DEF("WSAStartup", [](u16 v, u8* d) -> int { memset(d, 0, 408); *(u16*)d = v; *(u16*)(d + 2) = 0x202; return 0; });
  DEF("#116", []() -> int { return 0; });
  DEF("WSACleanup", []() -> int { return 0; });
  DEF("#111", []() -> int { return 0; });
  DEF("WSAGetLastError", []() -> int { return 0; });
  DEF("#112", [](int) {});
  DEF("WSASetLastError", [](int) {});
}
