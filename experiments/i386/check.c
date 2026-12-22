#include "x86i.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <string.h>
uint32_t x86_length(uint32_t);
int main(int c, char **v) { static uint8_t f[1<<20]; FILE *q = fopen(v[1], "rb"); fread(f, 1, sizeof f, q); mem = calloc(1, 0x40000); memcpy(mem + 0x1000, f, 0x20000); x86_init(0x1000, 0x28000);
  static uint32_t a[40000]; int n = 0, bad = 0; while (scanf("%x", &a[n]) == 1) n++;
  for (int i = 0; i + 1 < n;) { fflush(stdout); int p[2]; pipe(p); if (!fork()) { for (; i + 1 < n; i++) { write(p[1], &i, 4); uint32_t l = x86_length(a[i]); if (a[i + 1] - a[i] != l && a[i + 1] - a[i] < 16) printf("length %x: %u, objdump %u\n", a[i], l, a[i + 1] - a[i]); } fflush(stdout); _exit(0); }
    close(p[1]); int k, last = i; while (read(p[0], &k, 4) == 4) last = k; close(p[0]); int st; wait(&st); if (!st) break; bad++; i = last + 1; }
  printf("%d instructions, %d not decoded\n", n, bad); }
