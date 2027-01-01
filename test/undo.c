/* undo, redo, flood fill and the packed cells against plain copies: cc -Iapp... (run by test/undo.sh) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define PLAT_HOST
#define HASH 1
static unsigned char a[400][57600], ref[57600];
int main(void)
{
    static const int S[] = {16, 24, 60, 240};
    for (int it = 0; it < 60; it++) {
        n = (uint32_t)S[it & 3];
        for (uint32_t i = 0; i < n * n; i++) px[i] = (uint8_t)(rand() % (it & 4 ? 2 : 244));
        log_clear();
        int k = 0;
        memcpy(a[0], px, n * n);
        for (; k < 60;) {
            stroke();
            int y = rand() % (int)n, x = rand() % (int)n, l = rand() % 40, v = rand() % 244;
            if (rand() % 6) for (int j = 0; j < 9; j++) put_run(y + j - 4, x - l, x + l, (uint32_t)v);
            else {                                 /* the flood, against a slow fill */
                uint8_t old = px[y * (int)n + x]; int more = old != v, N = (int)n;
                memcpy(ref, px, n * n);
                if (more) ref[y * N + x] = 254;
                while (more) { more = 0;
                    for (int i = 0; i < N * N; i++) if (ref[i] == old && ((i % N && ref[i-1] == 254) || (i % N < N-1 && ref[i+1] == 254) || (i >= N && ref[i-N] == 254) || (i < N*N-N && ref[i+N] == 254))) ref[i] = 254, more = 1;
                    for (int i = N * N - 1; i >= 0; i--) if (ref[i] == old && ((i % N && ref[i-1] == 254) || (i % N < N-1 && ref[i+1] == 254) || (i >= N && ref[i-N] == 254) || (i < N*N-N && ref[i+N] == 254))) ref[i] = 254, more = 1;
                }
                for (int i = 0; i < N * N; i++) if (ref[i] == 254) ref[i] = (uint8_t)v;
                flood((uint32_t)x, (uint32_t)y, (uint8_t)v);
                if (memcmp(ref, px, n * n)) { puts("FAIL flood"); return 1; }
            }
            if (stroke_lost) { k = 0; if (undo()) { puts("FAIL lost"); return 1; } memcpy(a[0], px, n * n); log_clear(); continue; }
            if (memcmp(a[k], px, n * n)) memcpy(a[++k], px, n * n);
        }
        int u = 0;
        while (undo()) { u++; if (memcmp(a[k - u], px, n * n)) { printf("FAIL undo %d\n", u); return 1; } }
        int r = u;
        while (redo()) { r--; if (memcmp(a[k - r], px, n * n)) { printf("FAIL redo\n"); return 1; } }
        if (r || !u) { printf("FAIL count %d %d\n", r, u); return 1; }
    }
    puts("ok undo, redo, flood");
    return 0;
}
