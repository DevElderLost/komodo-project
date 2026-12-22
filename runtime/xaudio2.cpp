// "XAudio2_9.dll" for the game (Wwise), played through Android's AAudio. Only what a PCM / float sink needs:
// mastering, submix (accepted, not routed) and source voices, buffer queues, loops and the voice callbacks.
// Effects, filters and output matrices are accepted and ignored.
#include "rt.h"
#include <aaudio/AAudio.h>
#include <pthread.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace {
const int SLOTS = 128;
Shim g_slot[SLOTS];
u64 g_addr[SLOTS];
int g_used;
const u32 E_NOIFACE = 0x80004002u, E_INVALID = 0x88960001u;
const u32 RATE = 48000, FRAMES = 480;  // one pass is 10 ms, as on Windows
const u32 END_OF_STREAM = 0x40;

#pragma pack(push, 1)
struct XBuffer { u32 flags, bytes; const u8* data; u32 playBegin, playLen, loopBegin, loopLen, loopCount; u64 context; };
struct XState { u64 context; u32 queued; u64 played; };
struct WaveFmt { uint16_t tag, channels; u32 rate, avg; uint16_t align, bits, extra, valid; u32 mask; uint16_t sub; };
#pragma pack(pop)

struct Buf { XBuffer b; u32 begin, end, loopBegin, loopEnd, loops; bool started; };
struct Voice {
  u64 vtbl;  // must be first: the game sees this address as the interface
  bool source = false, started = false, dead = false, isFloat = false;
  u32 channels = 2, rate = RATE, align = 4, bits = 16;
  float volume = 1, ratio = 1, chVol[8] = {1, 1, 1, 1, 1, 1, 1, 1};
  u64 cb = 0, samples = 0;
  double pos = 0;
  std::deque<Buf> q;
  std::vector<u64> flushed;
};
struct Event { int method; u64 context; };

std::recursive_mutex g_pass;  // held while the callbacks run, so DestroyVoice can wait for them
std::mutex g_data;            // queues and settings
std::vector<Voice*> g_voices;
std::vector<u64> g_engineCbs;
Voice* g_master;
std::atomic<bool> g_running{true};
u64 g_engine, g_vtEngine, g_vtSource, g_vtSubmix, g_vtMaster;

void callback(u64 obj, int method, u64 arg = 0) {
  if (obj) guest_call((*(u64**)obj)[method], {obj, arg});
}

float sample(const Voice* v, const Buf& b, u32 frame, u32 ch) {
  const u8* p = b.b.data + (size_t)frame * v->align + ch * (v->bits / 8);
  if (v->isFloat) { float f; memcpy(&f, p, 4); return f; }
  if (v->bits == 16) { int16_t s; memcpy(&s, p, 2); return s / 32768.f; }
  if (v->bits == 8) return (*p - 128) / 128.f;
  if (v->bits == 24) return (int32_t)((u32)p[0] << 8 | (u32)p[1] << 16 | (u32)p[2] << 24) / 2147483648.f;
  int32_t s; memcpy(&s, p, 4); return s / 2147483648.f;
}

// g_data is held
void mix(Voice* v, float* out, float master, std::vector<Event>& ev) {
  double step = (double)v->rate * v->ratio / RATE;
  for (u32 n = 0; n < FRAMES && !v->q.empty();) {
    Buf& b = v->q.front();
    if (!b.started) { b.started = true; v->pos = b.begin; ev.push_back({3, b.b.context}); }
    u32 stop = b.loops ? b.loopEnd : b.end;
    if (v->pos >= stop) {
      if (b.loops) {
        if (b.loops != 255) b.loops--;
        v->pos = b.loopBegin + (v->pos - stop);
        ev.push_back({5, b.b.context});
        if (b.loopEnd <= b.loopBegin) b.loops = 0;
        continue;
      }
      bool eos = b.b.flags & END_OF_STREAM;
      ev.push_back({4, b.b.context});
      v->q.pop_front();
      if (eos) { ev.push_back({2, 0}); v->samples = 0; }
      continue;
    }
    u32 i = (u32)v->pos, j = i + 1 < stop ? i + 1 : i;
    float t = (float)(v->pos - i), s[8] = {0};
    u32 ch = std::min(v->channels, 8u);
    for (u32 c = 0; c < ch; c++) { float a = sample(v, b, i, c); s[c] = (a + (sample(v, b, j, c) - a) * t) * v->chVol[c]; }
    float l = s[0], r = ch > 1 ? s[1] : s[0];
    if (ch >= 6) { l += 0.707f * (s[2] + s[4]); r += 0.707f * (s[2] + s[5]); }
    else if (ch == 4) { l += 0.707f * s[2]; r += 0.707f * s[3]; }
    out[2 * n] += l * v->volume * master;
    out[2 * n + 1] += r * v->volume * master;
    u64 before = (u64)v->pos;
    v->pos += step;
    v->samples += (u64)v->pos - before;
    n++;
  }
}

AAudioStream* openStream() {
  AAudioStreamBuilder* b;
  if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return nullptr;
  AAudioStreamBuilder_setSampleRate(b, RATE);
  AAudioStreamBuilder_setChannelCount(b, 2);
  AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
  AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
  AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
  AAudioStream* s = nullptr;
  aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s);
  AAudioStreamBuilder_delete(b);
  if (r != AAUDIO_OK) { rlog("audio: cannot open AAudio stream (%d)", (int)r); return nullptr; }
  AAudioStream_setBufferSizeInFrames(s, FRAMES * 4);
  AAudioStream_requestStart(s);
  rlog("audio: AAudio stream started, %d Hz", (int)AAudioStream_getSampleRate(s));
  return s;
}

void* audioThread(void*) {
  AAudioStream* stream = openStream();
  static float out[FRAMES * 2];
  std::vector<Event> ev;
  for (;;) {
    memset(out, 0, sizeof out);
    if (g_running) {
      std::lock_guard<std::recursive_mutex> pass(g_pass);
      std::vector<Voice*> voices;
      std::vector<u64> engine;
      { std::lock_guard<std::mutex> l(g_data); voices = g_voices; engine = g_engineCbs; }
      for (u64 cb : engine) callback(cb, 0);
      for (Voice* v : voices) {
        std::vector<u64> flushed;
        u32 need = 0;
        bool run;
        {
          std::lock_guard<std::mutex> l(g_data);
          if (v->dead || !v->source) continue;
          flushed.swap(v->flushed);
          run = v->started;
          if (run) {
            double want = FRAMES * (double)v->rate * v->ratio / RATE, have = 0;
            for (auto& b : v->q) have += b.loops ? want : b.end - (b.started ? std::min<double>(v->pos, b.end) : b.begin);
            if (want > have) need = (u32)(want - have) * v->align;
          }
        }
        for (u64 ctx : flushed) if (!v->dead) callback(v->cb, 4, ctx);
        if (!run || v->dead) continue;
        callback(v->cb, 0, need);
        ev.clear();
        {
          std::lock_guard<std::mutex> l(g_data);
          if (!v->dead && v->started) mix(v, out, g_master ? g_master->volume : 1.f, ev);
        }
        for (auto& e : ev) if (!v->dead) callback(v->cb, e.method, e.context);
        if (!v->dead) callback(v->cb, 1);
      }
      for (u64 cb : engine) callback(cb, 1);
    }
    for (float& f : out) f = std::max(-1.f, std::min(1.f, f));
    if (stream) {
      aaudio_result_t r = AAudioStream_write(stream, out, FRAMES, 100000000);
      if (r < 0) { rlog("audio: stream lost (%d), opening it again", (int)r); AAudioStream_close(stream); stream = openStream(); usleep(10000); }
    } else {
      usleep(10000);
      static int tries;
      if (++tries % 500 == 0) stream = openStream();
    }
  }
  return nullptr;
}

u64 slot(Shim f) {
  if (g_used >= SLOTS || !g_addr[g_used]) fatal("out of audio thunks");
  g_slot[g_used] = std::move(f);
  return g_addr[g_used++];
}
u64 table(std::initializer_list<Shim> fs) {
  u64* t = (u64*)galloc(fs.size() * 8);
  int i = 0;
  for (auto& f : fs) t[i++] = slot(f);
  return (u64)t;
}
#define F(...) mk(+__VA_ARGS__)
const Shim ok = F([](u64) -> u32 { return 0; });

Voice* newVoice(u64 vtbl) {
  Voice* v = new (galloc(sizeof(Voice))) Voice();  // never freed: a late call from the game stays harmless
  v->vtbl = vtbl;
  return v;
}

std::vector<Shim> voiceMethods() {
  return {
    F([](Voice* v, u32* d) { d[0] = 0; d[1] = 0; d[2] = v->channels; d[3] = v->rate; }),  // GetVoiceDetails
    ok, ok, ok, ok, F([](u64, u32, int* on) { if (on) *on = 0; }),                           // outputs and effects
    ok, ok, ok, F([](u64, void* p) { if (p) memset(p, 0, 12); }),                           // parameters, filter
    ok, F([](u64, u64, void* p) { if (p) memset(p, 0, 12); }),                              // output filter
    F([](Voice* v, float x) -> u32 { std::lock_guard<std::mutex> l(g_data); v->volume = x; return 0; }),
    F([](Voice* v, float* x) { *x = v->volume; }),
    F([](Voice* v, u32 n, const float* x) -> u32 { std::lock_guard<std::mutex> l(g_data); for (u32 i = 0; i < n && i < 8; i++) v->chVol[i] = x[i]; return 0; }),
    F([](Voice* v, u32 n, float* x) { for (u32 i = 0; i < n; i++) x[i] = i < 8 ? v->chVol[i] : 1.f; }),
    ok, ok,                                                                                 // output matrix
    F([](Voice* v) {
      std::lock_guard<std::recursive_mutex> pass(g_pass);
      std::lock_guard<std::mutex> l(g_data);
      v->dead = true; v->q.clear(); v->flushed.clear();
      g_voices.erase(std::remove(g_voices.begin(), g_voices.end(), v), g_voices.end());
      if (g_master == v) g_master = nullptr;
    }),
  };
}

u64 tableOf(const std::vector<Shim>& fs) {
  u64* t = (u64*)galloc(fs.size() * 8);
  for (size_t i = 0; i < fs.size(); i++) t[i] = slot(fs[i]);
  return (u64)t;
}

void build() {
  auto base = voiceMethods();
  u64 common = tableOf(base);
  auto extend = [&](std::initializer_list<Shim> more) {
    size_t n = base.size();
    u64* t = (u64*)galloc((n + more.size()) * 8);
    memcpy(t, (void*)common, n * 8);
    for (auto& f : more) t[n++] = slot(f);
    return (u64)t;
  };
  g_vtSubmix = common;
  g_vtMaster = extend({F([](u64, u32* mask) -> u32 { *mask = 3; return 0; })});
  g_vtSource = extend({
    F([](Voice* v) -> u32 { std::lock_guard<std::mutex> l(g_data); v->started = true; return 0; }),
    F([](Voice* v) -> u32 { std::lock_guard<std::mutex> l(g_data); v->started = false; return 0; }),
    F([](Voice* v, const XBuffer* x) -> u32 {
      std::lock_guard<std::mutex> l(g_data);
      if (!x || !x->data || v->dead || v->q.size() >= 64) return E_INVALID;
      u32 total = x->bytes / v->align;
      Buf b{*x, x->playBegin, x->playLen ? x->playBegin + x->playLen : total, 0, 0, x->loopCount, false};
      b.end = std::min(b.end, total);
      b.loopBegin = x->loopBegin;
      b.loopEnd = x->loopLen ? std::min(x->loopBegin + x->loopLen, b.end) : b.end;
      if (b.loopBegin >= b.loopEnd) b.loops = 0;
      v->q.push_back(b);
      return 0;
    }),
    F([](Voice* v) -> u32 {
      std::lock_guard<std::mutex> l(g_data);
      size_t keep = v->started && !v->q.empty() && v->q.front().started ? 1 : 0;
      while (v->q.size() > keep) { v->flushed.push_back(v->q[keep].b.context); v->q.erase(v->q.begin() + keep); }
      return 0;
    }),
    F([](Voice* v) -> u32 { std::lock_guard<std::mutex> l(g_data); if (!v->q.empty()) v->q.back().b.flags |= END_OF_STREAM; return 0; }),
    F([](Voice* v) -> u32 { std::lock_guard<std::mutex> l(g_data); if (!v->q.empty()) v->q.front().loops = 0; return 0; }),
    F([](Voice* v, XState* s) {
      std::lock_guard<std::mutex> l(g_data);
      s->context = v->q.empty() ? 0 : v->q.front().b.context;
      s->queued = (u32)v->q.size();
      s->played = v->samples;
    }),
    F([](Voice* v, float x) -> u32 { std::lock_guard<std::mutex> l(g_data); v->ratio = std::max(1.f / 1024, std::min(x, 1024.f)); return 0; }),
    F([](Voice* v, float* x) { *x = v->ratio; }),
    F([](Voice* v, u32 rate) -> u32 { std::lock_guard<std::mutex> l(g_data); if (rate) v->rate = rate; return 0; }),
  });
  g_vtEngine = table({
    F([](u64, u64, u64* out) -> u32 { if (out) *out = 0; return E_NOIFACE; }),
    F([](u64) -> u32 { return 2; }),
    F([](u64) -> u32 { return 1; }),
    F([](u64, u64 cb) -> u32 { std::lock_guard<std::mutex> l(g_data); g_engineCbs.push_back(cb); return 0; }),
    F([](u64, u64 cb) { std::lock_guard<std::recursive_mutex> pass(g_pass); std::lock_guard<std::mutex> l(g_data); g_engineCbs.erase(std::remove(g_engineCbs.begin(), g_engineCbs.end(), cb), g_engineCbs.end()); }),
    F([](u64, u64* out, const WaveFmt* f, u32, float, u64 cb) -> u32 {
      u32 tag = f->tag == 0xFFFE ? f->sub : f->tag;
      bool pcm = tag == 1 && (f->bits == 8 || f->bits == 16 || f->bits == 24 || f->bits == 32), flt = tag == 3 && f->bits == 32;
      if ((!pcm && !flt) || !f->align || !f->channels) { rlog("audio: format not handled (tag %u, %u bits)", tag, f->bits); *out = 0; return E_INVALID; }
      Voice* v = newVoice(g_vtSource);
      v->source = true; v->isFloat = flt; v->channels = f->channels; v->rate = f->rate; v->align = f->align; v->bits = f->bits; v->cb = cb;
      rlog("audio: source voice, %u channels, %u Hz, %u bits", v->channels, v->rate, v->bits);
      std::lock_guard<std::mutex> l(g_data);
      g_voices.push_back(v);
      *out = (u64)v;
      return 0;
    }),
    F([](u64, u64* out, u32 ch, u32 rate) -> u32 { Voice* v = newVoice(g_vtSubmix); v->channels = ch; v->rate = rate; *out = (u64)v; return 0; }),
    F([](u64, u64* out) -> u32 {
      Voice* v = newVoice(g_vtMaster);  // always stereo at 48 kHz
      std::lock_guard<std::mutex> l(g_data);
      g_master = v; *out = (u64)v; return 0;
    }),
    F([](u64) -> u32 { g_running = true; return 0; }),
    F([](u64) { g_running = false; }),
    ok,
    F([](u64, void* p) { if (p) memset(p, 0, 64); }),
    ok,
  });
  u64* e = (u64*)galloc(8);
  *e = g_vtEngine;
  g_engine = (u64)e;
  pthread_t th;
  if (!pthread_create(&th, nullptr, audioThread, nullptr)) pthread_detach(th);
}
}  // namespace

void audio_names(std::vector<std::string>& dyn) {
  dyn.push_back("XAudio2Create");
  for (int i = 0; i < SLOTS; i++) dyn.push_back("xa#" + std::to_string(i));
}

void reg_audio() {
  for (int i = 0; i < SLOTS; i++) raw(("xa#" + std::to_string(i)).c_str(), [i](Ctx* c) { g_slot[i](c); });
  for (auto& m : rt_recomp().imports)
    if (m.dll == "dynamic" && m.name.rfind("xa#", 0) == 0) g_addr[std::stoi(m.name.substr(3))] = Recomp::BASE + m.thunkRva;
  DEF("XAudio2Create", [](u64* out, u32, u32) -> u32 {
    static std::once_flag once;
    std::call_once(once, build);
    *out = g_engine;
    return 0;
  });
  rt_audio = true;
}
