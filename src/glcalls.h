#pragma once
#include <stdint.h>

struct gl_command { uint32_t op, pad; uint64_t data[16]; };
struct gl_Begin { uint32_t a0; };
struct gl_BlendFunc { uint32_t a0; uint32_t a1; };
struct gl_Clear { uint32_t a0; };
struct gl_ClearColor { float a0; float a1; float a2; float a3; };
struct gl_Color3f { float a0; float a1; float a2; };
struct gl_ColorPointer { int32_t a0; uint32_t a1; int32_t a2; const void * a3; };
struct gl_Disable { uint32_t a0; };
struct gl_DisableClientState { uint32_t a0; };
struct gl_DrawArrays { uint32_t a0; int32_t a1; int32_t a2; };
struct gl_DrawElements { uint32_t a0; int32_t a1; uint32_t a2; const void * a3; };
struct gl_Enable { uint32_t a0; };
struct gl_EnableClientState { uint32_t a0; };
struct gl_End { char unused; };
struct gl_LoadIdentity { char unused; };
struct gl_MatrixMode { uint32_t a0; };
struct gl_MultMatrixd { const void * a0; };
struct gl_PopMatrix { char unused; };
struct gl_PushMatrix { char unused; };
struct gl_Scalef { float a0; float a1; float a2; };
struct gl_Translatef { float a0; float a1; float a2; };
struct gl_Vertex2f { float a0; float a1; };
struct gl_Vertex3f { float a0; float a1; float a2; };
struct gl_VertexPointer { int32_t a0; uint32_t a1; int32_t a2; const void * a3; };
struct gl_Viewport { int32_t a0; int32_t a1; int32_t a2; int32_t a3; };
/* textures and state; the calls that use memory of the caller are run at once */
struct gl_BindTexture { uint32_t a0; uint32_t a1; };
struct gl_TexCoord2f { float a0; float a1; };
struct gl_TexEnvi { uint32_t a0; uint32_t a1; int32_t a2; };
struct gl_TexParameteri { uint32_t a0; uint32_t a1; int32_t a2; };
struct gl_PixelStorei { uint32_t a0; int32_t a1; };
struct gl_Rotatef { float a0; float a1; float a2; float a3; };
struct gl_Flush { char unused; };
struct gl_PushClientAttrib { uint32_t a0; };
struct gl_PopClientAttrib { char unused; };
struct gl_GenTextures { int32_t a0; void * a1; };
struct gl_DeleteTextures { int32_t a0; const void * a1; };
struct gl_GetIntegerv { uint32_t a0; void * a1; };
struct gl_ReadPixels { int32_t a0; int32_t a1; int32_t a2; int32_t a3; uint32_t a4; uint32_t a5; void * a6; };
struct gl_TexImage2D { uint32_t a0; int32_t a1; int32_t a2; int32_t a3; int32_t a4; int32_t a5; uint32_t a6; uint32_t a7; const void * a8; };
struct gl_uBuild2DMipmaps { uint32_t a0; int32_t a1; int32_t a2; int32_t a3; uint32_t a4; uint32_t a5; const void * a6; };
