// Finding the PC game's modules inside a folder. The order is the load order (the first one is the program); it is the order that works in tools/dev.sh.
#pragma once
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

inline std::vector<std::string> findGameModules(const std::string& dir, std::string& report, bool gles = false) {
  static const char* kOrder[] = {"DurangoV2.exe", "UnityPlayer.dll", "mono.dll", "MonoPosixHelper.dll", "AkSoundEngine.dll", "Dwarf.dll", "DwarfUnityPlugin.dll", "EasyMovieTexture.dll", "snappy.dll", "d3d11.dll", "dxgi.dll"};
  auto low = [](std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; };
  std::map<std::string, std::string> found;
  std::error_code ec;
  namespace fs = std::filesystem;
  for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    std::string n = low(it->path().filename().string());
    for (const char* w : kOrder) if (n == low(w) && !found.count(n)) found[n] = it->path().string();
  }
  std::vector<std::string> out;
  for (const char* w : kOrder) {
    if (gles && (std::string(w) == "d3d11.dll" || std::string(w) == "dxgi.dll")) continue;  // DXVK is left out
    auto f = found.find(low(w));
    if (f == found.end()) { report += std::string("missing: ") + w + "\n"; continue; }
    report += "found:   " + f->second + "\n";
    out.push_back(f->second);
  }
  return out;
}
