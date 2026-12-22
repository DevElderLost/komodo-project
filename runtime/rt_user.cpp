// user32, registry and COM basics. The windows are not real yet: a handle with a size and a window procedure, enough to start the game.
#include "rt.h"
#include <algorithm>
#include <cstring>
#include <deque>
#include <unistd.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>

static std::string nar(const u16* w) { std::string s; for (; w && *w; w++) s += *w < 128 ? (char)*w : '?'; return s; }
static void putA(char* d, const char* s, size_t n) { strncpy(d, s, n); d[n - 1] = 0; }
static void putW(u16* d, const char* s, size_t n) { size_t i = 0; for (; s[i] && i + 1 < n; i++) d[i] = (u8)s[i]; d[i] = 0; }

struct Wnd { std::string cls; u64 proc = 0; int x = 0, y = 0, w = 1280, h = 720; u32 style = 0, ex = 0; bool visible = false; std::string title; u64 parent = 0; };
static std::mutex g_wm;
static std::map<u64, Wnd> g_wnds;
static std::map<std::string, u64> g_classes;  // lower case name -> window procedure
static u64 g_nextWnd = 0x10010;
static u32 g_uiThread = 0;  // the thread that owns the windows and reads their messages
int g_screenW = 1280, g_screenH = 720;  // the host sets the size of the real screen
#define kScreenW g_screenW
#define kScreenH g_screenH

static std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static u64 registerClass(const std::string& name, u64 proc) { std::lock_guard<std::mutex> l(g_wm); g_classes[lower(name)] = proc; return 0xC000 + g_classes.size(); }
static u64 createWindow(u32 ex, const std::string& cls, const std::string& title, u32 style, int x, int y, int w, int h, u64 parent, u64 inst, u64 param) {
  Wnd win; win.cls = cls; win.title = title; win.style = style; win.ex = ex; win.parent = parent;
  win.x = x == (int)0x80000000 ? 0 : x; win.y = y == (int)0x80000000 ? 0 : y; win.w = w == (int)0x80000000 ? kScreenW : w; win.h = h == (int)0x80000000 ? kScreenH : h;
  { std::lock_guard<std::mutex> l(g_wm); auto it = g_classes.find(lower(cls)); win.proc = it == g_classes.end() ? 0 : it->second; }
  if (!g_uiThread) g_uiThread = self()->id;
  u64 h2;
  { std::lock_guard<std::mutex> l(g_wm); h2 = g_nextWnd; g_nextWnd += 0x10; g_wnds[h2] = win; }
  if (win.proc) {  // the window procedure sees the creation, as on Windows
    u64* cs = (u64*)galloc(64); memset(cs, 0, 64); cs[0] = param;
    guest_call(win.proc, {h2, 0x81, 0, (u64)cs});   // WM_NCCREATE
    guest_call(win.proc, {h2, 0x01, 0, (u64)cs});   // WM_CREATE
    u64 sz = ((u64)(u32)win.h << 16) | (u32)win.w;
    guest_call(win.proc, {h2, 0x05, 0, sz});        // WM_SIZE
  }
  if (cfg.trace) rlog("  window %llx class %s %dx%d title '%s'", (unsigned long long)h2, cls.c_str(), win.w, win.h, title.c_str());
  return h2;
}
static void rect(int32_t* r, int w, int h) { r[0] = 0; r[1] = 0; r[2] = w; r[3] = h; }

// ---- touch: Android fingers become WM_TOUCH (multi-touch); the first finger is also the mouse, as on Windows
struct TouchPoint { int x, y; u32 id, flags; };
struct Msg { u32 msg; u64 w; i64 l; int x, y; u64 extra; };
static std::mutex g_qm;
static std::deque<Msg> g_queue;
static std::map<u64, TouchPoint> g_touches;
static u64 g_nextTouch = 1, g_msgExtra = 0;
static int g_mouseX = -1, g_mouseY = -1, g_primary = -1;
static bool g_mouseDown = false, g_focused = false;

void rt_touch(int phase, int id, float fx, float fy) {
  int x = std::max(0, std::min(kScreenW - 1, (int)(fx * kScreenW))), y = std::max(0, std::min(kScreenH - 1, (int)(fy * kScreenH)));
  std::lock_guard<std::mutex> l(g_qm);
  if (g_queue.size() > 512 && phase == 1) return;  // the game is not reading: drop moves, never downs or ups
  if (!g_focused) { g_focused = true; for (u32 m : {0x1Cu, 0x06u, 0x07u}) g_queue.push_back({m, m == 0x07 ? 0u : 1u, 0, x, y, 0}); }
  if (phase == 0 && g_primary < 0) g_primary = id;
  bool primary = id == g_primary;
  u32 flags = (phase == 0 ? 2 | 8 : phase == 1 ? 1 | 8 : 4) | (primary ? 0x10 : 0);
  u64 h = g_nextTouch++;
  g_touches[h] = {x, y, (u32)id + 1, flags};
  if (g_touches.size() > 1024) g_touches.erase(g_touches.begin());
  g_queue.push_back({0x240, 1, (i64)h, x, y, 0});  // WM_TOUCH
  if (!primary) return;
  g_mouseX = x; g_mouseY = y; g_mouseDown = phase != 2;
  i64 pos = ((i64)y << 16) | x;
  auto mouse = [&](u32 m, u64 w) { g_queue.push_back({m, w, pos, x, y, 0xFF515780}); };  // marked as made from touch
  mouse(0x200, g_mouseDown ? 1 : 0);
  if (phase == 0) mouse(0x201, 1);
  if (phase == 2) { mouse(0x202, 0); g_primary = -1; }
}
static u64 gameWindow(u64* proc) {
  std::lock_guard<std::mutex> l(g_wm);
  u64 h = 0; u64 p = 0;
  for (auto& k : g_wnds) if (k.second.proc) { h = k.first; p = k.second.proc; if (lower(k.second.cls) == "unitywndclass") break; }
  if (proc) *proc = p;
  return h;
}
static int peek(u8* m, u32 lo, u32 hi, u32 flags) {
  if (self()->id != g_uiThread) return 0;
  u64 h = gameWindow(nullptr);
  std::lock_guard<std::mutex> l(g_qm);
  for (auto it = g_queue.begin(); it != g_queue.end(); ++it) {
    if ((lo || hi) && (it->msg < lo || it->msg > hi)) continue;
    memset(m, 0, 48);
    *(u64*)m = h; *(u32*)(m + 8) = it->msg; *(u64*)(m + 16) = it->w; *(i64*)(m + 24) = it->l; *(int*)(m + 36) = it->x; *(int*)(m + 40) = it->y;
    g_msgExtra = it->extra;
    if (flags & 1) g_queue.erase(it);  // PM_REMOVE
    return 1;
  }
  return 0;
}
static i64 dispatch(const u8* m) {
  u64 proc = 0; gameWindow(&proc);
  return proc ? (i64)guest_call(proc, {*(const u64*)m, *(const u32*)(m + 8), *(const u64*)(m + 16), *(const u64*)(m + 24)}) : 0;
}
static int getMessage(u8* m, u64, u32 lo, u32 hi) { while (!peek(m, lo, hi, 1)) usleep(5000); return 1; }
static int16_t keyState(int vk) { return vk == 1 && g_mouseDown ? (int16_t)0x8000 : 0; }

void reg_user() {
  DEF("RegisterTouchWindow", [](u64, u32) -> int { rlog("touch: the game registered for multi-touch"); return 1; });
  DEF("UnregisterTouchWindow", [](u64) -> int { return 1; });
  DEF("GetTouchInputInfo", [](u64 h, u32 n, u8* out, int size) -> int {
    std::lock_guard<std::mutex> l(g_qm);
    auto it = g_touches.find(h);
    if (it == g_touches.end() || !n || size < 48) return 0;
    memset(out, 0, 48);
    *(int*)out = it->second.x * 100; *(int*)(out + 4) = it->second.y * 100;
    *(u32*)(out + 16) = it->second.id; *(u32*)(out + 20) = it->second.flags;
    return 1;
  });
  DEF("CloseTouchInputHandle", [](u64 h) -> int { std::lock_guard<std::mutex> l(g_qm); g_touches.erase(h); return 1; });
  DEF("GetMessageExtraInfo", []() -> u64 { return g_msgExtra; });
  // ---- messages: only touch and mouse arrive, on the thread that created the window
  DEF("MessageBoxA", [](u64, const char* t, const char* c, u32) -> int { rlog("MESSAGE BOX '%s': %s", c ? c : "", t ? t : ""); return 1; });
  DEF("MessageBoxW", [](u64, const u16* t, const u16* c, u32) -> int { rlog("MESSAGE BOX '%s': %s", nar(c).c_str(), nar(t).c_str()); return 1; });
  DEF("DialogBoxParamW", [](u64, const void*, u64, u64, i64) -> i64 { rlog("the game asks for a dialog box (DialogBoxParamW)"); return 1; });
  DEF("DialogBoxParamA", [](u64, const void*, u64, u64, i64) -> i64 { rlog("the game asks for a dialog box (DialogBoxParamA)"); return 1; });
  DEF("EndDialog", [](u64, i64) -> int { return 1; });
  DEF("ImmGetContext", [](u64) -> u64 { return 0; });
  DEF("ImmReleaseContext", [](u64, u64) -> int { return 1; });
  DEF("ImmAssociateContext", [](u64, u64) -> u64 { return 0; });
  DEF("PeekMessageA", [](u8* m, u64, u32 lo, u32 hi, u32 f) -> int { return peek(m, lo, hi, f); });
  DEF("PeekMessageW", [](u8* m, u64, u32 lo, u32 hi, u32 f) -> int { return peek(m, lo, hi, f); });
  DEF("GetMessageA", +getMessage);
  DEF("GetMessageW", +getMessage);
  DEF("TranslateMessage", [](void*) -> int { return 0; });
  DEF("DispatchMessageA", +dispatch);
  DEF("DispatchMessageW", +dispatch);
  DEF("PostMessageA", [](u64, u32, u64, i64) -> int { return 1; });
  DEF("PostMessageW", [](u64, u32, u64, i64) -> int { return 1; });
  DEF("PostQuitMessage", [](int) {});
  DEF("SendMessageA", [](u64, u32, u64, i64) -> i64 { return 0; });
  DEF("SendMessageW", [](u64, u32, u64, i64) -> i64 { return 0; });
  DEF("MsgWaitForMultipleObjects", [](u32, void*, int, u32 ms, u32) -> u32 { usleep(std::min<u32>(ms, 10) * 1000); return 0x102; });
  DEF("DefWindowProcA", [](u64, u32, u64, i64) -> i64 { return 0; });
  DEF("DefWindowProcW", [](u64, u32, u64, i64) -> i64 { return 0; });
  DEF("SetTimer", [](u64, u64 id, u32, u64) -> u64 { return id ? id : 1; });
  DEF("KillTimer", [](u64, u64) -> int { return 1; });
  // ---- classes and windows
  DEF("RegisterClassExW", [](const u8* c) -> u64 { return registerClass(nar(*(const u16**)(c + 64)), *(u64*)(c + 8)); });
  DEF("RegisterClassExA", [](const u8* c) -> u64 { return registerClass(*(const char**)(c + 64), *(u64*)(c + 8)); });
  DEF("RegisterClassW", [](const u8* c) -> u64 { return registerClass(nar(*(const u16**)(c + 56)), *(u64*)(c + 8)); });
  DEF("RegisterClassA", [](const u8* c) -> u64 { return registerClass(*(const char**)(c + 56), *(u64*)(c + 8)); });
  DEF("UnregisterClassW", [](const u16*, u64) -> int { return 1; });
  DEF("UnregisterClassA", [](const char*, u64) -> int { return 1; });
  DEF("CreateWindowExW", [](u32 ex, const u16* cls, const u16* title, u32 st, int x, int y, int w, int h, u64 par, u64, u64 inst, u64 prm) -> u64 { return createWindow(ex, (u64)cls < 0x10000 ? "#atom" : nar(cls), nar(title), st, x, y, w, h, par, inst, prm); });
  DEF("CreateWindowExA", [](u32 ex, const char* cls, const char* title, u32 st, int x, int y, int w, int h, u64 par, u64, u64 inst, u64 prm) -> u64 { return createWindow(ex, (u64)cls < 0x10000 ? "#atom" : cls, title ? title : "", st, x, y, w, h, par, inst, prm); });
  DEF("DestroyWindow", [](u64 h) -> int { std::lock_guard<std::mutex> l(g_wm); return g_wnds.erase(h) > 0; });
  DEF("IsWindow", [](u64 h) -> int { std::lock_guard<std::mutex> l(g_wm); return g_wnds.count(h) > 0; });
  DEF("IsWindowVisible", [](u64 h) -> int { std::lock_guard<std::mutex> l(g_wm); return g_wnds.count(h) && g_wnds[h].visible; });
  DEF("ShowWindow", [](u64 h, int c) -> int { std::lock_guard<std::mutex> l(g_wm); if (g_wnds.count(h)) g_wnds[h].visible = c != 0; return 0; });
  DEF("UpdateWindow", [](u64) -> int { return 1; });
  DEF("SetWindowPos", [](u64 h, u64, int x, int y, int w, int hh, u32) -> int { std::lock_guard<std::mutex> l(g_wm); if (g_wnds.count(h)) { auto& k = g_wnds[h]; k.x = x; k.y = y; if (w > 0) k.w = w; if (hh > 0) k.h = hh; } return 1; });
  DEF("MoveWindow", [](u64 h, int x, int y, int w, int hh, int) -> int { std::lock_guard<std::mutex> l(g_wm); if (g_wnds.count(h)) { auto& k = g_wnds[h]; k.x = x; k.y = y; k.w = w; k.h = hh; } return 1; });
  DEF("GetClientRect", [](u64 h, int32_t* r) -> int { std::lock_guard<std::mutex> l(g_wm); auto it = g_wnds.find(h); rect(r, it == g_wnds.end() ? kScreenW : it->second.w, it == g_wnds.end() ? kScreenH : it->second.h); return 1; });
  DEF("GetWindowRect", [](u64 h, int32_t* r) -> int { std::lock_guard<std::mutex> l(g_wm); auto it = g_wnds.find(h); if (it == g_wnds.end()) { rect(r, kScreenW, kScreenH); return 1; } r[0] = it->second.x; r[1] = it->second.y; r[2] = it->second.x + it->second.w; r[3] = it->second.y + it->second.h; return 1; });
  DEF("AdjustWindowRect", [](int32_t*, u32, int) -> int { return 1; });
  DEF("AdjustWindowRectEx", [](int32_t*, u32, int, u32) -> int { return 1; });
  DEF("ClientToScreen", [](u64, int32_t*) -> int { return 1; });
  DEF("ScreenToClient", [](u64, int32_t*) -> int { return 1; });
  DEF("SetWindowTextA", [](u64, const char*) -> int { return 1; });
  DEF("SetWindowTextW", [](u64, const u16*) -> int { return 1; });
  DEF("GetWindowLongA", [](u64 h, int i) -> int32_t { std::lock_guard<std::mutex> l(g_wm); if (!g_wnds.count(h)) return 0; return i == -16 ? (int32_t)g_wnds[h].style : i == -20 ? (int32_t)g_wnds[h].ex : 0; });
  DEF("GetWindowLongW", [](u64 h, int i) -> int32_t { std::lock_guard<std::mutex> l(g_wm); if (!g_wnds.count(h)) return 0; return i == -16 ? (int32_t)g_wnds[h].style : i == -20 ? (int32_t)g_wnds[h].ex : 0; });
  DEF("GetWindowLongPtrW", [](u64 h, int i) -> i64 { std::lock_guard<std::mutex> l(g_wm); if (!g_wnds.count(h)) return 0; return i == -16 ? (i64)g_wnds[h].style : i == -20 ? (i64)g_wnds[h].ex : i == -4 ? (i64)g_wnds[h].proc : 0; });
  DEF("SetWindowLongA", [](u64, int, int32_t) -> int32_t { return 0; });
  DEF("SetWindowLongW", [](u64, int, int32_t) -> int32_t { return 0; });
  DEF("SetWindowLongPtrW", [](u64, int, i64) -> i64 { return 0; });
  DEF("GetParent", [](u64) -> u64 { return 0; });
  DEF("GetDC", [](u64) -> u64 { return 0x20020; });
  DEF("ReleaseDC", [](u64, u64) -> int { return 1; });
  DEF("GetForegroundWindow", []() -> u64 { std::lock_guard<std::mutex> l(g_wm); return g_wnds.empty() ? 0 : g_wnds.begin()->first; });
  DEF("GetActiveWindow", []() -> u64 { std::lock_guard<std::mutex> l(g_wm); return g_wnds.empty() ? 0 : g_wnds.begin()->first; });
  DEF("GetFocus", []() -> u64 { std::lock_guard<std::mutex> l(g_wm); return g_wnds.empty() ? 0 : g_wnds.begin()->first; });
  DEF("SetForegroundWindow", [](u64) -> int { return 1; });
  DEF("SetFocus", [](u64) -> u64 { return 0; });
  DEF("SetActiveWindow", [](u64) -> u64 { return 0; });
  DEF("GetDesktopWindow", []() -> u64 { return 0x10000; });
  DEF("GetShellWindow", []() -> u64 { return 0; });
  DEF("IsIconic", [](u64) -> int { return 0; });
  DEF("IsZoomed", [](u64) -> int { return 0; });
  DEF("InvalidateRect", [](u64, void*, int) -> int { return 1; });
  // ---- cursor, icons, keyboard
  DEF("LoadIconA", [](u64, const void*) -> u64 { return 0x30001; });
  DEF("LoadIconW", [](u64, const void*) -> u64 { return 0x30001; });
  DEF("LoadCursorA", [](u64, const void*) -> u64 { return 0x30002; });
  DEF("LoadCursorW", [](u64, const void*) -> u64 { return 0x30002; });
  DEF("SetCursor", [](u64) -> u64 { return 0; });
  DEF("ShowCursor", [](int s) -> int { return s ? 1 : -1; });
  DEF("GetCursorPos", [](int32_t* p) -> int { p[0] = g_mouseX < 0 ? kScreenW / 2 : g_mouseX; p[1] = g_mouseY < 0 ? kScreenH / 2 : g_mouseY; return 1; });
  DEF("SetCursorPos", [](int, int) -> int { return 1; });
  DEF("ClipCursor", [](const void*) -> int { return 1; });
  DEF("GetClipCursor", [](int32_t* r) -> int { rect(r, kScreenW, kScreenH); return 1; });
  DEF("SetCapture", [](u64) -> u64 { return 0; });
  DEF("ReleaseCapture", []() -> int { return 1; });
  DEF("GetKeyState", +keyState);
  DEF("GetAsyncKeyState", +keyState);
  DEF("GetKeyboardLayout", [](u32) -> u64 { return 0x04090409; });
  DEF("MapVirtualKeyA", [](u32 c, u32) -> u32 { return c; });
  DEF("MapVirtualKeyW", [](u32 c, u32) -> u32 { return c; });
  DEF("GetKeyboardState", [](u8* k) -> int { memset(k, 0, 256); return 1; });
  DEF("RegisterRawInputDevices", [](const void*, u32, u32) -> int { return 1; });
  DEF("GetRawInputData", [](u64, u32, void*, u32* n, u32) -> u32 { *n = 0; return 0; });
  DEF("SystemParametersInfoA", [](u32, u32, void*, u32) -> int { return 1; });
  DEF("SystemParametersInfoW", [](u32, u32, void*, u32) -> int { return 1; });
  DEF("GetSystemMetrics", [](int i) -> int {
    switch (i) { case 94: return 0xC0; case 95: return 10; case 0: case 16: return kScreenW; case 1: case 17: return kScreenH; case 4: return 23; case 5: case 6: return 1; case 7: case 8: return 3; case 15: return 20; case 32: case 33: return 4; case 78: return kScreenW; case 79: return kScreenH; case 80: return 1; case 43: return 3; default: return 0; }
  });
  // ---- displays
  DEF("EnumDisplayDevicesA", [](const char*, u32 i, u8* d, u32) -> int { if (i) return 0; memset(d + 4, 0, 292); putA((char*)d + 4, "\\\\.\\DISPLAY1", 32); putA((char*)d + 36, "Komodo GPU", 128); *(u32*)(d + 164) = 5; return 1; });
  DEF("EnumDisplayDevicesW", [](const u16*, u32 i, u8* d, u32) -> int { if (i) return 0; memset(d + 4, 0, 840); putW((u16*)(d + 4), "\\\\.\\DISPLAY1", 32); putW((u16*)(d + 68), "Komodo GPU", 128); *(u32*)(d + 324) = 5; return 1; });
  DEF("EnumDisplayMonitors", [](u64, void*, u64 cb, u64 data) -> int { int32_t* r = (int32_t*)galloc(16); rect(r, kScreenW, kScreenH); guest_call(cb, {1, 0x20020, (u64)r, data}); return 1; });
  auto monInfo = [](u64, u8* m) -> int { memset(m + 4, 0, 36); rect((int32_t*)(m + 4), kScreenW, kScreenH); rect((int32_t*)(m + 20), kScreenW, kScreenH); *(u32*)(m + 36) = 1; return 1; };
  DEF("GetMonitorInfoA", +monInfo);
  DEF("GetMonitorInfoW", +monInfo);
  DEF("MonitorFromWindow", [](u64, u32) -> u64 { return 1; });
  DEF("MonitorFromPoint", [](i64, u32) -> u64 { return 1; });
  DEF("EnumDisplaySettingsA", [](const char*, u32 m, u8* d) -> int { if (m != 0 && m != 0xFFFFFFFFu) return 0; *(u32*)(d + 40) = 0x40000 | 0x80000 | 0x100000 | 0x400000; *(u32*)(d + 104) = 32; *(u32*)(d + 108) = kScreenW; *(u32*)(d + 112) = kScreenH; *(u32*)(d + 120) = 60; return 1; });
  DEF("EnumDisplaySettingsW", [](const u16*, u32 m, u8* d) -> int { if (m != 0 && m != 0xFFFFFFFFu) return 0; *(u32*)(d + 72) = 0x40000 | 0x80000 | 0x100000 | 0x400000; *(u32*)(d + 168) = 32; *(u32*)(d + 172) = kScreenW; *(u32*)(d + 176) = kScreenH; *(u32*)(d + 184) = 60; return 1; });
  DEF("EnumDisplaySettingsExW", [](const u16*, u32 m, u8* d, u32) -> int { if (m != 0 && m != 0xFFFFFFFFu) return 0; *(u32*)(d + 72) = 0x40000 | 0x80000 | 0x100000 | 0x400000; *(u32*)(d + 168) = 32; *(u32*)(d + 172) = kScreenW; *(u32*)(d + 176) = kScreenH; *(u32*)(d + 184) = 60; return 1; });
  DEF("ChangeDisplaySettingsA", [](void*, u32) -> int32_t { return 0; });
  DEF("ChangeDisplaySettingsW", [](void*, u32) -> int32_t { return 0; });
  DEF("ChangeDisplaySettingsExW", [](const u16*, void*, u64, u32, void*) -> int32_t { return 0; });
  DEF("GetDeviceCaps", [](u64, int i) -> int { return i == 8 ? kScreenW : i == 10 ? kScreenH : i == 12 ? 32 : i == 88 || i == 90 ? 96 : i == 116 ? 60 : 0; });
  // ---- registry: nothing is there
  DEF("RegOpenKeyExW", [](u64, const u16*, u32, u32, u64*) -> int32_t { return 2; });
  DEF("RegOpenKeyExA", [](u64, const char*, u32, u32, u64*) -> int32_t { return 2; });
  DEF("RegCreateKeyExW", [](u64, const u16*, u32, void*, u32, u32, void*, u64*, u32*) -> int32_t { return 5; });
  DEF("RegQueryValueExA", [](u64, const char*, void*, u32*, u8*, u32*) -> int32_t { return 2; });
  DEF("RegQueryValueExW", [](u64, const u16*, void*, u32*, u8*, u32*) -> int32_t { return 2; });
  DEF("RegSetValueExW", [](u64, const u16*, u32, u32, const u8*, u32) -> int32_t { return 5; });
  DEF("RegCloseKey", [](u64) -> int32_t { return 0; });
  DEF("RegEnumKeyExW", [](u64, u32, u16*, u32*, void*, u16*, u32*, void*) -> int32_t { return 259; });
  // ---- COM
  DEF("CoInitialize", [](void*) -> int32_t { return 0; });
  DEF("CoInitializeEx", [](void*, u32) -> int32_t { return 0; });
  DEF("CoUninitialize", []() {});
  DEF("CoCreateInstance", [](const u32* c, void*, u32, const u32* i, void** o) -> int32_t { if (c && i) rlog("CoCreateInstance: not available, CLSID %08x-%08x-%08x-%08x IID %08x", c[0], c[1], c[2], c[3], i[0]); if (o) *o = nullptr; return (int32_t)0x80040154; });
  DEF("CoTaskMemAlloc", [](u64 n) -> void* { return galloc(n); });
  DEF("CoTaskMemFree", [](void* p) { gfree(p); });
  DEF("CoGetMalloc", [](u32, void** o) -> int32_t { if (o) *o = nullptr; return (int32_t)0x80004005; });
  DEF("GetTokenInformation", [](u64, u32, void*, u32, u32* n) -> int { if (n) *n = 0; return 0; });
  DEF("GetUserNameA", [](char* b, u32* n) -> int { strcpy(b, "player"); *n = 7; return 1; });
  DEF("GetUserNameW", [](u16* b, u32* n) -> int { putW(b, "player", 7); *n = 7; return 1; });
}
