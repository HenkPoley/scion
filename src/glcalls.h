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
