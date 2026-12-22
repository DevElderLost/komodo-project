// Winsock on top of BSD sockets. A SOCKET is the file descriptor. The constants differ (SOL_SOCKET, SO_*, error numbers), the layout of fd_set does too.
#include "rt.h"
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <map>
#include <mutex>
#include <vector>

static thread_local int t_err;
static int mapErr(int e) {
  switch (e) {
    case EWOULDBLOCK: case EINPROGRESS: return 10035;
    case ECONNREFUSED: return 10061; case ECONNRESET: return 10054; case ECONNABORTED: return 10053; case EADDRINUSE: return 10048; case EADDRNOTAVAIL: return 10049;
    case ENOTCONN: return 10057; case EISCONN: return 10056; case EINTR: return 10004; case EINVAL: return 10022; case EBADF: return 10038; case ETIMEDOUT: return 10060;
    case EAFNOSUPPORT: return 10047; case EACCES: return 10013; case EPIPE: return 10053; case EMSGSIZE: return 10040; case ENETUNREACH: return 10051; case EHOSTUNREACH: return 10065;
    default: return 10000 + e;
  }
}
static int fail() { t_err = mapErr(errno); return -1; }
static const u64 INVALID = ~0ull;
// WSAEVENT: only what socket waits need. An event stands for the socket and the FD_* mask that WSAEventSelect gave it;
// there is nothing to signal, waiting polls the socket. (Mono waits like this before a blocking accept, recv, ...)
struct NetEvent { int fd = -1; u32 mask = 0; bool set = false; };
static std::mutex g_em;
static std::map<u64, NetEvent> g_events;
static u64 g_nextEvent = 0x7e000000;
static short pollFor(u32 mask) { return (short)((mask & 0x09 ? POLLIN : 0) | (mask & 0x12 ? POLLOUT : 0) | (mask & 0x20 ? POLLRDHUP : 0)); }  // READ|ACCEPT, WRITE|CONNECT, CLOSE
// is the event signaled now? A socket that was closed meanwhile counts, so that the waiter is let go
static bool eventReady(const NetEvent& e) {
  if (e.set) return true;
  if (e.fd < 0) return false;
  pollfd p = {e.fd, pollFor(e.mask), 0};
  return poll(&p, 1, 0) > 0;
}
static int afOf(int a) { return a == 23 ? AF_INET6 : a; }
static void sockaddrIn(const u8* w, socklen_t n, u8* out) { memcpy(out, w, n); if (*(u16*)out == 23) *(u16*)out = AF_INET6; }
static void sockaddrOut(u8* o, socklen_t n) { (void)n; if (*(u16*)o == AF_INET6) *(u16*)o = 23; }

void reg_net() {
  auto both = [](const char* name, int ord, Shim s) { raw(name, s); raw(("#" + std::to_string(ord)).c_str(), s); };
  both("socket", 23, [](Ctx* c) { int s = socket(afOf((int)getArg<u32>(c, 0)), (int)getArg<u32>(c, 1), (int)getArg<u32>(c, 2)); if (s < 0) { fail(); c->gpr[0] = INVALID; } else c->gpr[0] = (u64)s; });
  // Mono creates its sockets with WSASocketW. Protocol info (args 3..5) is not used by it.
  raw("WSASocketW", [](Ctx* c) {
    int s = socket(afOf((int)getArg<u32>(c, 0)), (int)getArg<u32>(c, 1), (int)getArg<u32>(c, 2));
    if (s < 0) { fail(); c->gpr[0] = INVALID; } else c->gpr[0] = (u64)s;
  });
  // PROTOENT: char* p_name, char** p_aliases, short p_proto
  both("getprotobyname", 53, [](Ctx* c) {
    static thread_local u8* pe = nullptr;  // in guest memory: name, aliases, number, then the empty alias list
    if (!pe) pe = (u8*)galloc(32);
    const char* n = getArg<const char*>(c, 0);
    int num = !n ? -1 : !strcasecmp(n, "ip") ? 0 : !strcasecmp(n, "icmp") ? 1 : !strcasecmp(n, "tcp") ? 6 : !strcasecmp(n, "udp") ? 17 : !strcasecmp(n, "ipv6") ? 41 : -1;
    if (num < 0) { t_err = 11004; c->gpr[0] = 0; return; }
    memset(pe, 0, 32); *(u64*)pe = (u64)gstr(n); *(u64*)(pe + 8) = (u64)(pe + 24); *(u16*)(pe + 16) = (u16)num;
    c->gpr[0] = (u64)pe;
  });
  both("closesocket", 3, [](Ctx* c) { c->gpr[0] = (u32)(close((int)getArg<u64>(c, 0)) < 0 ? fail() : 0); });
  both("shutdown", 22, [](Ctx* c) { c->gpr[0] = (u32)(shutdown((int)getArg<u64>(c, 0), (int)getArg<u32>(c, 1)) < 0 ? fail() : 0); });
  both("bind", 2, [](Ctx* c) { u8 a[128]; socklen_t n = std::min<u32>(getArg<u32>(c, 2), 128); sockaddrIn(getArg<u8*>(c, 1), n, a); c->gpr[0] = (u32)(bind((int)getArg<u64>(c, 0), (sockaddr*)a, n) < 0 ? fail() : 0); });
  both("connect", 4, [](Ctx* c) { u8 a[128]; socklen_t n = std::min<u32>(getArg<u32>(c, 2), 128); sockaddrIn(getArg<u8*>(c, 1), n, a); c->gpr[0] = (u32)(connect((int)getArg<u64>(c, 0), (sockaddr*)a, n) < 0 ? fail() : 0); });
  both("listen", 13, [](Ctx* c) { c->gpr[0] = (u32)(listen((int)getArg<u64>(c, 0), (int)getArg<u32>(c, 1)) < 0 ? fail() : 0); });
  both("accept", 1, [](Ctx* c) {
    u8 a[128]; socklen_t n = sizeof a; u8* out = getArg<u8*>(c, 1); int* len = getArg<int*>(c, 2);
    int s = accept((int)getArg<u64>(c, 0), out ? (sockaddr*)a : nullptr, out ? &n : nullptr);
    if (s < 0) { fail(); rlog("accept: %s", strerror(errno)); c->gpr[0] = INVALID; return; }
    if (out) { sockaddrOut(a, n); memcpy(out, a, std::min<socklen_t>(n, len ? *len : n)); if (len) *len = (int)n; }
    c->gpr[0] = (u64)s;
  });
  both("send", 19, [](Ctx* c) { ssize_t r = send((int)getArg<u64>(c, 0), getArg<void*>(c, 1), getArg<u32>(c, 2), (int)(getArg<u32>(c, 3) & 3) | MSG_NOSIGNAL); c->gpr[0] = (u32)(r < 0 ? fail() : (int)r); });
  both("recv", 16, [](Ctx* c) { ssize_t r = recv((int)getArg<u64>(c, 0), getArg<void*>(c, 1), getArg<u32>(c, 2), (int)(getArg<u32>(c, 3) & 3)); c->gpr[0] = (u32)(r < 0 ? fail() : (int)r); });
  both("sendto", 20, [](Ctx* c) { u8 a[128]; socklen_t n = std::min<u32>(getArg<u32>(c, 5), 128); if (n) sockaddrIn(getArg<u8*>(c, 4), n, a); ssize_t r = sendto((int)getArg<u64>(c, 0), getArg<void*>(c, 1), getArg<u32>(c, 2), (int)(getArg<u32>(c, 3) & 3) | MSG_NOSIGNAL, n ? (sockaddr*)a : nullptr, n); c->gpr[0] = (u32)(r < 0 ? fail() : (int)r); });
  both("recvfrom", 17, [](Ctx* c) {
    u8 a[128]; socklen_t n = sizeof a; u8* out = getArg<u8*>(c, 4); int* len = getArg<int*>(c, 5);
    ssize_t r = recvfrom((int)getArg<u64>(c, 0), getArg<void*>(c, 1), getArg<u32>(c, 2), (int)(getArg<u32>(c, 3) & 3), out ? (sockaddr*)a : nullptr, out ? &n : nullptr);
    if (r < 0) { c->gpr[0] = (u32)fail(); return; }
    if (out) { sockaddrOut(a, n); memcpy(out, a, std::min<socklen_t>(n, len ? *len : n)); if (len) *len = (int)n; }
    c->gpr[0] = (u32)(int)r;
  });
  both("getsockname", 6, [](Ctx* c) { u8 a[128]; socklen_t n = sizeof a; int r = getsockname((int)getArg<u64>(c, 0), (sockaddr*)a, &n); if (r < 0) { c->gpr[0] = (u32)fail(); return; } sockaddrOut(a, n); int* len = getArg<int*>(c, 2); memcpy(getArg<u8*>(c, 1), a, std::min<socklen_t>(n, (socklen_t)*len)); *len = (int)n; c->gpr[0] = 0; });
  both("getpeername", 5, [](Ctx* c) { u8 a[128]; socklen_t n = sizeof a; int r = getpeername((int)getArg<u64>(c, 0), (sockaddr*)a, &n); if (r < 0) { c->gpr[0] = (u32)fail(); return; } sockaddrOut(a, n); int* len = getArg<int*>(c, 2); memcpy(getArg<u8*>(c, 1), a, std::min<socklen_t>(n, (socklen_t)*len)); *len = (int)n; c->gpr[0] = 0; });
  both("ioctlsocket", 10, [](Ctx* c) {
    int s = (int)getArg<u64>(c, 0); u32 cmd = getArg<u32>(c, 1); u32* arg = getArg<u32*>(c, 2);
    if (cmd == 0x8004667E) { int fl = fcntl(s, F_GETFL, 0); fcntl(s, F_SETFL, *arg ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK)); c->gpr[0] = 0; }
    else if (cmd == 0x4004667F) { int n = 0; ioctl(s, FIONREAD, &n); *arg = (u32)n; c->gpr[0] = 0; }
    else { t_err = 10022; c->gpr[0] = (u32)-1; }
  });
  auto optName = [](int level, int name, int& L, int& N) -> bool {
    if (level == 0xffff) {
      L = SOL_SOCKET;
      switch (name) { case 4: N = SO_REUSEADDR; return true; case 8: N = SO_KEEPALIVE; return true; case 0x20: N = SO_BROADCAST; return true; case 0x1001: N = SO_SNDBUF; return true; case 0x1002: N = SO_RCVBUF; return true; case 0x1007: N = SO_ERROR; return true; case 0x1008: N = SO_TYPE; return true; default: return false; }
    }
    if (level == 6) { L = IPPROTO_TCP; if (name == 1) { N = TCP_NODELAY; return true; } return false; }
    return false;
  };
  both("setsockopt", 21, [optName](Ctx* c) {
    int L, N; int level = (int)getArg<u32>(c, 1), name = (int)getArg<u32>(c, 2); const void* v = getArg<void*>(c, 3); int len = (int)getArg<u32>(c, 4);
    if (level == 0xffff && (name == 0x1005 || name == 0x1006)) { u32 ms = *(const u32*)v; timeval tv = {(time_t)(ms / 1000), (suseconds_t)(ms % 1000 * 1000)}; setsockopt((int)getArg<u64>(c, 0), SOL_SOCKET, name == 0x1006 ? SO_RCVTIMEO : SO_SNDTIMEO, &tv, sizeof tv); c->gpr[0] = 0; return; }
    if (!optName(level, name, L, N)) { c->gpr[0] = 0; return; }  // unknown options are accepted and ignored
    int r = setsockopt((int)getArg<u64>(c, 0), L, N, v, len);
    if (r < 0) { r = fail(); rlog("setsockopt(socket %llx, %d, %d): %s", (unsigned long long)getArg<u64>(c, 0), level, name, strerror(errno)); }
    c->gpr[0] = (u32)r;
  });
  both("getsockopt", 7, [optName](Ctx* c) {
    int L, N; int level = (int)getArg<u32>(c, 1), name = (int)getArg<u32>(c, 2); void* v = getArg<void*>(c, 3); int* len = getArg<int*>(c, 4);
    if (!optName(level, name, L, N)) { if (v && *len >= 4) *(int*)v = 0; c->gpr[0] = 0; return; }
    socklen_t n = (socklen_t)*len; int r = getsockopt((int)getArg<u64>(c, 0), L, N, v, &n); *len = (int)n;
    if (r == 0 && N == SO_ERROR && L == SOL_SOCKET && *(int*)v) *(int*)v = mapErr(*(int*)v);
    c->gpr[0] = (u32)(r < 0 ? fail() : 0);
  });
  // fd_set on Windows: u32 count, then an array of SOCKET (8 bytes each)
  both("select", 18, [](Ctx* c) {
    u8* sets[3] = {getArg<u8*>(c, 1), getArg<u8*>(c, 2), getArg<u8*>(c, 3)};
    int* tv = getArg<int*>(c, 4);
    std::vector<pollfd> p; std::vector<int> which;
    for (int k = 0; k < 3; k++) if (sets[k]) { u32 n = *(u32*)sets[k]; for (u32 i = 0; i < n; i++) { pollfd f = {(int)((u64*)(sets[k] + 8))[i], (short)(k == 0 ? POLLIN : k == 1 ? POLLOUT : POLLPRI), 0}; p.push_back(f); which.push_back(k); } }
    int ms = tv ? tv[0] * 1000 + tv[1] / 1000 : -1;
    int r = poll(p.data(), p.size(), ms);
    if (r < 0) { c->gpr[0] = (u32)fail(); return; }
    u32 cnt[3] = {0, 0, 0}; int total = 0;
    for (size_t i = 0; i < p.size(); i++) {
      int k = which[i]; short want = k == 0 ? POLLIN : k == 1 ? POLLOUT : POLLPRI;
      if (p[i].revents & (want | POLLHUP | POLLERR)) { ((u64*)(sets[k] + 8))[cnt[k]++] = (u64)p[i].fd; total++; }
    }
    for (int k = 0; k < 3; k++) if (sets[k]) *(u32*)sets[k] = cnt[k];
    c->gpr[0] = (u32)total;
  });
  both("__WSAFDIsSet", 151, [](Ctx* c) { u64 s = getArg<u64>(c, 0); u8* set = getArg<u8*>(c, 1); u32 n = *(u32*)set; int r = 0; for (u32 i = 0; i < n; i++) if (((u64*)(set + 8))[i] == s) r = 1; c->gpr[0] = (u32)r; });
  both("htons", 9, [](Ctx* c) { c->gpr[0] = (u16)htons((u16)getArg<u32>(c, 0)); });
  both("ntohs", 15, [](Ctx* c) { c->gpr[0] = (u16)ntohs((u16)getArg<u32>(c, 0)); });
  both("htonl", 8, [](Ctx* c) { c->gpr[0] = htonl(getArg<u32>(c, 0)); });
  both("ntohl", 14, [](Ctx* c) { c->gpr[0] = ntohl(getArg<u32>(c, 0)); });
  both("inet_addr", 11, [](Ctx* c) { c->gpr[0] = (u32)inet_addr(getArg<const char*>(c, 0)); });
  both("inet_ntoa", 12, [](Ctx* c) { in_addr a; a.s_addr = getArg<u32>(c, 0); c->gpr[0] = (u64)gstr(inet_ntoa(a)); });
  both("gethostname", 57, [](Ctx* c) { const char* n = "komodo"; strncpy(getArg<char*>(c, 0), n, getArg<u32>(c, 1)); c->gpr[0] = 0; });
  both("gethostbyname", 52, [](Ctx* c) {
    static thread_local u8 he[64]; static thread_local u8 addr[4]; static thread_local u64 list[2], aliases[1]; static thread_local char name[256];
    const char* n = getArg<const char*>(c, 0);
    addrinfo hints = {}, *res = nullptr; hints.ai_family = AF_INET;
    if (getaddrinfo(n, nullptr, &hints, &res) || !res) { t_err = 11001; c->gpr[0] = 0; return; }
    memcpy(addr, &((sockaddr_in*)res->ai_addr)->sin_addr, 4); freeaddrinfo(res);
    strncpy(name, n, 255); list[0] = (u64)addr; list[1] = 0; aliases[0] = 0;
    memset(he, 0, 64); *(u64*)he = (u64)name; *(u64*)(he + 8) = (u64)aliases; *(u16*)(he + 16) = 2; *(u16*)(he + 18) = 4; *(u64*)(he + 24) = (u64)list;
    c->gpr[0] = (u64)he;
  });
  // ADDRINFOA: int flags, family, socktype, protocol; size_t addrlen; char* canonname; sockaddr* addr; next.
  // (Linux has addr before canonname.) Each entry is one guest block with its address and name behind it.
  raw("getaddrinfo", [](Ctx* c) {
    const char* node = getArg<const char*>(c, 0); const char* service = getArg<const char*>(c, 1);
    const int* want = getArg<const int*>(c, 2); u8** out = getArg<u8**>(c, 3);
    addrinfo hints = {}, *res = nullptr;
    if (want) { hints.ai_flags = want[0] & 7; hints.ai_family = afOf(want[1]); hints.ai_socktype = want[2]; hints.ai_protocol = want[3]; }
    *out = nullptr;
    int e = getaddrinfo(node, service, &hints, &res);
    if (e) { t_err = e == EAI_NONAME ? 11001 : e == EAI_AGAIN ? 11002 : 11003; rlog("getaddrinfo(%s): %s", node ? node : "", gai_strerror(e)); c->gpr[0] = (u32)t_err; return; }
    u8** link = out;
    for (addrinfo* a = res; a; a = a->ai_next) {
      if (a->ai_family != AF_INET && a->ai_family != AF_INET6) continue;
      size_t an = a->ai_addrlen, nn = a->ai_canonname ? strlen(a->ai_canonname) + 1 : 0;
      u8* g = (u8*)galloc(48 + an + nn);
      memset(g, 0, 48);
      *(int*)(g + 4) = a->ai_family == AF_INET6 ? 23 : a->ai_family; *(int*)(g + 8) = a->ai_socktype; *(int*)(g + 12) = a->ai_protocol; *(u64*)(g + 16) = an;
      memcpy(g + 48, a->ai_addr, an); sockaddrOut(g + 48, (socklen_t)an); *(u64*)(g + 32) = (u64)(g + 48);
      if (nn) { memcpy(g + 48 + an, a->ai_canonname, nn); *(u64*)(g + 24) = (u64)(g + 48 + an); }
      *link = g; link = (u8**)(g + 40);
    }
    freeaddrinfo(res);
    c->gpr[0] = 0;
  });
  raw("freeaddrinfo", [](Ctx* c) {
    for (u8* g = getArg<u8*>(c, 0); g;) { u8* next = *(u8**)(g + 40); gfree(g); g = next; }
  });
  raw("WSACreateEvent", [](Ctx* c) { std::lock_guard<std::mutex> l(g_em); u64 h = g_nextEvent; g_nextEvent += 4; g_events[h] = {}; c->gpr[0] = h; });
  raw("WSACloseEvent", [](Ctx* c) { std::lock_guard<std::mutex> l(g_em); c->gpr[0] = (u32)g_events.erase(getArg<u64>(c, 0)); });
  raw("WSASetEvent", [](Ctx* c) { std::lock_guard<std::mutex> l(g_em); auto it = g_events.find(getArg<u64>(c, 0)); if (it != g_events.end()) it->second.set = true; c->gpr[0] = it != g_events.end(); });
  raw("WSAResetEvent", [](Ctx* c) { std::lock_guard<std::mutex> l(g_em); auto it = g_events.find(getArg<u64>(c, 0)); if (it != g_events.end()) it->second.set = false; c->gpr[0] = it != g_events.end(); });
  raw("WSAEventSelect", [](Ctx* c) {
    int s = (int)getArg<u64>(c, 0); u64 h = getArg<u64>(c, 1); u32 mask = getArg<u32>(c, 2);
    int fl = fcntl(s, F_GETFL, 0);
    if (fl < 0) { c->gpr[0] = (u32)fail(); return; }
    if (mask) fcntl(s, F_SETFL, fl | O_NONBLOCK);  // as on Windows; the caller switches it back with ioctlsocket
    std::lock_guard<std::mutex> l(g_em);
    auto it = g_events.find(h);
    if (it != g_events.end()) { it->second.fd = mask ? s : -1; it->second.mask = mask; }
    else if (mask) { t_err = 10022; c->gpr[0] = (u32)-1; return; }
    c->gpr[0] = 0;
  });
  // (count, events, waitAll, ms, alertable). APCs are not delivered.
  raw("WSAWaitForMultipleEvents", [](Ctx* c) {
    u32 n = getArg<u32>(c, 0); const u64* hs = getArg<const u64*>(c, 1); bool all = getArg<int>(c, 2) != 0; u32 ms = getArg<u32>(c, 3);
    timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
      u32 ready = 0, first = 0;
      {
        std::lock_guard<std::mutex> l(g_em);
        for (u32 i = n; i-- > 0;) {
          auto it = g_events.find(hs[i]);
          if (it == g_events.end()) { t_err = 6; c->gpr[0] = 0xFFFFFFFFu; return; }
          if (eventReady(it->second)) { ready++; first = i; }
        }
      }
      if (all ? ready == n : ready > 0) { c->gpr[0] = all ? 0 : first; return; }
      clock_gettime(CLOCK_MONOTONIC, &t);
      if (ms != 0xFFFFFFFFu && (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000 >= (long)ms) { c->gpr[0] = 0x102; return; }
      usleep(2000);
    }
  });
  // WSANETWORKEVENTS: long lNetworkEvents; int iErrorCode[10], indexed by the FD_* bit number
  raw("WSAEnumNetworkEvents", [](Ctx* c) {
    int s = (int)getArg<u64>(c, 0); u64 h = getArg<u64>(c, 1); int* out = getArg<int*>(c, 2);
    u32 mask = 0;
    { std::lock_guard<std::mutex> l(g_em); for (auto& e : g_events) if (e.second.fd == s) mask = e.second.mask; auto it = g_events.find(h); if (it != g_events.end()) it->second.set = false; }
    pollfd p = {s, pollFor(mask), 0};
    if (poll(&p, 1, 0) < 0 || (p.revents & POLLNVAL)) { t_err = 10038; c->gpr[0] = (u32)-1; return; }
    memset(out, 0, 44);
    if (p.revents & POLLIN) out[0] |= mask & 0x09;
    if (p.revents & (POLLOUT | POLLERR)) out[0] |= mask & 0x12;
    if (p.revents & (POLLRDHUP | POLLHUP)) out[0] |= mask & 0x20;
    if ((out[0] & 0x10) && (p.revents & POLLERR)) { int e = 0; socklen_t n = sizeof e; getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &n); if (e) out[1 + 4] = mapErr(e); }
    c->gpr[0] = 0;
  });
  both("WSAStartup", 115, [](Ctx* c) { u16 v = (u16)getArg<u32>(c, 0); u8* d = getArg<u8*>(c, 1); memset(d, 0, 408); *(u16*)d = v; *(u16*)(d + 2) = 0x202; c->gpr[0] = 0; });
  both("WSACleanup", 116, [](Ctx* c) { c->gpr[0] = 0; });
  both("WSAGetLastError", 111, [](Ctx* c) { c->gpr[0] = (u32)t_err; });
  both("WSASetLastError", 112, [](Ctx* c) { t_err = (int)getArg<u32>(c, 0); });
}
