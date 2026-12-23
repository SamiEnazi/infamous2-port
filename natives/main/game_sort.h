/* The game's qsort (0x629138 -> 0x628B4C) as a C++ template, shared by the PC code that sorts what the game sorted
 * (physics_step.cpp's bodies, pair_solver.cpp's islands): the same comparisons in the same order, so equal elements
 * end where the game's sort puts them. engine/libs/game/inf2_dlogic.c has the same algorithm for its draw-item sort. */
#pragma once
#include <stdint.h>
#include <string.h>

namespace game {

/* ---- the game's qsort (0x628B4C: introsort, Bentley-McIlroy 3-way partition, median of 9, insertion sort at
 * <= 32, heap sort when the depth budget runs out), as engine/libs/game/inf2_dlogic.c has it: the same comparisons in
 * the same order, so equal elements end where the game's sort puts them. ---- */
template <class T, class Cmp> struct GameSort {
    T* A;
    Cmp cmp;
    void swap2(int32_t i, int32_t j) { const T t = A[i]; A[i] = A[j]; A[j] = t; }                   /* 0x6285E4 */
    void swap3(int32_t a, int32_t b, int32_t c) { const T t = A[a]; A[a] = A[c]; A[c] = A[b]; A[b] = t; }  /* 0x628458 */
    void rotate(int32_t first, int32_t last)                                                            /* 0x628A50 */
    {
        const T t = A[last];
        memmove(A + first + 1, A + first, sizeof(T) * (size_t)(last - first));
        A[first] = t;
    }
    void median3(int32_t a, int32_t b, int32_t c)                                                       /* 0x6288F8 */
    {
        if (cmp(A[b], A[a]) < 0) swap2(a, b);
        if (cmp(A[c], A[b]) < 0) swap2(b, c);
        if (cmp(A[b], A[a]) < 0) swap2(a, b);
    }
    void adjust(int32_t first, uint32_t hole, uint32_t bottom)                                          /* 0x628728 */
    {
        const uint32_t top = hole;
        uint32_t idx = 2 * hole + 2;
        if (idx > bottom) return;
        for (;;) {
            if (bottom != idx && cmp(A[first + idx], A[first + idx - 1]) >= 0) {
                swap2(first + hole, first + idx);
                hole = idx;
            } else {
                swap2(first + hole, first + idx - 1);
                idx = idx - 1;
                hole = idx;
            }
            const uint32_t next = 2 * idx + 2;
            if (bottom < next) break;
            idx = next;
        }
        while (top < hole) {
            const uint32_t parent = (hole - 1) >> 1;
            if (cmp(A[first + hole], A[first + parent]) > 0) { swap2(first + parent, first + hole); hole = parent; }
            else break;
        }
    }
    void sort(int32_t first, uint32_t n, uint32_t ideal)                                               /* 0x628B4C */
    {
        if (ideal != 0 && n > 32) {
            for (;;) {
                const int32_t last = first + (int32_t)n, mid = first + (int32_t)(n >> 1), l1 = last - 1;
                if ((uint32_t)(l1 - first) > 40u) {
                    const int32_t step = (int32_t)(((uint32_t)(l1 - first) >> 3) + 1);
                    median3(first, first + step, first + 2 * step);
                    median3(mid - step, mid, mid + step);
                    median3(l1 - 2 * step, l1 - step, l1);
                    median3(first + step, mid, l1 - step);
                } else {
                    median3(first, mid, l1);
                }
                int32_t pf = mid, pl = mid + 1;
                while (first < pf && cmp(A[pf - 1], A[pf]) == 0) pf--;
                while (pl < last && cmp(A[pl], A[pf]) == 0) pl++;
                int32_t gf = pl, gl = pf;
                for (;;) {
                    for (; gf < last; gf++) {
                        const int32_t r = cmp(A[pf], A[gf]);
                        if (r < 0) continue;
                        if (r > 0) break;
                        swap2(pl, gf); pl++;
                    }
                    for (; first < gl; gl--) {
                        const int32_t r = cmp(A[gl - 1], A[pf]);
                        if (r < 0) continue;
                        if (r > 0) break;
                        pf--; swap2(pf, gl - 1);
                    }
                    if (gl == first && gf == last) break;
                    if (gl == first) {
                        if (pl == gf) swap2(pl, pf); else swap3(gf, pf, pl);
                        gf++; pf++; pl++;
                    } else if (gf == last) {
                        gl--; pf--; pl--;
                        if (gl == pf) swap2(pf, pl); else swap3(gl, pl, pf);
                    } else {
                        gl--; swap2(gf, gl); gf++;
                    }
                }
                const uint32_t nl = (uint32_t)(pf - first), nr = (uint32_t)(last - pl);
                ideal = (ideal >> 1) + (ideal >> 2);
                if (nl > nr) { sort(pl, nr, ideal); n = nl; }
                else { sort(first, nl, ideal); first = pl; n = nr; }
                if (ideal == 0) break;
                if (n <= 32) { insertion(first, n); return; }
            }
            if (n > 32) heap(first, n); else insertion(first, n);
            return;
        }
        if (ideal == 0 && n > 32) heap(first, n); else insertion(first, n);
    }
    void insertion(int32_t first, uint32_t n)
    {
        if (n <= 1) return;
        int32_t next = first;
        for (uint32_t m = n - 1; m != 0; m--) {
            next++;
            if (cmp(A[next], A[first]) < 0) { rotate(first, next); continue; }
            int32_t hole = next, p = next;
            for (;;) { p--; if (cmp(A[next], A[p]) < 0) hole = p; else break; }
            if (hole != next) rotate(hole, next);
        }
    }
    void heap(int32_t first, uint32_t n)
    {
        for (uint32_t i = n >> 1; i != 0;) { i--; adjust(first, i, n); }
        for (uint32_t m = n; m != 1;) {
            m--;
            swap2(first, first + (int32_t)m);
            adjust(first, 0, m);
        }
    }
};

}   /* namespace game */
