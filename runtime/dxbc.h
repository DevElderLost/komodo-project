// D3D11 shader bytecode -> GLSL ES 3.20
#pragma once
#include <cstdint>
#include <string>
#include <vector>
struct DxSig { std::string name; uint32_t index, sysval, type, reg; uint8_t mask; };  // type 1 uint, 2 int, 3 float
struct DxShader {
  int stage = 0;                                  // 0 pixel, 1 vertex, 2 compute
  std::vector<DxSig> in, out;
  struct Cb { int slot, size; }; std::vector<Cb> cbs;       // size in vec4; GL binding = stage * 16 + slot
  struct Tex { int t, s, unit, dim; bool cmp; }; std::vector<Tex> tex;   // texture slot + sampler slot pairs, GL unit = stage * 16 + index
  struct Ssbo { int slot, stride; bool write; int bind; }; std::vector<Ssbo> bufs;        // raw (stride 0) and structured buffers of compute shaders; view offset in uints: uniform off<bind>
  std::string glsl, err, tag;
};
bool dxbc_translate(const uint8_t* d, size_t n, DxShader& o);
