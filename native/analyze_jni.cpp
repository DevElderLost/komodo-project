// Milestone 0: translate the PC game on the phone and report what is missing. Nothing is started yet.
#include "../recomp/recomp.h"
#include <android/log.h>
#include <jni.h>
#include <malloc.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>
namespace fs = std::filesystem;
#pragma GCC diagnostic ignored "-Wformat-security"

static std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static long rssKb(const char* key) {  // VmRSS / VmHWM from /proc/self/status
  FILE* f = fopen("/proc/self/status", "r");
  char b[256]; long v = 0;
  while (f && fgets(b, sizeof b, f)) if (!strncmp(b, key, strlen(key))) { v = atol(b + strlen(key) + 1); break; }
  if (f) fclose(f);
  return v;
}

// Modules in load order. The first one is the program; the others are libraries it loads.
// ffmpeg (avcodec, avformat, avfilter ...) is left out on purpose: it is 60 MB of code and should become MediaCodec.
static const char* kWanted[] = {"DurangoV2.exe", "UnityPlayer.dll", "mono.dll", "d3d11.dll", "dxgi.dll", "AkSoundEngine.dll", "Dwarf.dll", "DwarfUnityPlugin.dll", "EasyMovieTexture.dll", "snappy.dll"};

static std::string run(const std::string& dir, const std::string& outDir, bool useCache) {
  std::string rep;
  char b[512];
  auto line = [&](const char* f, auto... a) { snprintf(b, sizeof b, f, a...); rep += b; rep += '\n'; };
  std::map<std::string, std::string> found;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    std::string n = lower(it->path().filename().string());
    for (const char* w : kWanted) if (n == lower(w) && !found.count(n)) found[n] = it->path().string();
  }
  std::vector<std::string> paths;
  for (const char* w : kWanted) {
    auto f = found.find(lower(w));
    if (f == found.end()) { line("missing: %s%s", w, (!strcmp(w, "d3d11.dll") || !strcmp(w, "dxgi.dll")) ? "  (DXVK x64, copy it next to the game)" : ""); continue; }
    line("found:   %s (%ju KB)", f->second.c_str(), (uintmax_t)(fs::file_size(f->second, ec) / 1024));
    paths.push_back(f->second);
  }
  if (found.find("durangov2.exe") == found.end() || found.find("unityplayer.dll") == found.end()) { line("\nDurangoV2.exe and UnityPlayer.dll are needed. Check the folder."); return rep; }
  auto t0 = std::chrono::steady_clock::now();
  long before = rssKb("VmRSS");
  Recomp* r = new Recomp;
  std::string err;
  if (!r->load(paths, err)) { line("\nload failed: %s", err.c_str()); delete r; return rep; }
  auto t1 = std::chrono::steady_clock::now();
  std::string cachePath = outDir + "/translation.cache";
  bool hit = useCache && !outDir.empty() && r->loadCache(cachePath);
  line(hit ? "cache: hit" : useCache ? "cache: miss (%s)" : "cache: not used (button pressed)", r->cacheWhy.c_str());
  if (!hit) {
    r->translate();
    if (!outDir.empty()) line("cache %s (%s)", r->saveCache(cachePath) ? "saved" : "NOT saved", cachePath.c_str());
  }
  auto t2 = std::chrono::steady_clock::now();
  long peak = rssKb("VmHWM"), now = rssKb("VmRSS");
#ifdef M_PURGE
  mallopt(M_PURGE, 0);  // give freed memory back, so the number below is what the translation really keeps
#endif
  long purged = rssKb("VmRSS");
  auto sec = [](auto a, auto b) { return std::chrono::duration<double>(b - a).count(); };
  line("\nload %.1f s, %s %.1f s", sec(t0, t1), hit ? "cache read" : "translate", sec(t1, t2));
  line("memory: %ld MB before, %ld MB peak, %ld MB after, %ld MB after purge", before / 1024, peak / 1024, now / 1024, purged / 1024);
  auto& s = r->st;
  line("instructions %zu, ARM64 code %zu MB", s.insns, r->code.size() * 4 / 1048576);
  line("jump tables %zu (%zu targets), flag conflicts %zu", s.tables, s.tableTargets, s.kindConflicts);
  line("untranslated %zu (%.2f%%)", s.unhandled, s.insns ? 100.0 * s.unhandled / s.insns : 0.0);
  std::vector<std::pair<int, std::string>> miss;
  for (auto& m : s.missing) miss.push_back({m.second, m.first});
  std::sort(miss.rbegin(), miss.rend());
  rep += "\ntop missing instructions:\n";
  for (size_t i = 0; i < miss.size() && i < 30; i++) line("  %-32s %d", miss[i].second.c_str(), miss[i].first);
  std::map<std::string, int> per;
  for (auto& i : r->imports) per[i.dll]++;
  line("\nimports to implement: %zu", r->imports.size());
  for (auto& d : per) line("  %-40s %d", d.first.c_str(), d.second);
  if (!outDir.empty()) {
    std::string p = dir + "/imports.txt";  // in the game folder, where a file manager can reach it
    FILE* f = fopen(p.c_str(), "w");
    if (!f) { p = outDir + "/imports.txt"; f = fopen(p.c_str(), "w"); }
    if (f) { for (auto& i : r->imports) fprintf(f, "%s!%s\n", i.dll.c_str(), i.name.c_str()); fclose(f); line("\nimport list: %s", p.c_str()); }
  }
  delete r;
  return rep;
}

extern "C" JNIEXPORT jstring JNICALL Java_com_elder_durango_Analyzer_run(JNIEnv* e, jclass, jstring dir, jstring out, jboolean useCache) {
  const char* d = e->GetStringUTFChars(dir, nullptr);
  const char* o = e->GetStringUTFChars(out, nullptr);
  std::string r = run(d, o, useCache);
  e->ReleaseStringUTFChars(dir, d);
  e->ReleaseStringUTFChars(out, o);
  __android_log_print(ANDROID_LOG_INFO, "durango", "%s", r.c_str());
  return e->NewStringUTF(r.c_str());
}
