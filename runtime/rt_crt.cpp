// The C runtime functions (msvcrt) that DXVK and friends import. Pointers are host pointers: guest memory is host memory.
#include "rt.h"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <ctime>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>

static bool stdOut(FILE* f, const void* p, size_t n);
// ---- FILE: the guest sees a 48 byte block (msvcrt's size), we map it to a host FILE
static std::mutex g_fm;
static std::unordered_map<u64, FILE*> g_files;
static u8* g_iob;
static FILE* hf(u64 p) { std::lock_guard<std::mutex> l(g_fm); auto it = g_files.find(p); return it == g_files.end() ? nullptr : it->second; }
static u64 newFile(FILE* f) {
  u8* b = (u8*)galloc(48); memset(b, 0, 48);
  std::lock_guard<std::mutex> l(g_fm); g_files[(u64)b] = f; return (u64)b;
}
static u8* iob() {
  std::lock_guard<std::mutex> l(g_fm);
  if (!g_iob) { g_iob = (u8*)galloc(48 * 3); memset(g_iob, 0, 48 * 3); g_files[(u64)g_iob] = stdin; g_files[(u64)g_iob + 48] = stdout; g_files[(u64)g_iob + 96] = stderr; }
  return g_iob;
}

// ---- printf: the arguments come from a getter, so that printf (registers), and vprintf (va_list) share one formatter
typedef std::function<u64(int)> ArgFn;
static std::string wnarrow(const u16* w) { std::string s; for (; w && *w; w++) s += *w < 128 ? (char)*w : '?'; return s; }
static std::string vfmt(const char* f, ArgFn arg, int ai) {
  std::string out;
  for (; *f; f++) {
    if (*f != '%') { out += *f; continue; }
    f++;
    if (*f == '%') { out += '%'; continue; }
    std::string spec = "%";
    while (strchr("-+ #0", *f) && *f) spec += *f++;
    if (*f == '*') { spec += std::to_string((int)arg(ai++)); f++; } else while (isdigit((u8)*f)) spec += *f++;
    if (*f == '.') { spec += *f++; if (*f == '*') { spec += std::to_string((int)arg(ai++)); f++; } else while (isdigit((u8)*f)) spec += *f++; }
    int sz = 4;  // bytes of an integer argument; 'l' is 32 bit on Windows
    bool wide = false;
    for (;; f++) {
      if (*f == 'l' && f[1] == 'l') { sz = 8; f++; }
      else if (*f == 'l') { wide = true; }
      else if (*f == 'h') { }
      else if (*f == 'z' || *f == 'j' || *f == 't') sz = 8;
      else if (*f == 'I' && f[1] == '6' && f[2] == '4') { sz = 8; f += 2; }
      else if (*f == 'I' && f[1] == '3' && f[2] == '2') { f += 2; }
      else if (*f == 'w') wide = true;
      else break;
    }
    char b[512]; int n = 0;
    switch (*f) {
      case 'd': case 'i': { u64 v = arg(ai++); spec += "lld"; long long x = sz == 8 ? (long long)v : (long long)(int32_t)v; n = snprintf(b, sizeof b, spec.c_str(), x); break; }
      case 'u': case 'x': case 'X': case 'o': { u64 v = arg(ai++); spec += "ll"; spec += *f; unsigned long long x = sz == 8 ? v : (u32)v; n = snprintf(b, sizeof b, spec.c_str(), x); break; }
      case 'c': { int ch = (int)arg(ai++); spec += 'c'; n = snprintf(b, sizeof b, spec.c_str(), wide ? (ch < 128 ? ch : '?') : ch); break; }
      case 'p': { u64 v = arg(ai++); n = snprintf(b, sizeof b, "%016llX", (unsigned long long)v); break; }
      case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': { u64 v = arg(ai++); double d; memcpy(&d, &v, 8); spec += *f; n = snprintf(b, sizeof b, spec.c_str(), d); break; }
      case 's': case 'S': {
        u64 v = arg(ai++);
        bool w = (*f == 'S') != wide;  // %s is narrow, %ls and %S are wide
        std::string s = !v ? "(null)" : w ? wnarrow((const u16*)v) : std::string((const char*)v);
        spec += 's'; std::string t(s.size() + 600, 0); n = snprintf(t.data(), t.size(), spec.c_str(), s.c_str()); out.append(t.data(), n > 0 ? n : 0); n = -1; break;
      }
      case 'n': arg(ai++); n = -1; break;
      default: out += spec; out += *f; n = -1; if (!*f) return out; break;
    }
    if (n > 0) out.append(b, std::min(n, 511));
  }
  return out;
}
#define REGARGS(c, first) ArgFn([c](int i) -> u64 { return getArg<u64>(c, first + i); })
static ArgFn vaArgs(u64 va) { return [va](int i) -> u64 { return ((u64*)va)[i]; }; }
static void shimPrintf(const char* n, int fmtIdx, int outKind) {
  // outKind: 0 stdout, 1 FILE* in arg 0, 2 buffer in arg 0 (unbounded), 3 buffer + size in args 0,1
  raw(n, [=](Ctx* c) {
    const char* f = getArg<const char*>(c, fmtIdx);
    std::string s = vfmt(f, [c, fmtIdx](int i) -> u64 { return getArg<u64>(c, fmtIdx + 1 + i); }, 0);
    if (outKind == 0) { rt_guest_out(1, s.data(), s.size()); }
    else if (outKind == 1) { FILE* o = hf(getArg<u64>(c, 0)); if (o && !stdOut(o, s.data(), s.size())) fwrite(s.data(), 1, s.size(), o); }
    else if (outKind == 2) { char* d = getArg<char*>(c, 0); memcpy(d, s.c_str(), s.size() + 1); }
    c->gpr[0] = (u32)s.size();
  });
}

static thread_local int t_errno;
static bool stdOut(FILE* f, const void* p, size_t n) { if (f == stdout || f == stderr) { rt_guest_out(f == stderr ? 2 : 1, (const char*)p, n); return true; } return false; }
static void atexitNop() {}

void reg_crt() {
  // ---- memory and strings
  DEF("malloc", [](size_t n) -> void* { return galloc(n); });
  DEF("calloc", [](size_t n, size_t m) -> void* { void* p = galloc(n * m); if (p) memset(p, 0, n * m); return p; });
  DEF("realloc", [](void* o, size_t n) -> void* { void* p = galloc(n); if (!p) return nullptr; if (o) { memcpy(p, o, std::min(gsize(o), n)); gfree(o); } return p; });
  DEF("free", [](void* p) { gfree(p); });
  DEF("_aligned_malloc", [](size_t n, size_t a) -> void* { return galloc(n, a); });
  DEF("_aligned_free", [](void* p) { gfree(p); });
  DEF("memcpy", [](void* d, const void* s, size_t n) -> void* { return memcpy(d, s, n); });
  DEF("memmove", [](void* d, const void* s, size_t n) -> void* { return memmove(d, s, n); });
  DEF("memset", [](void* d, int c, size_t n) -> void* { return memset(d, c, n); });
  DEF("memcmp", [](const void* a, const void* b, size_t n) -> int { return memcmp(a, b, n); });
  DEF("memchr", [](const void* a, int c, size_t n) -> void* { return (void*)memchr(a, c, n); });
  DEF("strlen", [](const char* s) -> size_t { return strlen(s); });
  DEF("strcmp", [](const char* a, const char* b) -> int { return strcmp(a, b); });
  DEF("strncmp", [](const char* a, const char* b, size_t n) -> int { return strncmp(a, b, n); });
  DEF("strcoll", [](const char* a, const char* b) -> int { return strcmp(a, b); });
  DEF("strchr", [](const char* s, int c) -> char* { return (char*)strchr(s, c); });
  DEF("strstr", [](const char* a, const char* b) -> char* { return (char*)strstr(a, b); });
  DEF("strxfrm", [](char* d, const char* s, size_t n) -> size_t { size_t l = strlen(s); if (n) { strncpy(d, s, n); } return l; });
  DEF("_strdup", [](const char* s) -> char* { char* p = (char*)galloc(strlen(s) + 1); strcpy(p, s); return p; });
  DEF("strtoul", [](const char* s, char** e, int b) -> u32 { return (u32)strtoul(s, e, b); });
  DEF("_ultoa", [](u32 v, char* b, int r) -> char* { if (r == 16) sprintf(b, "%x", v); else if (r == 8) sprintf(b, "%o", v); else sprintf(b, "%u", v); return b; });
  DEF("strerror", [](int e) -> const char* { return gstr(strerror(e)); });
  DEF("isspace", [](int c) -> int { return isspace(c); });
  DEF("wcslen", [](const u16* s) -> size_t { size_t n = 0; while (s[n]) n++; return n; });
  DEF("wcscmp", [](const u16* a, const u16* b) -> int { while (*a && *a == *b) { a++; b++; } return (int)*a - (int)*b; });
  DEF("wcscoll", [](const u16* a, const u16* b) -> int { while (*a && *a == *b) { a++; b++; } return (int)*a - (int)*b; });
  DEF("_wcsicmp", [](const u16* a, const u16* b) -> int { while (*a && towlower(*a) == towlower(*b)) { a++; b++; } return (int)towlower(*a) - (int)towlower(*b); });
  DEF("wcsxfrm", [](u16* d, const u16* s, size_t n) -> size_t { size_t l = 0; while (s[l]) l++; if (n) { size_t k = std::min(l, n - 1); memcpy(d, s, k * 2); d[k] = 0; } return l; });
  DEF("towlower", [](u32 c) -> u32 { return c < 0x10000 ? (u32)towlower(c) : c; });
  DEF("towupper", [](u32 c) -> u32 { return c < 0x10000 ? (u32)towupper(c) : c; });
  DEF("iswctype", [](u32 c, u32 t) -> int {
    int r = 0; wint_t w = c;
    if ((t & 0x100) && iswalpha(w)) r = 1; if ((t & 1) && iswupper(w)) r = 1; if ((t & 2) && iswlower(w)) r = 1; if ((t & 4) && iswdigit(w)) r = 1;
    if ((t & 8) && iswspace(w)) r = 1; if ((t & 0x10) && iswpunct(w)) r = 1; if ((t & 0x20) && iswcntrl(w)) r = 1; if ((t & 0x80) && iswxdigit(w)) r = 1;
    return r;
  });
  DEF("___lc_codepage_func", []() -> u32 { return 0; });
  DEF("___mb_cur_max_func", []() -> int { return 1; });
  DEF("setlocale", [](int, const char*) -> const char* { return gstr("C"); });
  DEF("localeconv", []() -> void* { static u8* p; if (!p) { p = (u8*)galloc(128); memset(p, 0, 128); *(const char**)p = gstr("."); for (int i = 1; i < 10; i++) ((const char**)p)[i] = gstr(""); } return p; });
  DEF("__setusermatherr", [](u64) {});
  DEF("getenv", [](const char* n) -> const char* { const char* v = getenv(n); return v ? gstr(v) : nullptr; });
  DEF("_errno", []() -> int* { return &t_errno; });
  DEF("signal", [](int, u64) -> u64 { return 0; });
  DEF("strftime", [](char* d, size_t n, const char* f, const int* t) -> size_t { struct tm x = {}; x.tm_sec = t[0]; x.tm_min = t[1]; x.tm_hour = t[2]; x.tm_mday = t[3]; x.tm_mon = t[4]; x.tm_year = t[5]; x.tm_wday = t[6]; x.tm_yday = t[7]; x.tm_isdst = t[8]; return strftime(d, n, f, &x); });
  DEF("wcsftime", [](u16* d, size_t n, const u16* f, const int*) -> size_t { if (n) d[0] = 0; return 0; });
  // ---- process
  DEF("exit", [](int c) { rt_exit(c); });
  DEF("abort", []() { fatal("abort() called by the game"); });
  DEF("_amsg_exit", [](int c) { fatal("_amsg_exit(%d)", c); });
  DEF("_assert", [](const char* m, const char* f, u32 l) { fatal("assertion failed: %s (%s:%u)", m, f, l); });
  DEF("_lock", [](int) {});
  DEF("_unlock", [](int) {});
  DEF("_initterm", [](u64* a, u64* b) { for (; a < b; a++) if (*a) guest_call(*a); });
  DEF("_initterm_e", [](u64* a, u64* b) -> int { for (; a < b; a++) if (*a) { int r = (int)guest_call(*a); if (r) return r; } return 0; });
  // ---- stdio
  DEF("__iob_func", []() -> void* { return iob(); });
  DEF("__acrt_iob_func", [](u32 i) -> void* { return iob() + 48 * i; });
  DEF("fopen", [](const char* p, const char* m) -> u64 { FILE* f = fopen(hostPath(p).c_str(), m); return f ? newFile(f) : 0; });
  DEF("_wfopen", [](const u16* p, const u16* m) -> u64 { FILE* f = fopen(hostPath(wnarrow(p).c_str()).c_str(), wnarrow(m).c_str()); return f ? newFile(f) : 0; });
  DEF("_fdopen", [](int fd, const char* m) -> u64 { FILE* f = fdopen(fd, m); return f ? newFile(f) : 0; });
  DEF("fclose", [](u64 p) -> int { FILE* f = hf(p); if (!f) return -1; if (f == stdin || f == stdout || f == stderr) return 0; { std::lock_guard<std::mutex> l(g_fm); g_files.erase(p); } gfree((void*)p); return fclose(f); });
  DEF("fflush", [](u64 p) -> int { return p ? (hf(p) ? fflush(hf(p)) : -1) : fflush(nullptr); });
  DEF("fread", [](void* b, size_t s, size_t n, u64 p) -> size_t { FILE* f = hf(p); return f ? fread(b, s, n, f) : 0; });
  DEF("fwrite", [](const void* b, size_t s, size_t n, u64 p) -> size_t { FILE* f = hf(p); if (f && stdOut(f, b, s * n)) return n; return f ? fwrite(b, s, n, f) : 0; });
  DEF("fputs", [](const char* s, u64 p) -> int { FILE* f = hf(p); if (f && stdOut(f, s, strlen(s))) return 1; return f ? fputs(s, f) : -1; });
  DEF("fputc", [](int c, u64 p) -> int { FILE* f = hf(p); char ch = (char)c; if (f && stdOut(f, &ch, 1)) return c & 255; return f ? fputc(c, f) : -1; });
  DEF("putc", [](int c, u64 p) -> int { FILE* f = hf(p); char ch = (char)c; if (f && stdOut(f, &ch, 1)) return c & 255; return f ? fputc(c, f) : -1; });
  DEF("getc", [](u64 p) -> int { FILE* f = hf(p); return f ? fgetc(f) : -1; });
  DEF("ungetc", [](int c, u64 p) -> int { FILE* f = hf(p); return f ? ungetc(c, f) : -1; });
  DEF("getwc", [](u64) -> u32 { return 0xFFFF; });
  DEF("putwc", [](u32, u64) -> u32 { return 0xFFFF; });
  DEF("ungetwc", [](u32, u64) -> u32 { return 0xFFFF; });
  DEF("ftell", [](u64 p) -> int { FILE* f = hf(p); return f ? (int)ftell(f) : -1; });
  DEF("fgetpos", [](u64 p, i64* pos) -> int { FILE* f = hf(p); if (!f) return -1; *pos = ftell(f); return 0; });
  DEF("fsetpos", [](u64 p, const i64* pos) -> int { FILE* f = hf(p); return f ? fseek(f, *pos, SEEK_SET) : -1; });
  DEF("setvbuf", [](u64, void*, int, size_t) -> int { return 0; });
  DEF("remove", [](const char* p) -> int { return remove(hostPath(p).c_str()); });
  DEF("_fileno", [](u64 p) -> int { FILE* f = hf(p); return f ? fileno(f) : -1; });
  DEF("_read", [](int fd, void* b, u32 n) -> int { return (int)read(fd, b, n); });
  DEF("_write", [](int fd, const void* b, u32 n) -> int { if (fd == 1 || fd == 2) { rt_guest_out(fd, (const char*)b, n); return (int)n; } return (int)write(fd, b, n); });
  DEF("_lseeki64", [](int fd, i64 o, int w) -> i64 { return lseek(fd, o, w); });
  DEF("_filelengthi64", [](int fd) -> i64 { struct stat s; return fstat(fd, &s) ? -1 : (i64)s.st_size; });
  DEF("_fstat64", [](int fd, u8* o) -> int {
    struct stat s; if (fstat(fd, &s)) return -1; memset(o, 0, 56);
    *(u16*)(o + 6) = S_ISCHR(s.st_mode) ? 0x2000 : 0x8000 | 0644; *(u16*)(o + 8) = 1; *(i64*)(o + 24) = s.st_size;
    *(i64*)(o + 32) = s.st_atime; *(i64*)(o + 40) = s.st_mtime; *(i64*)(o + 48) = s.st_ctime; return 0;
  });
  shimPrintf("printf", 0, 0);
  shimPrintf("wsprintfA", 1, 2);
  shimPrintf("sprintf", 1, 2);
  shimPrintf("fprintf", 1, 1);
  raw("vfprintf", [](Ctx* c) {
    FILE* o = hf(getArg<u64>(c, 0)); std::string s = vfmt(getArg<const char*>(c, 1), vaArgs(getArg<u64>(c, 2)), 0);
    if (o && !stdOut(o, s.data(), s.size())) fwrite(s.data(), 1, s.size(), o); c->gpr[0] = (u32)s.size();
  });
  // ---- threads started by the CRT
  DEF("_beginthreadex", [](u64 sec, u32 stack, u64 fn, u64 arg, u32 flags, u32* tid) -> u64 {
    auto it = shims().find("CreateThread"); Ctx tmp = {}; Thread* t = self(); (void)it; (void)tmp; (void)t;
    return 0;
  });
  DEF("_endthreadex", [](u32 code) { rt_exit_thread(code); });
}
