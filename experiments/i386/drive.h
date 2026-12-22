/* One level, played by a fixed key script. ENGINE supplies: e_init(level), e_prepare(detail,look), e_stars(n), e_live(dt,keys), e_draw(), e_over(), e_setup(), e_score(), e_len(l) */
#include <time.h>
static const char *const LEVELS[] = { "sphere","normtorus","thicktorus","thintorus","softcube","para","sphericon","barrel","bread","spool","peanut","ltop","bowl","moebius","spikeball","fortress","metacage","tritorus","trefoil","chair" };
static uint64_t hash; static int hashing; static long glcalls, verts;
static void h(const void *p, size_t n) { const uint8_t *b = (const uint8_t *)p; if (hashing) while (n--) hash = (hash ^ *b++) * 0x100000001b3ull; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static int cmpd(const void *a, const void *b) { double x = *(double *)a, y = *(double *)b; return (x > y) - (x < y); }
int main(int argc, char **argv) {
    int lv = atoi(argv[1]), detail = atoi(argv[2]), look = atoi(argv[3]), stars = atoi(argv[4]), frames = atoi(argv[5]); double len = atof(argv[6]); hashing = atoi(argv[7]);
    static double t[20000]; hash = 0xcbf29ce484222325ull;
    double a = now(); e_init(LEVELS[lv]); double b = now(); e_prepare(detail, look); double c = now(); e_stars(stars); e_setup(); if (len > 0) e_len(len);
    int deaths = 0; uint8_t keys[4] = {0};
    for (int i = 0; i < frames; i++) {
        double s = now(); keys[0] = i % 100 < 30; keys[1] = i % 100 >= 50 && i % 100 < 85; keys[2] = i % 300 > 250; keys[3] = 0;
        e_live(1 / 60.0, keys); e_draw(); int over = e_over(); t[i] = now() - s;
        if (over) { deaths++; e_setup(); if (len > 0) e_len(len); }
    }
    int score = e_score(); qsort(t, frames, sizeof *t, cmpd); double sum = 0; for (int i = 0; i < frames; i++) sum += t[i];
    printf("%-10s d%d l%d s%d prepare %7.1f ms  frame mean %6.3f p50 %6.3f p99 %6.3f max %6.3f ms  verts/f %5ld glcalls/f %4ld score %d deaths %d hash %016llx", LEVELS[lv], detail, look, stars, c - b, sum / frames, t[frames / 2], t[frames * 99 / 100], t[frames - 1], verts / frames, glcalls / frames, score, deaths, (unsigned long long)hash);
    e_end(frames); printf("\n"); return 0;
}
