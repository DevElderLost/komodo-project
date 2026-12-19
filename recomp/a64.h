// Minimal ARM64 assembler used by the translator.
#pragma once
#include <cstdint>
#include <vector>
enum Cond { EQ,NE,CS,CC,MI,PL,VS,VC,HI,LS,GE,LT,GT,LE,AL };
static inline int inv(int c){ return c^1; }
void a64_range();
struct Asm {
  std::vector<uint32_t> c; bool clob=false; // clob: NZCV was written
  size_t pos() const { return c.size(); }
  void w(uint32_t x){ c.push_back(x); }
  static uint32_t R(int m,int n,int d){ return uint32_t(m&31)<<16|uint32_t(n&31)<<5|uint32_t(d&31); }
  // --- integer
  void addsub(int sf,int sub,int S,int d,int n,int m,int sh=0,int amt=0){ if(S)clob=true; w(uint32_t(sf)<<31|uint32_t(sub)<<30|uint32_t(S)<<29|0x0B000000u|sh<<22|amt<<10|R(m,n,d)); }
  void addsubi(int sf,int sub,int S,int d,int n,uint32_t i12,int sh=0){ if(S)clob=true; w(uint32_t(sf)<<31|uint32_t(sub)<<30|uint32_t(S)<<29|0x11000000u|sh<<22|i12<<10|R(0,n,d)); }
  void logic(int sf,int opc,int d,int n,int m,int sh=0,int amt=0,int N=0){ if(opc==3)clob=true; w(uint32_t(sf)<<31|uint32_t(opc)<<29|0x0A000000u|sh<<22|N<<21|amt<<10|R(m,n,d)); }
  void mov(int sf,int d,int m){ logic(sf,1,d,31,m); }
  static bool bitmask(uint64_t v,int sf,uint32_t&out){
    if(!sf){ v&=0xffffffffu; v|=v<<32; }
    if(v==0||v==~0ull) return false;
    for(int e=2;e<=64;e*=2){
      uint64_t m=e==64?~0ull:(1ull<<e)-1, p=v&m; bool ok=true;
      for(int i=e;i<64;i+=e) if(((v>>i)&m)!=p){ok=false;break;}
      if(!ok) continue;
      int ones=0; for(int i=0;i<e;i++) ones+=(p>>i)&1;
      uint64_t run=ones==64?~0ull:(1ull<<ones)-1;
      for(int r=0;r<e;r++){ uint64_t x=r?((run>>r)|(run<<(e-r)))&m:run; if(x==p){
        uint32_t N=e==64, s=(N?0:((~(uint32_t)(e*2-1))&0x3f))|(ones-1); out=N<<22|uint32_t(r)<<16|(s&0x3f)<<10; return true; } }
      return false;
    }
    return false;
  }
  bool logici(int sf,int opc,int d,int n,uint64_t v){ uint32_t e; if(!bitmask(v,sf,e)) return false; if(opc==3)clob=true; w(uint32_t(sf)<<31|uint32_t(opc)<<29|0x12000000u|e|R(0,n,d)); return true; }
  void movi(int sf,int d,uint64_t v){
    if(!sf) v&=0xffffffffu;
    int n=sf?4:2, z=0,f=0; for(int i=0;i<n;i++){ uint32_t h=(v>>(16*i))&0xffff; z+=h==0; f+=h==0xffff; }
    uint32_t e; if(z<n-1&&f<n-1&&bitmask(v,sf,e)){ w(uint32_t(sf)<<31|0x32000000u|e|R(0,31,d)); return; }
    bool neg=f>z; bool first=true;
    for(int i=0;i<n;i++){ uint32_t h=(v>>(16*i))&0xffff; if(h==(neg?0xffffu:0u)) continue;
      uint32_t s=uint32_t(sf)<<31|i<<21;
      if(first) w(s|(neg?0x12800000u|((~h)&0xffff)<<5:0x52800000u|h<<5)|d); else w(s|0x72800000u|h<<5|d); first=false; }
    if(first) w(uint32_t(sf)<<31|(neg?0x12800000u:0x52800000u)|d);
  }
  void bfm(int sf,int opc,int d,int n,int r,int s){ w(uint32_t(sf)<<31|uint32_t(opc)<<29|0x13000000u|sf<<22|r<<16|s<<10|R(0,n,d)); } // opc 0 s,1 bf,2 u
  void ubfx(int sf,int d,int n,int lsb,int wd){ bfm(sf,2,d,n,lsb,lsb+wd-1); }
  void sbfx(int sf,int d,int n,int lsb,int wd){ bfm(sf,0,d,n,lsb,lsb+wd-1); }
  void bfi(int sf,int d,int n,int lsb,int wd){ int b=sf?64:32; bfm(sf,1,d,n,(b-lsb)%b,wd-1); }
  void lsl(int sf,int d,int n,int k){ int b=sf?64:32; if(!k) mov(sf,d,n); else bfm(sf,2,d,n,b-k,b-1-k); }
  void lsr(int sf,int d,int n,int k){ bfm(sf,2,d,n,k,sf?63:31); }
  void asr(int sf,int d,int n,int k){ bfm(sf,0,d,n,k,sf?63:31); }
  void extr(int sf,int d,int n,int m,int k){ w(uint32_t(sf)<<31|0x13800000u|sf<<22|k<<10|R(m,n,d)); }
  void r2(int sf,uint32_t op,int d,int n,int m){ w(uint32_t(sf)<<31|0x1AC00000u|op|R(m,n,d)); } // lslv 2000 lsrv 2400 asrv 2800 rorv 2C00 udiv 800 sdiv C00
  void madd(int sf,int sub,int d,int n,int m,int a){ w(uint32_t(sf)<<31|0x1B000000u|sub<<15|a<<10|R(m,n,d)); }
  void x3(uint32_t op,int d,int n,int m=0){ w(op|R(m,n,d)); }
  void csel(int sf,int d,int n,int m,int cd){ w(uint32_t(sf)<<31|0x1A800000u|cd<<12|R(m,n,d)); }
  void cset(int d,int cd){ w(0x1A800400u|inv(cd)<<12|R(31,31,d)); }
  void mrs(int t){ w(0xD53B4200u|t); } void msr(int t){ clob=true; w(0xD51B4200u|t); }
  void adcs(int sf,int sub,int S,int d,int n,int m){ if(S)clob=true; w(uint32_t(sf)<<31|uint32_t(sub)<<30|uint32_t(S)<<29|0x1A000000u|R(m,n,d)); }
  // --- memory. sz=log2 bytes, 4 = q register. fp selects vector file. opc 0 store 1 load 2/3 signed load
  static uint32_t lsbase(int sz,int fp,int opc){ if(fp&&sz==4) return 0x04000000u|uint32_t(opc?3:2)<<22; return uint32_t(sz)<<30|uint32_t(fp)<<26|uint32_t(opc)<<22; }
  void lsu(int sz,int fp,int opc,int t,int n,uint32_t off){ w(0x39000000u|lsbase(sz,fp,opc)|(off>>sz)<<10|R(0,n,t)); }
  void lsi(int sz,int fp,int opc,int t,int n,int off,int mode=0){ w(0x38000000u|lsbase(sz,fp,opc)|uint32_t(off&0x1ff)<<12|mode<<10|R(0,n,t)); } // mode 1 post 3 pre
  void lsr_(int sz,int fp,int opc,int t,int n,int m,int S){ w(0x38206800u|lsbase(sz,fp,opc)|S<<12|R(m,n,t)); }
  void stpx(int a,int b,int n,int off,int load=0){ w((load?0xA9400000u:0xA9000000u)|uint32_t((off/8)&0x7f)<<15|b<<10|R(0,n,a)); }
  void stpq(int a,int b,int n,int off,int load=0){ w((load?0xAD400000u:0xAD000000u)|uint32_t((off/16)&0x7f)<<15|b<<10|R(0,n,a)); }
  void ldxr(int sz,int t,int n){ w(uint32_t(sz)<<30|0x085FFC00u|R(0,n,t)); }
  void stxr(int sz,int s,int t,int n){ w(uint32_t(sz)<<30|0x0800FC00u|R(s,n,t)); }
  // --- branches (targets patched later)
  void patch(size_t at,size_t to){ int64_t d=(int64_t)to-(int64_t)at; uint32_t&i=c[at];
    if((i&0x7C000000u)==0x14000000u) i=(i&0xFC000000u)|uint32_t(d&0x3ffffff);
    else { if(d<-(1<<18)||d>=(1<<18)) a64_range(); i=(i&~(0x7ffffu<<5))|uint32_t(d&0x7ffff)<<5; } }
  size_t bc(int cd){ w(0x54000000u|cd); return pos()-1; }
  size_t b(){ w(0x14000000u); return pos()-1; }
  size_t bl(){ w(0x94000000u); return pos()-1; }
  size_t cbz(int sf,int nz,int t){ w(uint32_t(sf)<<31|0x34000000u|nz<<24|t); return pos()-1; }
  void here(size_t at){ patch(at,pos()); }
  // --- vector
  void v3(uint32_t op,int d,int n,int m=0){ w(op|R(m,n,d)); }
  void ins(int sz,int d,int di,int n,int si){ w(0x6E000400u|uint32_t((di*2+1)<<sz)<<16|uint32_t(si<<sz)<<11|R(0,n,d)); }
  void insg(int sz,int d,int di,int n){ w(0x4E001C00u|uint32_t((di*2+1)<<sz)<<16|R(0,n,d)); }
  void umov(int sz,int d,int n,int si){ w(0x0E003C00u|(sz==3?1u<<30:0)|uint32_t((si*2+1)<<sz)<<16|R(0,n,d)); }
  void dupe(int sz,int d,int n,int si){ w(0x4E000400u|uint32_t((si*2+1)<<sz)<<16|R(0,n,d)); }
  void vmov(int d,int n){ if(d!=n) v3(0x4EA01C00u,d,n,n); }
  void vzero(int d){ w(0x6F00E400u|d); }
  void fcmp(int dbl,int n,int m){ clob=true; w(0x1E202000u|dbl<<22|R(m,n,0)); }
  void fcsel(int dbl,int d,int n,int m,int cd){ w(0x1E200C00u|dbl<<22|cd<<12|R(m,n,d)); }
};
