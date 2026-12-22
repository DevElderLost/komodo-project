// GL ES 3.2 entry points, loaded by name so the same code runs on the PC test host and on Android
#pragma once
#define GL_GLES_PROTOTYPES 0
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#define GLFN(X) X(ACTIVETEXTURE, ActiveTexture) X(ATTACHSHADER, AttachShader) X(BINDBUFFER, BindBuffer) X(BINDBUFFERRANGE, BindBufferRange) X(BINDFRAMEBUFFER, BindFramebuffer) X(BINDSAMPLER, BindSampler) X(BINDTEXTURE, BindTexture) \
 X(BINDVERTEXARRAY, BindVertexArray) X(BINDVERTEXBUFFER, BindVertexBuffer) X(BLENDCOLOR, BlendColor) X(BLENDEQUATIONSEPARATEI, BlendEquationSeparatei) X(BLENDFUNCSEPARATEI, BlendFuncSeparatei) X(BLITFRAMEBUFFER, BlitFramebuffer) \
 X(BUFFERDATA, BufferData) X(BUFFERSUBDATA, BufferSubData) X(CHECKFRAMEBUFFERSTATUS, CheckFramebufferStatus) X(CLEARBUFFERFI, ClearBufferfi) X(CLEARBUFFERFV, ClearBufferfv) X(CLEARBUFFERIV, ClearBufferiv) X(CLIENTWAITSYNC, ClientWaitSync) \
 X(COLORMASKI, ColorMaski) X(COMPILESHADER, CompileShader) X(COMPRESSEDTEXSUBIMAGE2D, CompressedTexSubImage2D) X(COMPRESSEDTEXSUBIMAGE3D, CompressedTexSubImage3D) X(COPYBUFFERSUBDATA, CopyBufferSubData) X(COPYIMAGESUBDATA, CopyImageSubData) \
 X(CREATEPROGRAM, CreateProgram) X(CREATESHADER, CreateShader) X(CULLFACE, CullFace) X(DELETEBUFFERS, DeleteBuffers) X(DELETEFRAMEBUFFERS, DeleteFramebuffers) X(DELETEPROGRAM, DeleteProgram) X(DELETESAMPLERS, DeleteSamplers) X(DELETESHADER, DeleteShader) \
 X(DELETESYNC, DeleteSync) X(DELETETEXTURES, DeleteTextures) X(DELETEVERTEXARRAYS, DeleteVertexArrays) X(DEPTHFUNC, DepthFunc) X(DEPTHMASK, DepthMask) X(DEPTHRANGEF, DepthRangef) X(DISABLE, Disable) X(DISABLEI, Disablei) \
 X(DRAWARRAYSINSTANCED, DrawArraysInstanced) X(DISPATCHCOMPUTE, DispatchCompute) X(MEMORYBARRIER, MemoryBarrier) X(UNIFORM1I, Uniform1i) X(GETUNIFORMLOCATION, GetUniformLocation) X(DRAWBUFFERS, DrawBuffers) X(DRAWELEMENTSINSTANCEDBASEVERTEX, DrawElementsInstancedBaseVertex) X(ENABLE, Enable) X(ENABLEI, Enablei) X(ENABLEVERTEXATTRIBARRAY, EnableVertexAttribArray) \
 X(FENCESYNC, FenceSync) X(FRAMEBUFFERTEXTURE2D, FramebufferTexture2D) X(FRAMEBUFFERTEXTURELAYER, FramebufferTextureLayer) X(FRONTFACE, FrontFace) X(GENBUFFERS, GenBuffers) X(GENFRAMEBUFFERS, GenFramebuffers) X(GENSAMPLERS, GenSamplers) \
 X(GENTEXTURES, GenTextures) X(GENVERTEXARRAYS, GenVertexArrays) X(GENERATEMIPMAP, GenerateMipmap) X(GETBUFFERPARAMETERIV, GetBufferParameteriv) X(ISBUFFER, IsBuffer) X(GETERROR, GetError) X(GETINTEGERV, GetIntegerv) X(GETPROGRAMINFOLOG, GetProgramInfoLog) X(GETPROGRAMIV, GetProgramiv) \
 X(GETSHADERINFOLOG, GetShaderInfoLog) X(GETSHADERIV, GetShaderiv) X(GETSTRING, GetString) X(GETSTRINGI, GetStringi) X(LINKPROGRAM, LinkProgram) X(MAPBUFFERRANGE, MapBufferRange) X(PIXELSTOREI, PixelStorei) X(POLYGONOFFSET, PolygonOffset) \
 X(READBUFFER, ReadBuffer) X(READPIXELS, ReadPixels) X(SAMPLERPARAMETERF, SamplerParameterf) X(SAMPLERPARAMETERFV, SamplerParameterfv) X(SAMPLERPARAMETERI, SamplerParameteri) X(SCISSOR, Scissor) X(SHADERSOURCE, ShaderSource) \
 X(STENCILFUNCSEPARATE, StencilFuncSeparate) X(STENCILMASK, StencilMask) X(STENCILOPSEPARATE, StencilOpSeparate) X(TEXPARAMETERI, TexParameteri) X(TEXSTORAGE2D, TexStorage2D) X(TEXSTORAGE2DMULTISAMPLE, TexStorage2DMultisample) \
 X(TEXSTORAGE3D, TexStorage3D) X(TEXSUBIMAGE2D, TexSubImage2D) X(TEXSUBIMAGE3D, TexSubImage3D) X(UNMAPBUFFER, UnmapBuffer) X(USEPROGRAM, UseProgram) X(VERTEXATTRIBBINDING, VertexAttribBinding) X(VERTEXATTRIBFORMAT, VertexAttribFormat) \
 X(VERTEXATTRIBIFORMAT, VertexAttribIFormat) X(VERTEXBINDINGDIVISOR, VertexBindingDivisor) X(VIEWPORT, Viewport)
#define X(P, n) extern PFNGL##P##PROC gl##n;
GLFN(X)
#undef X
extern PFNGLBUFFERSTORAGEEXTPROC glBufferStorageEXT;
extern PFNGLTEXTUREVIEWOESPROC glTextureViewOES;
// host layer
void* glh_proc(const char* name);
bool glh_open(void* window);    // creates the context and makes it current on the calling (GL) thread
void glh_size(int& w, int& h);  // size of the window to draw to
void glh_swap();
