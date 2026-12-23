// Vulkan for DXVK: "vulkan-1.dll" is the phone's own libvulkan.so. Every vk function that DXVK asks for gets a thunk (names in dynamic_imports.txt);
// the thunk calls the host function with the first twelve arguments. The Win32 parts become their Android counterparts.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/resource.h>
#include "rt.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

void* host_vulkan_proc(const char* name, u64 instance);  // host: the function from libvulkan.so, or null
u64 host_wait_window();                                  // host: ANativeWindow*, waits while there is none; 0 without a screen
u32 host_window_generation();                            // host: changes with every new window

static u64 g_instance, g_device;
static thread_local const char* t_vkCall;  // the Vulkan function this thread is in, for crash reports
const char* rt_vulkan_call() { return t_vkCall; }
static std::atomic<int> g_presents{0};
int rt_vulkan_frames() { return g_presents.load(); }
static std::mutex g_fnMutex;
static std::unordered_map<std::string, void*> g_fnCache;
typedef u64 (*Fn12)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64);
static const int32_t VK_ERROR_INIT = -3;
static const int32_t VK_SURFACE_LOST = -1000000000;
static std::atomic<u32> g_surfaceGen;  // the window that the newest VkSurfaceKHR was made from

// The surface belongs to a window that Android has destroyed: SURFACE_LOST makes DXVK build a new surface and swap chain.
static bool surfaceStale() { host_wait_window(); return host_window_generation() != g_surfaceGen.load(); }
// DXVK throws a C++ exception when it cannot rebuild a swap chain, and this runtime cannot unwind one, so say why first.
static void logFailure(const char* name, int32_t r) {
  static std::atomic<int> n{0};
  if (r < 0 && n++ < 40) rlog("vulkan: %s failed with %d", name, r);
}

// Device functions come from vkGetDeviceProcAddr: the pointer that Android's loader hands out through the instance can end in a
// call to address 0 for extension functions. A missing EXT / KHR name falls back to the core name (same arguments).
static void* lookup(const std::string& name) {
  typedef void* (*Gdpa)(u64, const char*);
  Gdpa gdpa = g_device ? (Gdpa)host_vulkan_proc("vkGetDeviceProcAddr", g_instance) : nullptr;
  void* f = gdpa ? gdpa(g_device, name.c_str()) : nullptr;
  return f ? f : host_vulkan_proc(name.c_str(), g_instance);
}
static void* hostFn(const char* name) {
  std::lock_guard<std::mutex> l(g_fnMutex);
  auto it = g_fnCache.find(name);
  if (it != g_fnCache.end() && (it->second || !g_instance)) return it->second;
  std::string n = name;
  void* f = lookup(n);
  if (!f && n.size() > 3 && (!n.compare(n.size() - 3, 3, "EXT") || !n.compare(n.size() - 3, 3, "KHR"))) f = lookup(n.substr(0, n.size() - 3));
  if (!f && g_instance) rlog("vulkan: the phone has no %s", name);
  g_fnCache[n] = f;
  return f;
}
static void forward(Ctx* c, const char* name) {
  void* f = hostFn(name);
  if (!f) { c->gpr[0] = (u32)VK_ERROR_INIT; return; }
  u64 a[12];
  for (int i = 0; i < 12; i++) a[i] = getArg<u64>(c, i);
  t_vkCall = name;
  c->gpr[0] = ((Fn12)f)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
  t_vkCall = nullptr;
}
// ---- stall report: a frame that takes too long is logged with what was compiled during it
void dbt_stats(u64& blocks, u64& ns, u64& hits);  // rt_dbt.cpp
static std::atomic<u64> g_shaders{0}, g_pipes{0}, g_pipeNs{0};
static u64 nowNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
// What the whole process did since the last frame, to tell apart why a frame was slow: computing (CPU time), waiting for
// pages that were swapped out or read from a file (major faults), reading files, or plain waiting (none of these).
struct Usage { u64 cpuMs, faults, readKB, freeMB; };
static u64 fieldOf(const char* file, const char* name) {
  u64 v = 0;
  if (FILE* f = fopen(file, "r")) {
    char line[128]; size_t n = strlen(name);
    while (fgets(line, sizeof line, f)) if (!strncmp(line, name, n)) { v = strtoull(line + n, nullptr, 10); break; }
    fclose(f);
  }
  return v;
}
static Usage usageNow() {
  rusage r = {};
  getrusage(RUSAGE_SELF, &r);
  return {(u64)(r.ru_utime.tv_sec + r.ru_stime.tv_sec) * 1000 + (u64)(r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1000, (u64)r.ru_majflt,
          fieldOf("/proc/self/io", "read_bytes:") >> 10, fieldOf("/proc/meminfo", "MemAvailable:") >> 10};
}

static void frameDone() {
  static std::mutex m;
  static u64 last, blocks, jitNs, hits, shaders, pipes, pipeNs;
  std::lock_guard<std::mutex> l(m);
  u64 now = nowNs(), b, j, h, s = g_shaders.load(), p = g_pipes.load(), pn = g_pipeNs.load();
  dbt_stats(b, j, h);
  // /proc is read twice a second and after a slow frame only, not on every frame
  static Usage used; static u64 usedAt;
  if (last && now - last > 150000000ull) {
    Usage u = usageNow();
    rlog("stall use: in the last %llu ms: cpu %llu ms, major faults %llu, disk read %llu KB, free memory %llu MB", (unsigned long long)((now - usedAt) / 1000000),
         (unsigned long long)(u.cpuMs - used.cpuMs), (unsigned long long)(u.faults - used.faults), (unsigned long long)(u.readKB - used.readKB), (unsigned long long)u.freeMB);
    used = u; usedAt = now;
  } else if (now - usedAt > 500000000ull) { used = usageNow(); usedAt = now; }
  if (g_presents.load() % 1800 == 0) rlog("mono cache: %llu blocks from disk, %llu newly translated (frame %d)", (unsigned long long)h, (unsigned long long)b, g_presents.load());
  if (last && now - last > 150000000ull)
    rlog("stall: frame %d took %llu ms | new code translation: %llu blocks, %llu ms | from mono cache: %llu | shader modules: %llu | pipelines: %llu, %llu ms (all threads)",
         g_presents.load(), (unsigned long long)((now - last) / 1000000), (unsigned long long)(b - blocks), (unsigned long long)((j - jitNs) / 1000000), (unsigned long long)(h - hits),
         (unsigned long long)(s - shaders), (unsigned long long)(p - pipes), (unsigned long long)((pn - pipeNs) / 1000000));
  last = now; blocks = b; jitNs = j; hits = h; shaders = s; pipes = p; pipeNs = pn;
}

static u64 thunkOf(const char* name) {
  static std::unordered_map<std::string, u32> dyn;
  static std::mutex m;
  std::lock_guard<std::mutex> l(m);
  if (dyn.empty()) for (auto& i : rt_recomp().imports) if (i.dll == "dynamic") dyn[i.name] = i.thunkRva;
  auto it = dyn.find(name);
  return it == dyn.end() ? 0 : Recomp::BASE + it->second;
}

// Diagnostics: which features DXVK is offered. "Requested feature level not supported" does not name the missing one.
static void logMissingFeatures(const u32* f) {
  static const char* const kNames[55] = {"robustBufferAccess", "fullDrawIndexUint32", "imageCubeArray", "independentBlend", "geometryShader", "tessellationShader", "sampleRateShading", "dualSrcBlend", "logicOp", "multiDrawIndirect", "drawIndirectFirstInstance", "depthClamp", "depthBiasClamp", "fillModeNonSolid", "depthBounds", "wideLines", "largePoints", "alphaToOne", "multiViewport", "samplerAnisotropy", "textureCompressionETC2", "textureCompressionASTC_LDR", "textureCompressionBC", "occlusionQueryPrecise", "pipelineStatisticsQuery", "vertexPipelineStoresAndAtomics", "fragmentStoresAndAtomics", "shaderTessellationAndGeometryPointSize", "shaderImageGatherExtended", "shaderStorageImageExtendedFormats", "shaderStorageImageMultisample", "shaderStorageImageReadWithoutFormat", "shaderStorageImageWriteWithoutFormat", "shaderUniformBufferArrayDynamicIndexing", "shaderSampledImageArrayDynamicIndexing", "shaderStorageBufferArrayDynamicIndexing", "shaderStorageImageArrayDynamicIndexing", "shaderClipDistance", "shaderCullDistance", "shaderFloat64", "shaderInt64", "shaderInt16", "shaderResourceResidency", "shaderResourceMinLod", "sparseBinding", "sparseResidencyBuffer", "sparseResidencyImage2D", "sparseResidencyImage3D", "sparseResidency2Samples", "sparseResidency4Samples", "sparseResidency8Samples", "sparseResidency16Samples", "sparseResidencyAliased", "variableMultisampleRate", "inheritedQueries"};
  static bool done;
  if (done) return;
  done = true;
  for (int i = 0; i < 55; i++) if (!f[i]) rlog("vulkan: feature not offered: %s", kNames[i]);
}
static void logExtensionFeatures(const u8* features2) {
  static const struct { u32 sType; int count; const char* name; } kExt[] = {
    {1000028000u, 2, "transformFeedback, geometryStreams"}, {1000102000u, 1, "depthClipEnable"},
    {1000286000u, 3, "robustBufferAccess2, robustImageAccess2, nullDescriptor"}, {1000261000u, 1, "hostQueryReset"},
    {1000190002u, 2, "instanceRateDivisor, instanceRateZeroDivisor"}, {1000276000u, 1, "demoteToHelperInvocation"}};
  static bool done;
  if (done) return;
  done = true;
  for (const u8* p = *(const u8* const*)(features2 + 8); p; p = *(const u8* const*)(p + 8))
    for (auto& e : kExt) if (*(const u32*)p == e.sType) {
      std::string v;
      for (int i = 0; i < e.count; i++) v += ((const u32*)(p + 16))[i] ? " 1" : " 0";
      rlog("vulkan: {%s} =%s", e.name, v.c_str());
    }
}

// DXVK refuses every feature level without multiViewport and geometryStreams; Turnip on Adreno 610 has neither. DXVK is told that
// they exist and they are taken out again before the driver sees them. A game that draws to several viewports at once or uses
// stream output to another stream than 0 will not be right.
static bool g_fakeViewport, g_fakeStreams;
static void offerViewport(u32* f) {
  if (!f[18]) { if (!g_fakeViewport) rlog("vulkan: multiViewport is faked for DXVK"); g_fakeViewport = true; f[18] = 1; }
}
static u8* findStruct(const void* head, u32 sType) {
  for (u8* p = *(u8**)((const u8*)head + 8); p; p = *(u8**)(p + 8)) if (*(u32*)p == sType) return p;
  return nullptr;
}
static void offerStreams(u8* features2) {
  u8* x = findStruct(features2, 1000028000u);  // transform feedback: transformFeedback, geometryStreams
  if (x && ((u32*)(x + 16))[0] && !((u32*)(x + 16))[1]) { if (!g_fakeStreams) rlog("vulkan: geometryStreams is faked for DXVK"); g_fakeStreams = true; ((u32*)(x + 16))[1] = 1; }
}

void reg_vulkan() {
  // every name DXVK uses: forwarded as it is, the special ones below replace their entry
  extern const char* const kVulkanNames[];
  for (const char* const* n = kVulkanNames; *n; n++) { std::string name = *n; raw(*n, [name](Ctx* c) { forward(c, name.c_str()); }); }

  for (const char* name : {"vkCreateGraphicsPipelines", "vkCreateComputePipelines"})
    raw(name, [name](Ctx* c) {
      u32 n = (u32)getArg<u64>(c, 2);
      u64 t0 = nowNs();
      forward(c, name);
      g_pipeNs += nowNs() - t0;
      g_pipes += n;
    });
  raw("vkCreateShaderModule", [](Ctx* c) { forward(c, "vkCreateShaderModule"); g_shaders++; });
  raw("vkGetInstanceProcAddr", [](Ctx* c) {
    const char* n = getArg<const char*>(c, 1);
    u64 t = n ? thunkOf(n) : 0;
    if (!t && n) rlog("vulkan: DXVK asked for %s, which has no thunk", n);
    c->gpr[0] = t;
  });
  raw("vkGetDeviceProcAddr", [](Ctx* c) {
    const char* n = getArg<const char*>(c, 1);
    u64 t = n ? thunkOf(n) : 0;
    if (!t && n) rlog("vulkan: DXVK asked for %s, which has no thunk", n);
    c->gpr[0] = t;
  });
  raw("vkGetPhysicalDeviceFeatures", [](Ctx* c) {
    void* f = hostFn("vkGetPhysicalDeviceFeatures");
    if (!f) return;
    u32* out = getArg<u32*>(c, 1);
    ((void (*)(u64, u32*))f)(getArg<u64>(c, 0), out);
    logMissingFeatures(out);
    offerViewport(out);
  });
  for (const char* name : {"vkGetPhysicalDeviceFeatures2", "vkGetPhysicalDeviceFeatures2KHR"})
    raw(name, [name](Ctx* c) {
      void* f = hostFn(name);
      if (!f) return;
      u8* out = getArg<u8*>(c, 1);
      ((void (*)(u64, u8*))f)(getArg<u64>(c, 0), out);
      logMissingFeatures((const u32*)(out + 16));
      logExtensionFeatures(out);
      offerViewport((u32*)(out + 16));
      offerStreams(out);
    });
  raw("vkEnumerateDeviceExtensionProperties", [](Ctx* c) {
    void* f = hostFn("vkEnumerateDeviceExtensionProperties");
    if (!f) { c->gpr[0] = (u32)VK_ERROR_INIT; return; }
    u32* count = getArg<u32*>(c, 2); const char* props = getArg<const char*>(c, 3);
    int32_t r = (int32_t)((u64(*)(u64, u64, u64, u64))f)(getArg<u64>(c, 0), getArg<u64>(c, 1), (u64)count, (u64)props);
    static bool done;
    if (props && !done) { done = true; for (u32 i = 0; i < *count; i++) rlog("vulkan: device extension %s", props + 260 * i); }
    c->gpr[0] = (u32)r;
  });
  raw("vkCreateDevice", [](Ctx* c) {
    void* f = hostFn("vkCreateDevice");
    if (!f) { c->gpr[0] = (u32)VK_ERROR_INIT; return; }
    u8* ci = getArg<u8*>(c, 1);
    std::vector<u32*> off;  // switched off for the call, then put back: the structures belong to DXVK
    auto drop = [&](u32* v) { if (*v) { *v = 0; off.push_back(v); } };
    if (g_fakeViewport) {
      if (u32* core = *(u32**)(ci + 64)) drop(core + 18);
      if (u8* f2 = findStruct(ci, 1000059000u)) drop((u32*)(f2 + 16) + 18);
    }
    if (g_fakeStreams) if (u8* x = findStruct(ci, 1000028000u)) drop((u32*)(x + 16) + 1);
    int32_t r = (int32_t)((u64(*)(u64, u64, u64, u64))f)(getArg<u64>(c, 0), (u64)ci, getArg<u64>(c, 2), getArg<u64>(c, 3));
    for (u32* v : off) *v = 1;
    rlog("vulkan: vkCreateDevice returned %d", r);
    if (r == 0) {
      std::lock_guard<std::mutex> l(g_fnMutex);
      g_device = *getArg<u64*>(c, 3);
      g_fnCache.clear();
    }
    c->gpr[0] = (u32)r;
  });
  // DXVK 2.x writes its whole log through this Wine function when GetProcAddress finds it
  raw("__wine_dbg_output", [](Ctx* c) {
    const char* t = getArg<const char*>(c, 0);
    std::string line = t ? t : "";
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    rlog("[dxvk] %s", line.c_str());
    c->gpr[0] = (u32)(t ? strlen(t) : 0);
  });
  // the instance: DXVK asks for the Win32 surface extension, the phone has the Android one
  raw("vkCreateInstance", [](Ctx* c) {
    u8* ci = getArg<u8*>(c, 0);
    u32 n = *(u32*)(ci + 48);
    const char** names = *(const char***)(ci + 56);
    std::vector<const char*> v(names, names + n);
    for (auto& s : v) if (!strcmp(s, "VK_KHR_win32_surface")) s = "VK_KHR_android_surface";
    u8 copy[64]; memcpy(copy, ci, 64);
    *(const char***)(copy + 56) = v.data();
    void* f = hostFn("vkCreateInstance");
    if (!f) { c->gpr[0] = (u32)VK_ERROR_INIT; return; }
    int32_t r = (int32_t)((u64(*)(u64, u64, u64))f)((u64)copy, getArg<u64>(c, 1), getArg<u64>(c, 2));
    if (r == 0) { g_instance = *getArg<u64*>(c, 2); rlog("vulkan: instance created"); }
    else rlog("vulkan: vkCreateInstance failed with %d", r);
    c->gpr[0] = (u32)r;
  });
  raw("vkEnumerateInstanceExtensionProperties", [](Ctx* c) {
    void* f = hostFn("vkEnumerateInstanceExtensionProperties");
    if (!f) { c->gpr[0] = (u32)VK_ERROR_INIT; return; }
    u32* count = getArg<u32*>(c, 1); u8* props = getArg<u8*>(c, 2);
    int32_t r = (int32_t)((u64(*)(u64, u64, u64))f)(getArg<u64>(c, 0), (u64)count, (u64)props);
    if (props) for (u32 i = 0; i < *count; i++) if (!strcmp((char*)props + 260 * i, "VK_KHR_android_surface")) strcpy((char*)props + 260 * i, "VK_KHR_win32_surface");
    c->gpr[0] = (u32)r;
  });
  raw("vkCreateWin32SurfaceKHR", [](Ctx* c) {
    void* f = hostFn("vkCreateAndroidSurfaceKHR");
    u64 win = host_wait_window();
    u32 gen = host_window_generation();
    if (!f || !win) { rlog("vulkan: no surface (function %p, window %llx)", f, (unsigned long long)win); c->gpr[0] = (u32)VK_ERROR_INIT; return; }
    struct { u32 sType; u32 pad; u64 pNext; u32 flags; u32 pad2; u64 window; } ci = {1000008000u, 0, 0, 0, 0, win};  // VkAndroidSurfaceCreateInfoKHR
    int32_t r = (int32_t)((u64(*)(u64, u64, u64, u64))f)(getArg<u64>(c, 0), (u64)&ci, getArg<u64>(c, 2), getArg<u64>(c, 3));
    if (r == 0) g_surfaceGen = gen;
    logFailure("vkCreateAndroidSurfaceKHR", r);
    c->gpr[0] = (u32)r;
  });
  // Android answers SUBOPTIMAL (1000001003) for as long as the screen is rotated against the panel. DXVK rebuilds the whole
  // swap chain every time it sees that, so it is told that all is well. Real errors (out of date) pass through.
  for (const char* name : {"vkAcquireNextImageKHR", "vkAcquireNextImage2KHR", "vkQueuePresentKHR"})
    raw(name, [name](Ctx* c) {
      const u8* info = getArg<const u8*>(c, 1);
      // only acquire is answered here: a present must reach the driver, or its semaphores are never waited on
      if (strcmp(name, "vkQueuePresentKHR") && surfaceStale()) { c->gpr[0] = (u32)VK_SURFACE_LOST; return; }
      forward(c, name);
      logFailure(name, (int32_t)c->gpr[0]);
      if (!strcmp(name, "vkQueuePresentKHR") && (int32_t)c->gpr[0] >= 0) {
        if (++g_presents == 1) rlog("first frame");
        frameDone();
      }
      if ((int32_t)c->gpr[0] == 1000001003) c->gpr[0] = 0;
      if (!strcmp(name, "vkQueuePresentKHR") && info) {
        int32_t* each = *(int32_t* const*)(info + 56);
        u32 n = *(const u32*)(info + 32);
        if (each) for (u32 i = 0; i < n; i++) if (each[i] == 1000001003) each[i] = 0;
      }
    });
  for (const char* name : {"vkGetPhysicalDeviceSurfaceCapabilitiesKHR", "vkGetPhysicalDeviceSurfaceCapabilities2KHR"})
    raw(name, [name](Ctx* c) {
      if (surfaceStale()) { c->gpr[0] = (u32)VK_SURFACE_LOST; return; }
      forward(c, name);
      logFailure(name, (int32_t)c->gpr[0]);
    });
  raw("vkCreateSwapchainKHR", [](Ctx* c) {
    host_wait_window();
    forward(c, "vkCreateSwapchainKHR");
    logFailure("vkCreateSwapchainKHR", (int32_t)c->gpr[0]);
  });
  raw("vkGetPhysicalDeviceWin32PresentationSupportKHR", [](Ctx* c) { c->gpr[0] = 1; });
  // floating point arguments arrive in XMM registers on Windows
  raw("vkCmdSetLineWidth", [](Ctx* c) { if (void* f = hostFn("vkCmdSetLineWidth")) ((void (*)(u64, float))f)(getArg<u64>(c, 0), getArg<float>(c, 1)); });
  raw("vkCmdSetDepthBias", [](Ctx* c) { if (void* f = hostFn("vkCmdSetDepthBias")) ((void (*)(u64, float, float, float))f)(getArg<u64>(c, 0), getArg<float>(c, 1), getArg<float>(c, 2), getArg<float>(c, 3)); });
  raw("vkCmdSetDepthBounds", [](Ctx* c) { if (void* f = hostFn("vkCmdSetDepthBounds")) ((void (*)(u64, float, float))f)(getArg<u64>(c, 0), getArg<float>(c, 1), getArg<float>(c, 2)); });
}
