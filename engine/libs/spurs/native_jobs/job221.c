/* job221.c -- job module 221 (jobmod_cd7019d4687a_e808, the geometry list's order) as one PC function (wws_njob.h):
 * no SPU, no local store, no DMA, no channels.
 *
 * One job: the list of the meshes one geometry pass draws, put in the order of their state, then of their number. Read
 * by: the geometry jobs (223), which take the entries one after the other.
 * Parameters: +0 how many, +4 where the sorted list goes (over the old one).
 * Buffer set 1, a list: the entries (32 bytes: +28 u16 the state, +30 u16 the number), then a u32 for each state: its place.
 * The state in an entry becomes its place in the order. Entries that are equal in both come out as from the SPU job's
 * quicksort, whose steps these are; here it moves 8-byte keys, and the entries once at the end.
 * PS3_NATIVE_J221=0: off (the SPU job runs). */
#include "job_io.h"
#include <stdlib.h>

#if defined(_WIN32)
#define J21_TLS __declspec(thread)
#else
#define J21_TLS __thread
#endif

static const char* const s_reasons[] = { IO_REASONS, "STATE", NULL };
enum { FB_STATE = 32 };

#define IN_BYTES 0x40000u              /* the SPU job has less than 220 KB */
typedef struct {
    uint8_t in[IN_BYTES];
    GUARD(in)
    uint8_t out[IN_BYTES];
    GUARD(out)
    uint64_t key[IN_BYTES / 32];
    GUARD(key)
} J;

#define KEY(x) ((uint32_t)((x) >> 32))      /* below: which entry */

/* the entries around the middle one of three; where that one is now */
static int32_t part(uint64_t* a, int32_t n)
{
    if (n == 2) {
        if (KEY(a[0]) >= KEY(a[1])) { const uint64_t t = a[0]; a[0] = a[1]; a[1] = t; }
        return 0;
    }
    const uint32_t first = KEY(a[0]), mid = KEY(a[n / 2]), last = KEY(a[n - 1]);
    int32_t at;
    if (mid >= first) at = last < first ? 0 : mid >= last ? n - 1 : n / 2;
    else at = first < last ? 0 : last >= mid ? n - 1 : n / 2;
    const uint64_t p = a[at];
    const uint32_t k = KEY(p);
    a[at] = a[n - 1];
    int32_t i = 0, j = n - 1;
    while (j > i) {
        if (KEY(a[i]) < k) { i++; continue; }
        j--;
        if (KEY(a[j]) <= k) { const uint64_t t = a[i]; a[i] = a[j]; a[j] = t; i++; }
    }
    a[n - 1] = a[i]; a[i] = p;
    return i;
}
static void sort(uint64_t* a, int32_t n)
{
    while (n > 1) {
        const int32_t p = part(a, n), right = n - p - 1;
        if (right >= p) { sort(a, p); a += p + 1; n = right; }
        else { sort(a + p + 1, right); n = p; }
    }
}

static int run221(wws_njob* nj)
{
    static J21_TLS J* s_j;
    if (!s_j && !(s_j = (J*)malloc(sizeof *s_j))) return io_decline(nj, IO_MEM, 0, sizeof *s_j);
    J* j = s_j;
    GUARD_ON(j, in); GUARD_ON(j, out); GUARD_ON(j, key);
    if (!nj->params || nj->params_len < 8) return io_decline(nj, IO_PARAM, 0, nj->params_len);
    const uint32_t n = R32(nj->params), ea = R32(nj->params + 4);
    if (!n) return 1;
    const uint32_t have = io_gather(nj, 1, j->in, IN_BYTES);
    if (!have) return 0;
    if (n > have / 32 || (ea & 15)) return io_decline(nj, IO_SIZE, ea, n);
    const uint8_t* place = j->in + n * 32;
    const uint32_t states = (have - n * 32) / 4;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t* e = j->in + i * 32;
        const uint32_t s = R16(e + 28);
        if (s >= states) return io_decline(nj, FB_STATE, i, s);
        memcpy(e + 28, place + s * 4 + 2, 2);
        j->key[i] = (uint64_t)R32(e + 28) << 32 | i;
    }
    sort(j->key, (int32_t)n);
    for (uint32_t i = 0; i < n; i++) memcpy(j->out + i * 32, j->in + (uint32_t)j->key[i] * 32, 32);
    io_put(nj, ea, j->out, n * 32);
    return 1;
}

const wws_nmod wws_nmod_221 = { 221, "geometry list order", run221, NULL, s_reasons, 0x2u, 0 };
