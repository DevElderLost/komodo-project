// Vulkan for DXVK: "vulkan-1.dll" is the phone's own libvulkan.so. Every vk function that DXVK asks for gets a thunk (names in dynamic_imports.txt);
// the thunk calls the host function with the first twelve arguments. The Win32 parts become their Android counterparts.
#include "rt.h"
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

void* host_vulkan_proc(const char* name, u64 instance);  // host: the function from libvulkan.so, or null
u64 host_native_window();                                // host: ANativeWindow*, or 0

static u64 g_instance;
typedef u64 (*Fn12)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64);
static const int32_t VK_ERROR_INIT = -3;

static void* hostFn(const char* name) {
  static std::mutex m;
  static std::unordered_map<std::string, void*> cache;
  std::lock_guard<std::mutex> l(m);
  auto it = cache.find(name);
  if (it != cache.end() && (it->second || !g_instance)) return it->second;
  void* f = host_vulkan_proc(name, g_instance);
  if (!f && cfg.trace) rlog("vulkan: the phone has no %s", name);
  cache[name] = f;
  return f;
}
static void forward(Ctx* c, const char* name) {
  void* f = hostFn(name);
  if (!f) { c->gpr[0] = (u32)VK_ERROR_INIT; return; }
  u64 a[12];
  for (int i = 0; i < 12; i++) a[i] = getArg<u64>(c, i);
  c->gpr[0] = ((Fn12)f)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
}
static u64 thunkOf(const char* name) {
  static std::unordered_map<std::string, u32> dyn;
  static std::mutex m;
  std::lock_guard<std::mutex> l(m);
  if (dyn.empty()) for (auto& i : rt_recomp().imports) if (i.dll == "dynamic") dyn[i.name] = i.thunkRva;
  auto it = dyn.find(name);
  return it == dyn.end() ? 0 : Recomp::BASE + it->second;
}

void reg_vulkan() {
  // every name DXVK uses: forwarded as it is, the special ones below replace their entry
  extern const char* const kVulkanNames[];
  for (const char* const* n = kVulkanNames; *n; n++) { std::string name = *n; raw(*n, [name](Ctx* c) { forward(c, name.c_str()); }); }

  raw("vkGetInstanceProcAddr", [](Ctx* c) {
    const char* n = getArg<const char*>(c, 1);
    u64 t = n ? thunkOf(n) : 0;
    if (!t && n) rlog("vulkan: DXVK asked for %s, which has no thunk", n);
    c->gpr[0] = t;
  });
  raw("vkGetDeviceProcAddr", [](Ctx* c) { const char* n = getArg<const char*>(c, 1); c->gpr[0] = n ? thunkOf(n) : 0; });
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
    u64 win = host_native_window();
    if (!f || !win) { rlog("vulkan: no surface (function %p, window %llx)", f, (unsigned long long)win); c->gpr[0] = (u32)VK_ERROR_INIT; return; }
    struct { u32 sType; u32 pad; u64 pNext; u32 flags; u32 pad2; u64 window; } ci = {1000008000u, 0, 0, 0, 0, win};  // VkAndroidSurfaceCreateInfoKHR
    c->gpr[0] = (u32)((u64(*)(u64, u64, u64, u64))f)(getArg<u64>(c, 0), (u64)&ci, getArg<u64>(c, 2), getArg<u64>(c, 3));
  });
  raw("vkGetPhysicalDeviceWin32PresentationSupportKHR", [](Ctx* c) { c->gpr[0] = 1; });
  // floating point arguments arrive in XMM registers on Windows
  raw("vkCmdSetLineWidth", [](Ctx* c) { if (void* f = hostFn("vkCmdSetLineWidth")) ((void (*)(u64, float))f)(getArg<u64>(c, 0), getArg<float>(c, 1)); });
  raw("vkCmdSetDepthBias", [](Ctx* c) { if (void* f = hostFn("vkCmdSetDepthBias")) ((void (*)(u64, float, float, float))f)(getArg<u64>(c, 0), getArg<float>(c, 1), getArg<float>(c, 2), getArg<float>(c, 3)); });
  raw("vkCmdSetDepthBounds", [](Ctx* c) { if (void* f = hostFn("vkCmdSetDepthBounds")) ((void (*)(u64, float, float))f)(getArg<u64>(c, 0), getArg<float>(c, 1), getArg<float>(c, 2)); });
}
