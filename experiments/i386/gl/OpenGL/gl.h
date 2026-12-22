#pragma once
#include <stdint.h>
#define GL_FLOAT 1
#define GL_UNSIGNED_BYTE 2
#define GL_UNSIGNED_INT 3
enum { GL_LINE_SMOOTH = 10, GL_VERTEX_ARRAY, GL_COLOR_ARRAY, GL_LINES, GL_POINTS, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP, GL_TRIANGLE_FAN, GL_QUADS, GL_QUAD_STRIP, GL_LINE_LOOP };
extern "C" { void g_v3(float,float,float); void g_c3(float,float,float); void g_vp(int,int,const void*); void g_cp(int,int,const void*); void g_da(int,int); void g_de(int,const void*); void g_n(void); }
typedef unsigned GLuint; typedef float GLfloat;
#define GL_MODELVIEW 40
#define GL_COMPILE 41
#define glVertex3f g_v3
#define glColor3f g_c3
#define glVertexPointer(n,t,s,p) g_vp(n,s,p)
#define glColorPointer(n,t,s,p) g_cp(n,s,p)
#define glDrawArrays(m,f,n) g_da(f,n)
#define glDrawElements(m,n,t,p) g_de(n,p)
#define glEnable(x) g_n()
#define glDisable(x) g_n()
#define glEnableClientState(x) g_n()
#define glDisableClientState(x) g_n()
#define glLockArraysEXT(a,b) g_n()
#define glUnlockArraysEXT() g_n()
#define glBegin(x) g_n()
#define glEnd() g_n()
#define glPushMatrix() g_n()
#define glPopMatrix() g_n()
#define glTranslatef(a,b,c) g_n()
#define glScalef(a,b,c) g_n()
#define glMatrixMode(x) g_n()
#define glMultMatrixd(a) g_n()
