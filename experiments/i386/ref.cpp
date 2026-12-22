/* The same run over the public 1.0 source, compiled natively: the reference for run10.c */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <OpenGL/gl.h>
#include "nat/game.h"
#include "nat/sphere.h"
#include "nat/torus.h"
#include "nat/lathe.h"
#include "nat/explicit.h"
#include "nat/implicit.h"
#include "nat/random.h"
static game *g; static playfield *p; static starfield *s;
static void e_init(const char *lv) { sgrand(12345); g = new simplegame; s = new starfield;
#define L(c) if (!strcmp(lv, #c)) p = new c;
 L(sphere) L(normtorus) L(thicktorus) L(thintorus) L(softcube) L(para) L(sphericon) L(barrel) L(bread) L(spool) L(peanut) L(ltop) L(bowl) L(moebius) L(spikeball) L(fortress) L(metacage) L(tritorus) L(trefoil) L(chair)
 g->camera_mode = 2; }
static void e_prepare(int d, int l) { p->prepare(d, l); }
static void e_stars(int n) { s->set_num(n, 4); s->set_speed(n, 4); }
static void e_setup() { g->setup(p); }
static void e_len(double l) { ((wormgame *)g)->w.len = l; }
static void e_live(double dt, uint8_t *k) { g->live(dt, (bool *)k); s->live(dt); }
static void e_draw() { s->draw(g->cam.position()); g->draw(); }
static int e_over() { return g->over(); }
static int e_score() { return g->score; }
static void e_end(int) {}
#include "drive.h"
static const uint8_t *vp, *cp; static int vs, cs;
void g_n() { glcalls++; }
void g_v3(float a, float b, float c) { float v[3] = {a,b,c}; glcalls++; verts++; h(v, 12); }
void g_c3(float a, float b, float c) { float v[3] = {a,b,c}; glcalls++; h(v, 12); }
void g_vp(int, int st, const void *q) { glcalls++; vp = (const uint8_t *)q; vs = st; }
void g_cp(int, int st, const void *q) { glcalls++; cp = (const uint8_t *)q; cs = st; }
void g_da(int f, int n) { glcalls++; verts += n; if (hashing) for (int i = f; i < f + n; i++) { h(vp + i * vs, 12); h(cp + i * cs, 3); } }
void g_de(int n, const void *q) { glcalls++; h(q, n * 4); }
