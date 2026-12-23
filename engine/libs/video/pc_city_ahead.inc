/* pc_city_ahead.inc -- materials learned from their files, without a draw of their own (pc_city.h, AHEAD; included by
 * pc_city_src.c, worker thread).
 *
 * A fragment program of the PS3 has its constants in its own code. Job 204 (native_jobs/job204.c, f_consts and fp_set) puts a
 * material's numbers into a copy of the class's program; the draw engine reads them back out of it, one row per instruction that
 * has a constant. The same is done here, from the material's block, with the same reader. The last row (the alpha test's
 * reference, the window's) is the same for every material of a kind: it comes from the draw the kind was learned from. */
#include "rsx_fp_decompiler.h"
#define FP_HEAD 256u
#define FP_ALL  (FP_HEAD + 3072u)

/* the class's fragment program {word 0 its size, +0x10 where its code is from here, +0x18.. per constant its list of places} */
static void fp_read(struct cls* c, const uint8_t* I, uint32_t v)
{
    c->fpt = NULL; c->fpsz = c->nfc = 0; c->fpmask = 0; c->b0 = -1;
    const uint32_t ea = g32(v + 0x24);
    const uint8_t* h = ea ? G(ea, FP_HEAD) : NULL;
    const uint32_t n = h ? (R32(h) + 15u) & ~15u : 0u, code = h ? ea + R32(h + 0x10) : 0u;
    if (!n || n > FP_ALL - FP_HEAD) return;
    const uint8_t* q = G(code, FP_ALL - FP_HEAD);
    const uint32_t have = q ? FP_ALL - FP_HEAD : n;
    if (!q && !(q = G(code, n))) return;
    if (!(c->fpt = (uint8_t*)calloc(1, FP_ALL))) return;
    memcpy(c->fpt, h, FP_HEAD); memcpy(c->fpt + FP_HEAD, q, have);
    c->fpsz = n; c->fpmask = rsx_fp_texture_units(c->fpt + FP_HEAD, n);
    if (R32(I + 4) != 0u) return;                       /* (a shadow map's job puts nothing into the program) */
    const uint32_t nc = R32(I + 0x9C);
    for (uint32_t i = 0; i < nc && i < 17u; i++) {
        const uint32_t e = R32(I + 0x58 + 4 * i), type = e >> 10 & 31u;
        if (type < 6u || type > 11u) continue;
        c->fc[c->nfc].at = (uint16_t)(8u + 44u * c->ntex + 4u * (e & 1023u)); c->fc[c->nfc].slot = (int16_t)(e >> 16);
        c->fc[c->nfc].type = (uint8_t)(type - 6u); c->fc[c->nfc++].srgb = (e & 0x8000u) != 0;
    }
    if (c->op11 >= 0) c->b0 = S16(I + 0xB0);
}
static int fp_put(uint8_t* t, int slot, const float v[4])       /* job 204's fp_set */
{
    if (slot < 0 || 0x1Cu + 4u * (uint32_t)slot > FP_HEAD) return 0;
    const uint32_t lo = R32(t + 0x18 + 4 * slot);
    if (lo > FP_ALL - 2u) return 1;
    const uint32_t n = R16(t + lo);
    if (lo + 2u + 2u * n > FP_ALL) return 1;
    uint8_t w[16];
    for (int k = 0; k < 4; k++) { uint32_t u; memcpy(&u, &v[k], 4); w[4 * k] = (uint8_t)(u >> 8); w[4 * k + 1] = (uint8_t)u; w[4 * k + 2] = (uint8_t)(u >> 24); w[4 * k + 3] = (uint8_t)(u >> 16); }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t q = FP_HEAD + 16u * (R16(t + lo + 2 + 2 * i) & 255u);
        if (q + 16u <= FP_ALL) memcpy(t + q, w, 16);
    }
    return 1;
}
/* the fragment constants this block's draw would have, the last row left out; -1 = not known */
static int fp_rows(const struct cls* c, const uint8_t* m, float (*row)[4])
{
    static uint8_t t[FP_ALL]; static rsx_fp_constant_block k;   /* (the worker's) */
    if (!c->fpt) { memset(row[0], 0, 16); return 1; }
    memcpy(t, c->fpt, FP_ALL);
    for (uint32_t i = 0; i < c->nfc; i++) {
        static const uint8_t len[6] = { 1, 2, 3, 4, 4, 9 };
        const uint32_t type = c->fc[i].type, at = c->fc[i].at; const uint8_t* q = m + at;
        float r[3][4]; memset(r, 0, sizeof r);
        uint32_t nr = 1;
        if (at + 4u * len[type] > c->matsz) return -1;
        if (type <= 3u) {
            for (uint32_t x = 0; x < 4; x++) r[0][x] = at + 4u * x + 4u <= c->matsz ? RF(q + 4 * x) : 0.0f;
            if (c->fc[i].srgb && type == 0) r[0][0] = r[0][1] = r[0][2] = r[0][3] = lin(r[0][0]);
            else if (c->fc[i].srgb && type == 2) { for (int x = 0; x < 3; x++) r[0][x] = lin(r[0][x]); r[0][3] = r[0][2]; }
        } else if (type == 4u) { r[0][0] = RF(q); r[0][1] = RF(q + 4); r[1][0] = RF(q + 8); r[1][1] = RF(q + 12); r[0][3] = r[1][3] = 1.0f; nr = 2; }
        else { for (int y = 0; y < 3; y++) { for (int x = 0; x < 3; x++) r[y][x] = RF(q + 12 * y + 4 * x); r[y][3] = 1.0f; } nr = 3; }
        for (uint32_t y = 0; y < nr; y++) if (!fp_put(t, c->fc[i].slot + (int)y, r[y])) return -1;
    }
    if (c->op11 >= 0 && c->b0 >= 0) {
        const uint8_t* q = m + c->op11;
        if (R32(q)) return -1;                          /* (the object's own matrix) */
        for (int y = 0; y < 3; y++) { const float r[4] = { RF(q + 4 + 12 * y), RF(q + 8 + 12 * y), RF(q + 12 + 12 * y), 0.0f }; if (!fp_put(t, c->b0 + y, r)) return -1; }
    }
    if (rsx_fp_collect_constants_lean(t + FP_HEAD, c->fpsz, &k) < 0 || k.count > CITY_FS_ROWS - 2u) return -1;
    if (!k.count) memset(row[0], 0, 16);
    memcpy(row, k.values, 16u * k.count);
    for (uint32_t y = 0; y < k.count; y++) for (int x = 0; x < 4; x++) if (!fin(row[y][x])) return -1;
    return (int)(k.count ? k.count : 1u);
}
static int fp_same(const struct city_kind* k, const float (*row)[4], int n)      /* the draw's own constants, as near as a power is worked out twice */
{
    if (n < 0 || k->nrow != (uint32_t)n + 1u) return 0;
    for (int y = 0; y < n; y++) for (int x = 0; x < 4; x++) {
        const float a = k->row[y][x], b = row[y][x], d = fabsf(a - b), s = fabsf(a) > 1.0f ? fabsf(a) : 1.0f;
        if (!(d <= 1e-3f * s)) return 0;
    }
    return 1;
}

/* ---- on their way to the draw thread ---- */
#define AQ_N 512u
static struct { struct pc_city_ahead* e; uint32_t head, tail; int allow; } Q;    /* head: the worker's, tail: the draw thread's */
const struct pc_city_ahead* pc_city_ahead_next(void)
{
    const uint32_t t = __atomic_load_n(&Q.tail, __ATOMIC_RELAXED);
    return __atomic_load_n(&Q.head, __ATOMIC_ACQUIRE) == t || !__atomic_load_n(&Q.allow, __ATOMIC_RELAXED) ? NULL : &Q.e[t % AQ_N];
}
void pc_city_ahead_done(void) { __atomic_store_n(&Q.tail, Q.tail + 1u, __ATOMIC_RELEASE); }
void pc_city_ahead_allow(int on) { __atomic_store_n(&Q.allow, on, __ATOMIC_RELAXED); }

static void ahead_say(const struct city_kind* k, const struct cls* c, const float (*row)[4], int n)
{
    static int said;
    if (said++ >= 8) return;
    int y = 0, x = 0;
    for (; n > 0 && y < n && y < (int)k->nrow; y++) { for (x = 0; x < 4; x++) if (fabsf(k->row[y][x] - row[y][x]) > 1e-3f) break; if (x < 4) break; }
    fprintf(stderr, "[city] class %08X, pass %u: its materials are learned from draws: the file gives %d rows, the draw had %d", c->co, k->pass, n, (int)k->nrow - 1);
    if (n > 0 && y < n && x < 4) fprintf(stderr, "; row %d.%d is %g there, %g in the draw", y, x, (double)row[y][x], (double)k->row[y][x]);
    fputc('\n', stderr);
}
/* what is in place and not learned, in one of the passes: into the queue */
static void ahead_look(uint64_t end)
{
    static struct city_kind K; static float row[CITY_FS_ROWS][4];        /* (the worker's) */
    if (!__atomic_load_n(&Q.allow, __ATOMIC_RELAXED) || W.nb < 2u) return;
    if (!Q.e && !(Q.e = (struct pc_city_ahead*)calloc(AQ_N, sizeof *Q.e))) return;
    const uint32_t ser = city_ahead_serial() + 1u;
    for (uint32_t n = 0; n < W.nb - 1u; n++) {
        if ((n & 63u) == 63u && now_us() >= end) return;
        const uint32_t i = 1u + W.asweep % (W.nb - 1u);
        struct mblk* b = &W.b[i];
        if (!b->refs || b->old || !b->keep || !b->first || !b->first->mat || b->aserial == ser) { W.asweep++; continue; }
        const uint32_t mat = b->first->mat;
        uint8_t m[0x300]; uint32_t have = 0; int later = 0;
        for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) {
            if (!b->co[p]) continue;
            const int what = city_ahead_ask(mat, p, &K);
            if (what < 2) continue;
            const struct cls* c = cls_get(b->co[p], p);
            if (!c || c->why) continue;
            if (!have) {                                /* the block as it was read: nobody writes to it now */
                const struct cls* o = b->co[p ^ 1u] ? cls_get(b->co[p ^ 1u], p ^ 1u) : NULL;
                c = cls_get(b->co[p], p);               /* (the table may have moved) */
                have = o && o->matsz > c->matsz ? o->matsz : c->matsz;
                const uint8_t* q = G(b->ea, have);
                if (!q) break;
                memcpy(m, q, have);
                if (mblk_raw(m, have, b->ntex) != b->raw) break;        /* (written to: it is read again, and has another record then) */
                fade_off(m, have, b->ntex);
            }
            const int nr = fp_rows(c, m, row);
            if (what == 2) {
                const int ok = fp_same(&K, (const float (*)[4])row, nr);
                if (!ok) ahead_say(&K, c, (const float (*)[4])row, nr);
                city_ahead_checked(&K, ok);
                continue;
            }
            if (nr < 0 || K.nrow != (uint32_t)nr + 1u) continue;
            if (Q.head - __atomic_load_n(&Q.tail, __ATOMIC_ACQUIRE) >= AQ_N) { later = 1; break; }
            struct pc_city_ahead* a = &Q.e[Q.head % AQ_N];
            memset(a, 0, offsetof(struct pc_city_ahead, row));
            a->mat = mat; a->pass = p; a->pipeline = K.pipeline; a->nrow = K.nrow; a->key = K.key;
            for (uint32_t k = 0; k < c->ntu; k++) {
                const uint32_t u = c->tu[k].unit;
                if (c->tu[k].tex >= c->ntex || !(c->fpmask >> u & 1u)) continue;
                a->mask |= 1u << u; a->unit[u] = b->unit[p][u];
                for (int x = 0; x < 11; x++) a->d[u][x] = R32(m + 8 + 44 * c->tu[k].tex + 4 * x);
            }
            memcpy(a->row, row, 16u * (uint32_t)nr); memcpy(a->row[nr], K.row[nr], 16);
            __atomic_store_n(&Q.head, Q.head + 1u, __ATOMIC_RELEASE);
        }
        if (later) return;                              /* (the queue is full: from here in a moment) */
        b->aserial = ser; W.asweep++;
    }
}
