/* inFAMOUS 2: the skeletal-animation job (module 218, jobmod_ab654d30fd90_efe70), natively.
 *
 * Track B2 (work/native/TRACK_B2_ANIM.md). The job: per object instance, decode its animation
 * layers at the current time, blend them, turn the pose into bone matrices and a skinning
 * palette. In fights the instances are characters (263-286 bones, up to 9 layer entries), and the
 * host time of the lifted job (melee1 host samples, 3,675 in the job) goes to:
 *   0x16320 the layer blend (slerp of the rotations, lerp of translation and scale) 34.5%,
 *   0x179C0/0x17F1C op 3 (pose -> local matrices) 8.9%, the track decoders (0x18F08 tree) 16.6%,
 *   0x5814 root 2.8%, 0x18B80 palette 1.9%, 0x17780 pose -> 3x4 1.5%, the rest a flat tail.
 * The rewrites here take over whole loops of the job as plain AVX2 code on the job's data: eight
 * bones per host instruction in structure-of-arrays form (the SPU code does four, through shuffles),
 * no SPU register file, no local-store address arithmetic per access, and every float op the SPU's
 * own (natives/spu/spu_avx2.h: round toward zero, +0, extended range redone exactly). Each lane
 * runs the same operations in the same order as the SPU code, so the bits are the SPU's.
 *
 * The functions (spu_native_register; the lift calls spu_native_entry at their heads, natives.txt):
 *   0x16320  blend two poses: per bone, weight bytes a (r6, 0 = all 255) and b (r8, 0 = all 255), the
 *            layer factor t (r9): s = blend factor, w' = the new weight byte (to r4, often r6 itself);
 *            rotation = slerp(A, B, s)
 *            by the module's acos / sin polynomials, translation and scale = A + s(B - A); a zero
 *            weight keeps the other side. Records of 48 bytes (q, t, s), in place over A (r3 = r5).
 *   0x17780  pose (q, t, s) -> 3x4 rows (r4 -> r3, four bones a group).
 *   0x18B80  palette: the bones' 3x4 rows (r4) times the inverse bind rows (r5) into r3 (48 bytes a bone).
 *   0x13FC0  the job's quad copy (blocks of eight quads, then single quads; r3 = the source end).
 *   0x1D8E8, 0x1DAC0  the module's memmove and memset.
 *   0x17280  (deck, j218) the float-channel blend after 0x16320: the same weights, a lerp per channel, the clamp flags
 *            (the model: the Switch fork github.com/4evry1/infamous2-port-NX, switch/natives/job218_native.c, MIT).
 * Each checks the layout it relies on (in-place arrays, alignment, written ranges meeting nothing
 * else it reads, no wrap of the local store) before it writes anything; otherwise it declines and the
 * lifted function runs.
 *
 * Switches (environment or settings.ini):
 *   PS3_NATIVE_ANIM=0        every rewrite here off (the lifted job). 1 (default) on.
 *   PS3_NATIVE_ANIM=2        check mode: the rewrite runs on a copy of the local store, then the lifted
 *                            function on the real one; the first differing byte is logged.
 *                            PS3_NATIVE_ANIM_CHECK=N checks one call in N (default 1), the others run native.
 *   PS3_NATIVE_ANIM_OFF=17780,18B80   single rewrites off (hex addresses).
 *   PS3_NATIVE_ANIM_ZSKIP=0  (deck, j218) the blend's zero-weight shortcut off (b16320_zrun; default 1 = on).
 *   PS3_NATIVE_ANIM_CHAN=0   (deck, j218/an1) the float-channel blend 0x17280 off (the lifted function; default 1 = on;
 *                            PS3_NATIVE_ANIM_OFF=17280 does the same).
 *   PS3_NATIVE_ANIM_QCOPY=0  (an1) the quad copy 0x13FC0 per quad as before (default 1: one memcpy when the source and
 *                            destination quads are inside the local store and apart).
 *   PS3_NATIVE_STATS_BATCH=0 (an1) the counters added to the shared ones on every call as before (default 1: per thread,
 *                            added every 256 calls).
 *   PS3_NATIVE_STATS=0       no counters line (default: one line every PS3_NATIVE_STATS_SEC = 10 s with
 *                            calls, declines and kcycles per call of each rewrite).
 * PS3_SPU_NATIVE=0 turns off every native rewrite of every job.
 *
 * Validation: tools/jobreplay.ps1 on native/recordings/{ck-rec2,ck-rec3,spu3-p2} (every output byte
 * and the whole local store at the end of each recorded job equal) and the check mode in game. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_jobrec.h"
#include "spu_avx2.h"

#define ANIM_IMAGE 218

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));
extern unsigned long long ps3_ms_now(void);
typedef void (*a218_lifted_fn)(spu_context*);
extern a218_lifted_fn spu_lookup(uint32_t addr, int image_id);

/* ------------------------------------------------------------------ switches, counters, logs */
enum { K_16320, K_17780, K_18B80, K_13FC0, K_1D8E8, K_1DAC0, K_17280, K_4F60, K_N };
static const uint32_t s_kaddr[K_N] = { 0x16320u, 0x17780u, 0x18B80u, 0x13FC0u, 0x1D8E8u, 0x1DAC0u, 0x17280u, 0x4F60u };
static const char* const s_kname[K_N] = { "blend 16320", "pose3x4 17780", "palette 18B80", "copy 13FC0", "memmove 1D8E8", "memset 1DAC0",
                                          "channels 17280", "world4x4 4F60" };
static int s_mode = -1, s_stats = 1, s_stats_sec = 10, s_check_every = 1;
static uint8_t s_koff[K_N];
static volatile long long s_calls[K_N], s_decl[K_N], s_items[K_N], s_cyc[K_N], s_chk[K_N], s_bad[K_N];
static volatile long long s_exact[K_N];   /* blocks redone on the exact per-op path (a lane at or above FLT_MAX) */
static volatile long long s_zskip;        /* (j218) 0x16320 blocks of eight taken by the zero-weight shortcut (b16320_zrun) */
static int s_zmode = 1;                   /* (j218) PS3_NATIVE_ANIM_ZSKIP: 1 (default) the shortcut on, 0 off (a218_init) */
static int s_qcopy = 1;                   /* (an1) PS3_NATIVE_ANIM_QCOPY: 0x13FC0 as one memcpy when the ranges allow (0: per quad) */
static int s_sbatch = 1;                  /* (an1) PS3_NATIVE_STATS_BATCH: the per-call counters per thread, added every 256 calls */
static volatile unsigned long long s_last_ms;
static volatile long s_warned[32];
static _Thread_local int t_bypass;

static __attribute__((noinline, cold)) void a218_init(void)
{
    const char* e = getenv("PS3_NATIVE_ANIM");
    int m = e && *e ? atoi(e) : 1;
    const char* off = getenv("PS3_NATIVE_ANIM_OFF");
    if (off)
        for (const char* p = off; *p; ) {
            const unsigned long a = strtoul(p, (char**)&p, 16);
            for (int k = 0; k < K_N; k++) if (a == s_kaddr[k]) s_koff[k] = 1;
            while (*p == ',' || *p == ' ' || *p == ';') p++;
            if (*p && !(*p >= '0' && *p <= '9') && !(*p >= 'a' && *p <= 'f') && !(*p >= 'A' && *p <= 'F')) break;
        }
    { const char* ze = getenv("PS3_NATIVE_ANIM_ZSKIP"); s_zmode = !(ze && ze[0] == '0'); }      /* (j218) */
    { const char* ce = getenv("PS3_NATIVE_ANIM_CHAN"); if (ce && ce[0] == '0') s_koff[K_17280] = 1; } /* (an1) */
    { const char* we = getenv("PS3_NATIVE_ANIM_4F60"); if (we && we[0] == '0') s_koff[K_4F60] = 1; }  /* (an1) */
    { const char* qe = getenv("PS3_NATIVE_ANIM_QCOPY"); s_qcopy = !(qe && qe[0] == '0'); }       /* (an1) */
    { const char* be = getenv("PS3_NATIVE_STATS_BATCH"); s_sbatch = !(be && be[0] == '0'); }     /* (an1) */
    const char* st = getenv("PS3_NATIVE_STATS");
    s_stats = !(st && st[0] == '0');
    const char* ce = getenv("PS3_NATIVE_ANIM_CHECK"); if (ce && atoi(ce) > 0) s_check_every = atoi(ce);
    const char* ss = getenv("PS3_NATIVE_STATS_SEC");
    if (ss && atoi(ss) > 0) s_stats_sec = atoi(ss);
    fprintf(stderr, "[native-218] animation job rewrites: %s (blend 0x16320%s, pose 0x17780%s, palette 0x18B80%s, channels 0x17280%s; "
            "world 4x4 0x4F60%s; zero-weight shortcut %s; quad copy %s; stats %s)\n",
            m == 0 ? "OFF (PS3_NATIVE_ANIM=0)" : m == 2 ? "CHECK mode (PS3_NATIVE_ANIM=2: native on a copy vs lifted)" : "on",
            s_koff[K_16320] ? " off" : "", s_koff[K_17780] ? " off" : "", s_koff[K_18B80] ? " off" : "",
            s_koff[K_17280] ? " off" : "", s_koff[K_4F60] ? " off" : "", s_zmode ? "on" : "off (PS3_NATIVE_ANIM_ZSKIP=0)",
            s_qcopy ? "one copy" : "per quad (PS3_NATIVE_ANIM_QCOPY=0)", s_sbatch ? "batched per thread" : "per call (PS3_NATIVE_STATS_BATCH=0)");
    __atomic_store_n(&s_mode, m, __ATOMIC_RELEASE);
}
static inline int a218_mode(void)
{
    const int m = __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE);
    if (__builtin_expect(m < 0, 0)) { a218_init(); return __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE); }
    return m;
}
/* one loud line the first time each unexpected thing happens */
static __attribute__((noinline, cold)) void a218_warn_once(int id, const char* fmt, uint32_t a, uint32_t b, uint32_t c)
{
    if (id < 0 || id >= 32 || __atomic_exchange_n(&s_warned[id], 1, __ATOMIC_RELAXED)) return;
    fprintf(stderr, "[native-218] WARNING (first time): ");
    fprintf(stderr, fmt, a, b, c);
    fprintf(stderr, "\n");
}
static __attribute__((noinline, cold)) void a218_stats_print(unsigned long long now)
{
    unsigned long long last = __atomic_load_n(&s_last_ms, __ATOMIC_RELAXED);
    if (!last) { __atomic_compare_exchange_n(&s_last_ms, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED); return; }
    if (now - last < (unsigned long long)s_stats_sec * 1000ull) return;
    if (!__atomic_compare_exchange_n(&s_last_ms, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    char buf[1200]; int n = snprintf(buf, sizeof buf, "[native-218] %llus:", (now - last) / 1000ull);
    for (int k = 0; k < K_N; k++) {
        const long long c = __atomic_exchange_n(&s_calls[k], 0, __ATOMIC_RELAXED);
        const long long d = __atomic_exchange_n(&s_decl[k], 0, __ATOMIC_RELAXED);
        const long long it = __atomic_exchange_n(&s_items[k], 0, __ATOMIC_RELAXED);
        const long long cy = __atomic_exchange_n(&s_cyc[k], 0, __ATOMIC_RELAXED);
        const long long ex = __atomic_exchange_n(&s_exact[k], 0, __ATOMIC_RELAXED);
        if (!c && !d) continue;
        n += snprintf(buf + n, sizeof buf - (size_t)n, " %s %lld calls (%lld declined, %.1f items/call, %.1f kcyc/call, %lld exact blocks)",
                      s_kname[k], c, d, c ? (double)it / (double)c : 0.0, c ? (double)cy / 1000.0 / (double)c : 0.0, ex);
        if (k == K_16320) n += snprintf(buf + n, sizeof buf - (size_t)n, " [zero-weight blocks %lld]", __atomic_exchange_n(&s_zskip, 0, __ATOMIC_RELAXED));
        if (n >= (int)sizeof buf - 8) break;
    }
    if (s_mode == 2) {
        long long chk = 0, bad = 0;
        for (int k = 0; k < K_N; k++) { chk += s_chk[k]; bad += s_bad[k]; }
        n += snprintf(buf + n, sizeof buf - (size_t)n, " | check: %lld compared, %lld differ", chk, bad);
    }
    fprintf(stderr, "%s\n", buf);
}

/* ------------------------------------------------------------------ layout checks */
typedef struct { uint32_t lo, hi; int w; } a218_rng;
/* every range inside the local store; a written range meets no other range */
static int a218_ranges_ok(const a218_rng* r, int n)
{
    for (int i = 0; i < n; i++) if (r[i].hi > 0x40000u || r[i].lo > r[i].hi) return 0;
    for (int i = 0; i < n; i++)
        if (r[i].w)
            for (int j = 0; j < n; j++)
                if (j != i && r[i].lo < r[j].hi && r[j].lo < r[i].hi && r[i].hi > r[i].lo && r[j].hi > r[j].lo) return 0;
    return 1;
}
/* the stqd's of the callee-saved registers r80 .. r80+n-1 at sp-0x10, sp-0x20, ... */
static inline void a218_save_regs(uint8_t* ls, const u128* g, uint32_t sp, int n)
{
    for (int i = 0; i < n; i++) sa_stq_reg(ls, sp - 0x10u * (uint32_t)(i + 1), &g[80 + i]);
}

/* ------------------------------------------------------------------ 0x16320: blend two poses */
/* Float ops of one block body: EX = 1 the exact per-op form (every result checked and +0),
 * EX = 0 the raw op with the magnitudes gathered in *acc (any lane at or above FLT_MAX: the block is
 * redone with EX = 1). Raw results that reach anything but float arithmetic are flushed (FL). */
#define OPF(EX, raw, ex) ((EX) ? (ex) : sa_acc(acc, (raw)))
SA_INLINE V8 sa_acc(V8* acc, V8 r) { *acc = _mm256_max_epu32(*acc, _mm256_and_si256(r, v8_set1(0x7FFFFFFFu))); return r; }
SA_INLINE __m256 sa_bar(__m256 x) { __asm__("" : "+x"(x)); return x; }
#define FM(a, b)      OPF(EX, v8_i(_mm256_mul_ps(sa_bar(v8_f(a)), v8_f(b))), v8_fm((a), (b)))
#define FA(a, b)      OPF(EX, v8_i(_mm256_add_ps(sa_bar(v8_f(a)), v8_f(b))), v8_fa((a), (b)))
#define FS(a, b)      OPF(EX, v8_i(_mm256_sub_ps(sa_bar(v8_f(a)), v8_f(b))), v8_fs((a), (b)))
#define FMA(a, b, c)  OPF(EX, v8_i(_mm256_fmadd_ps(sa_bar(v8_f(a)), v8_f(b), v8_f(c))), v8_fma((a), (b), (c)))
#define FNMS(a, b, c) OPF(EX, v8_i(_mm256_fnmadd_ps(sa_bar(v8_f(a)), v8_f(b), v8_f(c))), v8_fnms((a), (b), (c)))
#define FL(x)         ((EX) ? (x) : v8_flush(x))

/* the module's polynomials (its constant quads at 0x1E1xx..0x1E2xx, as the SPU code splats them) */
#define C_ONE   0x3F800000u
#define C_MONE  0xBF800000u
#define C_W255  0x3F808081u     /* 256/255: weight byte * 2^-8 * this */
#define C_Q255  0x3F7F0000u     /* back to a byte: w * 255/256 + 2^-9, * 2^8, truncated */
#define C_QRND  0x3B000000u
#define C_LIN   0x3F7FBE77u     /* |cos| above this: linear blend */
static const uint32_t s_acos[4] = { 0x3FC90FDAu, 0x3E5BBFCAu, 0x3DB63A9Eu, 0x3D4D8392u };
static const uint32_t s_sin[4]  = { 0xBE2AAAABu, 0x3C088887u, 0xB9500C03u, 0x3638B94Fu };

/* sin polynomial: ((((S3 x2 + S2) x2 + S1) x2 + S0) x2 + 1) x */
#define SINP(EX, out, x) do { const V8 x2_ = FM((x), (x)); \
        V8 a_ = FMA(v8_set1(s_sin[3]), x2_, v8_set1(s_sin[2])); a_ = FMA(a_, x2_, v8_set1(s_sin[1])); \
        a_ = FMA(a_, x2_, v8_set1(s_sin[0])); a_ = FMA(a_, x2_, v8_set1(C_ONE)); (out) = FM(a_, (x)); } while (0)

typedef struct {
    __m128i q[8], t[8], s[8];    /* the new A records, bone j = lane j */
    uint8_t w[8];                /* the new weight bytes */
} b16320_out;

/* One block of eight bones (two groups of the SPU loop): A and B are 384-byte records (two groups),
 * wa / wb their weight bytes (wb NULL: 255). Returns the magnitudes gathered (EX = 0). */
SA_INLINE V8 b16320(const int EX, const uint8_t* A, const uint8_t* B, const uint8_t* wa, const uint8_t* wb,
                    V8 T, b16320_out* o)
{
    V8 acc_ = v8_zero(); V8* acc = &acc_;
    const V8 byteA = wa ? _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)wa)) : v8_set1(255);
    const V8 byteB = wb ? _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)wb)) : v8_set1(255);
    const V8 zA = _mm256_cmpeq_epi32(byteA, v8_zero()), zB = _mm256_cmpeq_epi32(byteB, v8_zero());
    /* blend factor s and the new weight (v13 .. v49 of the SPU graph) */
    const V8 fa = FM(v8_cuflt_small(byteA, 147), v8_set1(C_W255));
    const V8 fb = FM(v8_cuflt_small(byteB, 147), v8_set1(C_W255));
    const V8 m26 = FM(T, fb);
    const V8 m28 = FS(FMA(T, fa, fb), fa);
    const V8 gt = v8_fcgt(fb, fa);
    const V8 num = v8_selw(m26, m28, gt);
    const V8 den = FL(v8_selw(fa, fb, gt));
    /* Both weights zero (a bone neither layer animates: common in partial-body layers, the game's own stats
     * line showed 30-70% of blocks on the exact path from it): den = 0, so 1/den is at the top of the SPU's
     * range (Inf/NaN to x86) and the SPU's s = 0 * that = +0 (num = T * 0 = +0 there). Those lanes' reciprocal
     * chain is not gathered and their s is +0 directly, which is what the exact path computes; their outputs
     * are B and a zero weight byte. */
    const V8 zAB = _mm256_and_si256(zA, zB);
    V8 acc3_ = v8_zero();
    acc = &acc3_;
    const V8 e0 = v8_fi(den, v8_frest(den));
    const V8 rc = FMA(FNMS(den, e0, v8_set1(C_ONE)), e0, e0);
    const V8 s = v8_selw(FM(num, rc), v8_zero(), zAB);
    acc = &acc_;
    acc_ = _mm256_max_epu32(acc_, _mm256_andnot_si256(zAB, acc3_));
    const V8 w = FNMS(fa, s, FMA(fb, s, fa));
    V8 wi = v8_cflts(FMA(w, v8_set1(C_Q255), v8_set1(C_QRND)), 165);
    wi = v8_selw(wi, v8_set1(255), _mm256_cmpgt_epi32(wi, v8_set1(255)));
    wi = v8_selw(wi, v8_zero(), _mm256_cmpgt_epi32(v8_zero(), wi));
    {
        const __m256i pk = _mm256_shuffle_epi8(wi, _mm256_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                                                    0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1));
        const uint32_t lo = (uint32_t)_mm_cvtsi128_si32(_mm256_castsi256_si128(pk));
        const uint32_t hi = (uint32_t)_mm_cvtsi128_si32(_mm256_extracti128_si256(pk, 1));
        memcpy(o->w, &lo, 4); memcpy(o->w + 4, &hi, 4);
    }
    /* translation and scale: A + s B - s A, per bone with its own s (two bones per op) */
    for (int j = 0; j < 4; j++) {
        const int k = j + 4;
        const V8 sj = _mm256_inserti128_si256(_mm256_castsi128_si256(sa_lane4(s, j)), sa_lane4(s, k), 1);
        const V8 zbj = _mm256_inserti128_si256(_mm256_castsi128_si256(sa_lane4(zB, j)), sa_lane4(zB, k), 1);
        const V8 zaj = _mm256_inserti128_si256(_mm256_castsi128_si256(sa_lane4(zA, j)), sa_lane4(zA, k), 1);
        for (int f = 1; f <= 2; f++) {
            const uint32_t rj = 192u * (uint32_t)(j >> 2) + 48u * (uint32_t)(j & 3) + 16u * (uint32_t)f;
            const uint32_t rk = 192u * (uint32_t)(k >> 2) + 48u * (uint32_t)(k & 3) + 16u * (uint32_t)f;
            const V8 va = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(A + rj)), SA_BSW128)),
                                                  _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(A + rk)), SA_BSW128), 1);
            const V8 vb = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(B + rj)), SA_BSW128)),
                                                  _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(B + rk)), SA_BSW128), 1);
            V8 r = FL(FNMS(va, sj, FMA(vb, sj, va)));
            r = v8_selw(r, va, zbj);
            r = v8_selw(r, vb, zaj);
            __m128i* dst = f == 1 ? o->t : o->s;
            dst[j] = _mm256_castsi256_si128(r); dst[k] = _mm256_extracti128_si256(r, 1);
        }
    }
    /* rotation: slerp by the module's acos and sin polynomials */
    V8 Ax, Ay, Az, Aw, Bx, By, Bz, Bw;
    {   /* (loaded here, not at the top: fewer live registers across the weight and lerp parts) */
        __m128i qa[8], qb[8];
        for (int j = 0; j < 8; j++) {
            const uint32_t r = 192u * (uint32_t)(j >> 2) + 48u * (uint32_t)(j & 3);
            qa[j] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(A + r)), SA_BSW128);
            qb[j] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(B + r)), SA_BSW128);
        }
        sa_aos_to_soa(qa, &Ax, &Ay, &Az, &Aw);
        sa_aos_to_soa(qb, &Bx, &By, &Bz, &Bw);
    }
    const V8 d = FMA(Aw, Bw, FMA(Az, Bz, FMA(Ay, By, FM(Ax, Bx))));
    const V8 sg = v8_selw(v8_set1(C_ONE), v8_set1(C_MONE), v8_fcgt(v8_zero(), d));
    const V8 ad = FM(d, sg);
    const V8 p0 = FNMS(ad, FNMS(ad, FNMS(ad, FM(ad, v8_set1(s_acos[3])), v8_set1(s_acos[2])), v8_set1(s_acos[1])), v8_set1(s_acos[0]));
    const V8 om = FS(v8_set1(C_ONE), ad);
    const V8 oms = FS(v8_set1(C_ONE), s);
    const V8 lin = v8_fcgt(ad, v8_set1(C_LIN));
    /* theta, the sines and the division only matter where the blend is not linear: in a linear lane
     * (|cos| near 1: equal rotations give 1 - |cos| = 0, rsqrt and 1/sin at the top of the SPU's
     * range, Inf/NaN to x86) the SPU's values are thrown away by the select, so their magnitudes are
     * gathered apart and that lane's are dropped (the lifted code took the exact path for them) */
    V8 acc2_ = v8_zero();
    acc = &acc2_;
    const V8 rq = v8_fi(om, v8_frsqest(om));
    const V8 th = FM(p0, FNMS(rq, ad, rq));
    V8 sin_st, sin_t, sin_1st;
    SINP(EX, sin_st, FM(s, th));
    SINP(EX, sin_t, th);
    sin_t = FL(sin_t);
    const V8 inv = v8_fi(sin_t, v8_frest(sin_t));
    const V8 cb = v8_selw(FM(sin_st, inv), s, lin);
    SINP(EX, sin_1st, FM(oms, th));
    const V8 ca = v8_selw(FM(sin_1st, inv), oms, lin);
    acc = &acc_;
    acc_ = _mm256_max_epu32(acc_, _mm256_andnot_si256(lin, acc2_));
    V8 rx = FL(FMA(FM(Bx, sg), cb, FM(Ax, ca)));
    V8 ry = FL(FMA(FM(By, sg), cb, FM(Ay, ca)));
    V8 rz = FL(FMA(FM(Bz, sg), cb, FM(Az, ca)));
    V8 rw = FL(FMA(FM(Bw, sg), cb, FM(Aw, ca)));
    rx = v8_selw(v8_selw(rx, Ax, zB), Bx, zA);
    ry = v8_selw(v8_selw(ry, Ay, zB), By, zA);
    rz = v8_selw(v8_selw(rz, Az, zB), Bz, zA);
    rw = v8_selw(v8_selw(rw, Aw, zB), Bw, zA);
    sa_soa_to_aos(rx, ry, rz, rw, o->q);
    return acc_;
}

static __attribute__((noinline)) void b16320_exact(const uint8_t* A, const uint8_t* B, const uint8_t* wa, const uint8_t* wb, V8 T, b16320_out* o)
{
    (void)b16320(1, A, B, wa, wb, T, o);
}
static inline void b16320_store(uint8_t* A, uint8_t* wa, const b16320_out* o, int bones)
{
    for (int j = 0; j < bones; j++) {
        uint8_t* r = A + 192u * (uint32_t)(j >> 2) + 48u * (uint32_t)(j & 3);
        _mm_storeu_si128((__m128i*)r, _mm_shuffle_epi8(o->q[j], SA_BSW128));
        _mm_storeu_si128((__m128i*)(r + 16), _mm_shuffle_epi8(o->t[j], SA_BSW128));
        _mm_storeu_si128((__m128i*)(r + 32), _mm_shuffle_epi8(o->s[j], SA_BSW128));
    }
    memcpy(wa, o->w, (size_t)bones);
}
static inline void b16320_run(const uint8_t* A, const uint8_t* B, const uint8_t* wa, const uint8_t* wb, V8 T, b16320_out* o)
{
    const V8 acc = b16320(0, A, B, wa, wb, T, o);
    if (__builtin_expect(_mm256_movemask_epi8(_mm256_cmpgt_epi32(acc, v8_set1(0x7F7FFFFEu))) != 0, 0))
        { __atomic_fetch_add(&s_exact[K_16320], 1, __ATOMIC_RELAXED); b16320_exact(A, B, wa, wb, T, o); }
}

/* (j218, 2026-11-19) The zero-weight shortcut. Where every bone of a block of eight has a zero weight byte in A or in
 * B (a layer that does not animate those bones: 33 % of the street's blocks, 48 % of the plaza's in the job
 * recordings j218rec-st / -pl), b16320 selects each bone's three records whole -- B's where A's byte is zero, else
 * A's -- over every slerp / lerp result (rx = selw(selw(rx, Ax, zB), Bx, zA), the same for t and s), so those results
 * are never stored and their arithmetic has no effect on the output (also not on the exact fallback: the per-op
 * exact form selects the same records). Only the new weight bytes depend on arithmetic: they are computed here by
 * b16320's own statements, verbatim (the same raw ops, flushes, gathered magnitudes and both-zero rule), and if the
 * gathered magnitudes say a lane reached FLT_MAX the block goes to b16320_run as before (which then takes its exact
 * path). A bone taking A's records keeps its bytes as they are (in place: A = r3 = r5, the stores would write the
 * same bytes back), a bone taking B's gets B's 48 bytes. Returns 1 = done (records and weights written), 0 = not a
 * zero-weight block or out of range: nothing written, the caller runs the full block. */
static inline int b16320_zrun(uint8_t* A, const uint8_t* B, const uint8_t* wa, const uint8_t* wb, V8 T, uint8_t* wout)
{
    const int EX = 0;
    V8 acc_ = v8_zero(); V8* acc = &acc_;
    const V8 byteA = wa ? _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)wa)) : v8_set1(255);
    const V8 byteB = wb ? _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)wb)) : v8_set1(255);
    const V8 zA = _mm256_cmpeq_epi32(byteA, v8_zero()), zB = _mm256_cmpeq_epi32(byteB, v8_zero());
    if (_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_or_si256(zA, zB))) != 0xFF) return 0;
    /* -- b16320's weight statements, verbatim -- */
    const V8 fa = FM(v8_cuflt_small(byteA, 147), v8_set1(C_W255));
    const V8 fb = FM(v8_cuflt_small(byteB, 147), v8_set1(C_W255));
    const V8 m26 = FM(T, fb);
    const V8 m28 = FS(FMA(T, fa, fb), fa);
    const V8 gt = v8_fcgt(fb, fa);
    const V8 num = v8_selw(m26, m28, gt);
    const V8 den = FL(v8_selw(fa, fb, gt));
    const V8 zAB = _mm256_and_si256(zA, zB);
    V8 acc3_ = v8_zero();
    acc = &acc3_;
    const V8 e0 = v8_fi(den, v8_frest(den));
    const V8 rc = FMA(FNMS(den, e0, v8_set1(C_ONE)), e0, e0);
    const V8 s = v8_selw(FM(num, rc), v8_zero(), zAB);
    acc = &acc_;
    acc_ = _mm256_max_epu32(acc_, _mm256_andnot_si256(zAB, acc3_));
    const V8 w = FNMS(fa, s, FMA(fb, s, fa));
    V8 wi = v8_cflts(FMA(w, v8_set1(C_Q255), v8_set1(C_QRND)), 165);
    wi = v8_selw(wi, v8_set1(255), _mm256_cmpgt_epi32(wi, v8_set1(255)));
    wi = v8_selw(wi, v8_zero(), _mm256_cmpgt_epi32(v8_zero(), wi));
    /* -- end of the verbatim part -- */
    if (__builtin_expect(_mm256_movemask_epi8(_mm256_cmpgt_epi32(acc_, v8_set1(0x7F7FFFFEu))) != 0, 0)) return 0;
    uint8_t wb8[8];
    {
        const __m256i pk = _mm256_shuffle_epi8(wi, _mm256_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                                                    0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1));
        const uint32_t lo = (uint32_t)_mm_cvtsi128_si32(_mm256_castsi256_si128(pk));
        const uint32_t hi = (uint32_t)_mm_cvtsi128_si32(_mm256_extracti128_si256(pk, 1));
        memcpy(wb8, &lo, 4); memcpy(wb8 + 4, &hi, 4);
    }
    /* the records (b16320_store's layout): bone j at 192 (j >> 2) + 48 (j & 3); B's where A's byte is zero */
    unsigned ma = (unsigned)_mm256_movemask_ps(_mm256_castsi256_ps(zA));
    while (ma) {
        const unsigned j = (unsigned)__builtin_ctz(ma); ma &= ma - 1u;
        const uint32_t r = 192u * (j >> 2) + 48u * (j & 3u);
        memcpy(A + r, B + r, 48);
    }
    memcpy(wout, wb8, 8);
    return 1;
}

/* r3 = A records (= r5), r6 = A's weight bytes (0: all 255), r4 = where the new weight bytes go (often r6 itself),
 * r7 = B records, r8 = B's weight bytes (0: 255), r9 = the layer factor, r10 = bones; the loop runs (N + 3) / 4 whole
 * groups of four. (The SPU code reads the weights through r6 and merges the new ones into r4's quads.) */
static int k16320(const u128* g, uint8_t* ls, long long* items)
{
    const uint32_t A = g[3]._u32[0], WO = g[4]._u32[0], WA = g[6]._u32[0], B = g[7]._u32[0], WB = g[8]._u32[0];
    const uint32_t N = g[10]._u32[0], SP = g[1]._u32[0];
    if (g[5]._u32[0] != A) {
        a218_warn_once(0, "0x16320 called with r5 0x%X != r3 0x%X (r4 0x%X): lifted", g[5]._u32[0], A, WO);
        return 0;
    }
    uint32_t NG = 0;
    if (N) {
        if (N > 0x10000u) { a218_warn_once(1, "0x16320 bone count 0x%X: lifted%s%s", N, 0, 0); return 0; }
        NG = (N + 3u) >> 2;
        if ((A & 15u) || (B & 15u) || (WO & 3u) || (WA & 3u) || (WB & 3u) || WO == 0) {
            a218_warn_once(2, "0x16320 unaligned or null arrays (A 0x%X B 0x%X weights out 0x%X): lifted", A, B, WO);
            return 0;
        }
        /* written: A, the new weights (r4), the saved registers; read: A, B, the two weight arrays (r4 may be r6) */
        const a218_rng r[6] = { { A, A + 192u * NG, 1 }, { WO, WO + 4u * NG, 1 }, { B, B + 192u * NG, 0 },
                                { WA && WA != WO ? WA : 0, WA && WA != WO ? WA + 4u * NG : 0, 0 },
                                { WB ? WB : 0, WB ? WB + 4u * NG : 0, 0 },
                                { (SP - 0x1E0u) & 0x3FFFFu, ((SP - 0x1E0u) & 0x3FFFFu) + 0x1E0u, 1 } };
        if (!a218_ranges_ok(r, 6)) {
            a218_warn_once(3, "0x16320 arrays overlap or wrap (A 0x%X B 0x%X weights out 0x%X): lifted", A, B, WO);
            return 0;
        }
    }
    a218_save_regs(ls, g, SP, 30);
    if (!N) return 1;
    const V8 T = v8_set1(g[9]._u32[0]);
    b16320_out o;
    uint32_t gi = 0;
    const int zskip = s_zmode && (WA || WB);
    long long nz = 0;
    for (; gi + 2 <= NG; gi += 2) {
        uint8_t* pa = ls + A + 192u * gi;
        if (zskip && b16320_zrun(pa, ls + B + 192u * gi, WA ? ls + WA + 4u * gi : NULL, WB ? ls + WB + 4u * gi : NULL, T,
                                 ls + WO + 4u * gi)) { nz++; continue; }
        b16320_run(pa, ls + B + 192u * gi, WA ? ls + WA + 4u * gi : NULL, WB ? ls + WB + 4u * gi : NULL, T, &o);
        b16320_store(pa, ls + WO + 4u * gi, &o, 8);
    }
    if (gi < NG) {   /* the last group alone: its inputs staged beside a dummy group */
        uint8_t sa[384], sb[384], swa[8], swb[8];   /* (weights 255 in the dummy group: no zero divide there) */
        memset(sa + 192, 0, 192); memset(sb + 192, 0, 192); memset(swa + 4, 0xFF, 4); memset(swb + 4, 0xFF, 4);
        memcpy(sa, ls + A + 192u * gi, 192); memcpy(sb, ls + B + 192u * gi, 192);
        if (WA) memcpy(swa, ls + WA + 4u * gi, 4);
        if (WB) memcpy(swb, ls + WB + 4u * gi, 4);
        b16320_run(sa, sb, WA ? swa : NULL, WB ? swb : NULL, T, &o);
        b16320_store(ls + A + 192u * gi, ls + WO + 4u * gi, &o, 4);
    }
    if (nz && s_stats) __atomic_fetch_add(&s_zskip, nz, __ATOMIC_RELAXED);
    *items += N;
    return 1;
}

/* ------------------------------------------------------------------ 0x17780: pose -> 3x4 rows */
/* Per bone (q, t, s) at P (48 bytes) -> rows at X (48 bytes):
 *   row0 = ((0.5 - y2 - z2) 2sx, (xy - wz) 2sy, (xz + wy) 2sz, tx)
 *   row1 = ((xy + wz) 2sx, (0.5 - x2 - z2) 2sy, (yz - wx) 2sz, ty)
 *   row2 = ((xz - wy) 2sx, (yz + wx) 2sy, (0.5 - x2 - y2) 2sz, tz)
 * with every product and difference in the SPU code's order (one fused op where it fuses). */
SA_INLINE V8 b17780(const int EX, const uint8_t* P, __m128i rows[24])
{
    V8 acc_ = v8_zero(); V8* acc = &acc_;
    __m128i q[8], t[8], s[8];
    for (int j = 0; j < 8; j++) {
        const uint8_t* r = P + 192u * (uint32_t)(j >> 2) + 48u * (uint32_t)(j & 3);
        q[j] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)r), SA_BSW128);
        t[j] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(r + 16)), SA_BSW128);
        s[j] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(r + 32)), SA_BSW128);
    }
    V8 X, Y, Z, W, Tx, Ty, Tz, Tw, Sx, Sy, Sz, Sw;
    sa_aos_to_soa(q, &X, &Y, &Z, &W);
    sa_aos_to_soa(t, &Tx, &Ty, &Tz, &Tw);
    sa_aos_to_soa(s, &Sx, &Sy, &Sz, &Sw);
    (void)Tw; (void)Sw;
    const V8 two = v8_set1(0x40000000u), half = v8_set1(0x3F000000u);
    const V8 sx2 = FM(Sx, two), sy2 = FM(Sy, two), sz2 = FM(Sz, two);
    const V8 xz = FM(X, Z), yz = FM(Y, Z), xy = FM(X, Y);
    const V8 hx = FNMS(X, X, half), hy = FNMS(Y, Y, half);
    const V8 r00 = FL(FM(FNMS(Z, Z, hy), sx2)), r01 = FL(FM(FNMS(W, Z, xy), sy2)), r02 = FL(FM(FMA(W, Y, xz), sz2));
    const V8 r10 = FL(FM(FMA(W, Z, xy), sx2)), r11 = FL(FM(FNMS(Z, Z, hx), sy2)), r12 = FL(FM(FNMS(W, X, yz), sz2));
    const V8 r20 = FL(FM(FNMS(W, Y, xz), sx2)), r21 = FL(FM(FMA(W, X, yz), sy2)), r22 = FL(FM(FNMS(Y, Y, hx), sz2));
    __m128i o0[8], o1[8], o2[8];
    sa_soa_to_aos(r00, r01, r02, Tx, o0);
    sa_soa_to_aos(r10, r11, r12, Ty, o1);
    sa_soa_to_aos(r20, r21, r22, Tz, o2);
    for (int j = 0; j < 8; j++) { rows[3 * j] = o0[j]; rows[3 * j + 1] = o1[j]; rows[3 * j + 2] = o2[j]; }
    return acc_;
}
static __attribute__((noinline)) void b17780_exact(const uint8_t* P, __m128i rows[24]) { (void)b17780(1, P, rows); }
static inline void b17780_run(const uint8_t* P, __m128i rows[24])
{
    const V8 acc = b17780(0, P, rows);
    if (__builtin_expect(_mm256_movemask_epi8(_mm256_cmpgt_epi32(acc, v8_set1(0x7F7FFFFEu))) != 0, 0)) { __atomic_fetch_add(&s_exact[K_17780], 1, __ATOMIC_RELAXED); b17780_exact(P, rows); }
}
/* r3 = X out, r4 = P in (192 bytes a group of four, the same array or apart), r5 = bones */
static int k17780(const u128* g, uint8_t* ls, long long* items)
{
    const uint32_t X = g[3]._u32[0], P = g[4]._u32[0], N = g[5]._u32[0];
    if (!N) return 1;
    if (N > 0x10000u || (X & 15u) || (P & 15u)) { a218_warn_once(4, "0x17780 bones 0x%X X 0x%X P 0x%X: lifted", N, X, P); return 0; }
    const uint32_t NG = (N + 3u) >> 2;
    if (X != P) {
        const a218_rng r[2] = { { X, X + 192u * NG, 1 }, { P, P + 192u * NG, 0 } };
        if (!a218_ranges_ok(r, 2)) { a218_warn_once(5, "0x17780 X 0x%X and P 0x%X overlap (%u groups): lifted", X, P, NG); return 0; }
    } else if (X + 192u * NG > 0x40000u) return 0;
    __m128i rows[24];
    uint32_t gi = 0;
    for (; gi + 2 <= NG; gi += 2) {
        b17780_run(ls + P + 192u * gi, rows);
        uint8_t* o = ls + X + 192u * gi;
        for (int k = 0; k < 24; k++) _mm_storeu_si128((__m128i*)(o + 16 * k), _mm_shuffle_epi8(rows[k], SA_BSW128));
    }
    if (gi < NG) {
        uint8_t sp[384];
        memcpy(sp, ls + P + 192u * gi, 192); memset(sp + 192, 0, 192);
        b17780_run(sp, rows);
        uint8_t* o = ls + X + 192u * gi;
        for (int k = 0; k < 12; k++) _mm_storeu_si128((__m128i*)(o + 16 * k), _mm_shuffle_epi8(rows[k], SA_BSW128));
    }
    *items += N;
    return 1;
}

/* ------------------------------------------------------------------ 0x18B80: the palette */
/* Per bone b (48 bytes each): out = r3, the bone's 3x4 rows X = r4, the inverse bind rows B = r5, r6 bones:
 *   out_i = fma((0,0,0,1), X_i, fma(B2, X_i.z, fma(B1, X_i.y, fm(B0, X_i.x))))   (i = 0, 1, 2)
 * The SPU loop loads bone b+1 before it stores bone b, so out may be X or B itself (in place). */
SA_INLINE V8 b18B80(const int EX, const uint8_t* B, const uint8_t* Xr, __m128i out[6])
{
    V8 acc_ = v8_zero(); V8* acc = &acc_;
#define LD2(p, o) _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)((p) + (o))), SA_BSW128)), \
                                          _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)((p) + 48 + (o))), SA_BSW128), 1)
    const V8 B0 = LD2(B, 0), B1 = LD2(B, 16), B2 = LD2(B, 32);
    const V8 w = _mm256_setr_epi32(0, 0, 0, (int)0x3F800000u, 0, 0, 0, (int)0x3F800000u);
    for (int i = 0; i < 3; i++) {
        const V8 x = LD2(Xr, 16 * i);
        const V8 r = FL(FMA(w, x, FMA(B2, _mm256_shuffle_epi32(x, 0xAA), FMA(B1, _mm256_shuffle_epi32(x, 0x55), FM(B0, _mm256_shuffle_epi32(x, 0x00))))));
        out[i] = _mm256_castsi256_si128(r); out[3 + i] = _mm256_extracti128_si256(r, 1);
    }
#undef LD2
    return acc_;
}
static __attribute__((noinline)) void b18B80_exact(const uint8_t* B, const uint8_t* Xr, __m128i out[6]) { (void)b18B80(1, B, Xr, out); }
static int k18B80(const u128* g, uint8_t* ls, long long* items)
{
    const uint32_t O = g[3]._u32[0], X = g[4]._u32[0], B = g[5]._u32[0], N = g[6]._u32[0];
    if (!N) return 1;
    if (N > 0x10000u || ((O | X | B) & 15u)) { a218_warn_once(7, "0x18B80 bones 0x%X out 0x%X X 0x%X: lifted", N, O, X); return 0; }
    const uint32_t L = 48u * N;
    if (O + L > 0x40000u || X + L > 0x40000u || B + L > 0x40000u) return 0;
    /* out may be X or B exactly; any other overlap: lifted */
    if ((O != X && O < X + L && X < O + L) || (O != B && O < B + L && B < O + L)) {
        a218_warn_once(8, "0x18B80 out 0x%X overlaps X 0x%X / B 0x%X: lifted", O, X, B);
        return 0;
    }
    __m128i out[6];
    uint32_t b = 0;
    for (; b + 2 <= N; b += 2) {
        const uint8_t* pb = ls + B + 48u * b;
        const uint8_t* px = ls + X + 48u * b;
        const V8 acc = b18B80(0, pb, px, out);
        if (__builtin_expect(_mm256_movemask_epi8(_mm256_cmpgt_epi32(acc, v8_set1(0x7F7FFFFEu))) != 0, 0)) { __atomic_fetch_add(&s_exact[K_18B80], 1, __ATOMIC_RELAXED); b18B80_exact(pb, px, out); }
        uint8_t* po = ls + O + 48u * b;
        for (int i = 0; i < 6; i++) _mm_storeu_si128((__m128i*)(po + 16 * i), _mm_shuffle_epi8(out[i], SA_BSW128));
    }
    if (b < N) {
        uint8_t sb[96], sx[96];
        memcpy(sb, ls + B + 48u * b, 48); memset(sb + 48, 0, 48);
        memcpy(sx, ls + X + 48u * b, 48); memset(sx + 48, 0, 48);
        const V8 acc = b18B80(0, sb, sx, out);
        if (__builtin_expect(_mm256_movemask_epi8(_mm256_cmpgt_epi32(acc, v8_set1(0x7F7FFFFEu))) != 0, 0)) { __atomic_fetch_add(&s_exact[K_18B80], 1, __ATOMIC_RELAXED); b18B80_exact(sb, sx, out); }
        uint8_t* po = ls + O + 48u * b;
        for (int i = 0; i < 3; i++) _mm_storeu_si128((__m128i*)(po + 16 * i), _mm_shuffle_epi8(out[i], SA_BSW128));
    }
    *items += N;
    return 1;
}

/* ------------------------------------------------------------------ 0x13FC0: quad copy */
/* r3 = dst, r4 = src, r5 = quads: (r5 >> 3) blocks of eight quads (all eight loads before the eight stores),
 * then r5 & 7 single quads; leaves r3 = src past the copy (all four words, as the SPU code computes it).
 * Addresses as the SPU's lqd/stqd take them: the quad, the local store wrapping at 256 KB. */
static int k13FC0(u128* g, uint8_t* ls, long long* items)
{
    const uint32_t D = g[3]._u32[0], S = g[4]._u32[0], Q = g[5]._u32[0];
    const uint32_t nb = Q >> 3, rem = Q & 7u;
    uint32_t d = D, s = S;
    /* (an1, PS3_NATIVE_ANIM_QCOPY) the quads [S, S + 16 Q) and [D, D + 16 Q) (as lqd / stqd take them: the quad
     * addresses S & ~15 + 16 k) inside the local store and apart: then the loops below write exactly the bytes one
     * copy writes (no store meets a later load), so one memcpy */
    if (__builtin_expect(s_qcopy, 1) && Q <= 0x4000u) {
        const uint32_t s0 = S & 0x3FFF0u, d0 = D & 0x3FFF0u, nby = 16u * Q;
        if (s0 + nby <= SPU_LS_SIZE && d0 + nby <= SPU_LS_SIZE && (s0 + nby <= d0 || d0 + nby <= s0)) {
            memcpy(ls + d0, ls + s0, nby);
            s += nby; d += nby;
            goto done;
        }
    }
    for (uint32_t b = 0; b < nb; b++) {
        __m128i t[8];
        for (int k = 0; k < 8; k++) t[k] = _mm_loadu_si128((const __m128i*)(ls + ((s + 16u * (uint32_t)k) & 0x3FFF0u)));
        for (int k = 0; k < 8; k++) _mm_storeu_si128((__m128i*)(ls + ((d + 16u * (uint32_t)k) & 0x3FFF0u)), t[k]);
        s += 128u; d += 128u;
    }
    for (uint32_t k = 0; k < rem; k++) {
        const __m128i t = _mm_loadu_si128((const __m128i*)(ls + (s & 0x3FFF0u)));
        _mm_storeu_si128((__m128i*)(ls + (d & 0x3FFF0u)), t);
        s += 16u; d += 16u;
    }
done:
    (void)s; (void)d;
    for (int i = 0; i < 4; i++)   /* the remainder loop runs on word 0's count and steps every word */
        g[3]._u32[i] = g[4]._u32[i] + (nb ? ((g[5]._u32[i] >> 3) << 7) : 0u) + 16u * rem;   /* the block loop ran: (r5 >> 3) << 7 per word */
    *items += Q;
    return 1;
}

/* ------------------------------------------------------------------ 0x1D8E8 / 0x1DAC0: memmove, memset */
/* The module's memmove(r3 = dst, r4 = src, r5 = bytes) and memset(r3 = dst, byte 3 of r4, r5 = bytes): whatever the
 * alignment they write exactly the bytes [dst, dst + n) (merged quads at the ends) and leave r3 = dst. */
static int k1D8E8(u128* g, uint8_t* ls, long long* items)
{
    const uint32_t D = g[3]._u32[0], S = g[4]._u32[0], n = g[5]._u32[0];
    if (!n) return 1;
    if (n > 0x40000u || D > 0x40000u - n || S > 0x40000u - n) { a218_warn_once(9, "0x1D8E8 memmove dst 0x%X src 0x%X n 0x%X wraps: lifted", D, S, n); return 0; }
    memmove(ls + D, ls + S, n);
    *items += n;
    return 1;
}
static int k1DAC0(u128* g, uint8_t* ls, long long* items)
{
    const uint32_t D = g[3]._u32[0], n = g[5]._u32[0];
    if (!n) return 1;
    if (n > 0x40000u || D > 0x40000u - n) { a218_warn_once(10, "0x1DAC0 memset dst 0x%X n 0x%X wraps%s: lifted", D, n, 0); return 0; }
    memset(ls + D, (int)(g[4]._u32[0] & 0xFFu), n);
    *items += n;
    return 1;
}

/* ------------------------------------------------------------------ 0x17280: blend two float-channel arrays */
/* (deck, j218, 2026-11-19) The companion of 0x16320 (its caller 0x145C8 calls it right after the blend, L45288): the
 * same blend factor and new weight bytes per channel (one float a channel, a group = one quad of four), the float
 * lerped as 0x16320's translations are, a zero weight byte taking the other array's float (B's where A's byte is zero,
 * else A's where B's is), and where bit 0 of the channel's flag byte is set the result clamped to [0, 1]:
 *   r3 = destination floats, r4 = new weight bytes, r5 = A floats, r6 = A's weight bytes (0: all 255),
 *   r7 = B floats, r8 = B's weight bytes (0: all 255), r9 = flag bytes (0: none), r10 = t, r11 = floats;
 * the loop runs (n + 3) / 4 whole groups (the padding lanes computed and stored like the others). No spills, no
 * register a caller keeps. The model (argument map, the take / clamp order) is the Switch fork's j218_chan
 * (github.com/4evry1/infamous2-port-NX, switch/natives/job218_native.c, MIT; it checked it against the lifted code
 * there); the arithmetic here is b16320's own statements (the weights verbatim, the lerp as its translation lerp),
 * raw with the magnitudes gathered, FL at the stores, the exact per-op form when a lane reaches FLT_MAX. */
SA_INLINE V8 c17280(const int EX, V8 va, V8 vb, V8 byteA, V8 byteB, V8 flg, V8 T, V8* out, uint8_t wout[8])
{
    V8 acc_ = v8_zero(); V8* acc = &acc_;
    const V8 zA = _mm256_cmpeq_epi32(byteA, v8_zero()), zB = _mm256_cmpeq_epi32(byteB, v8_zero());
    /* -- b16320's weight statements, verbatim -- */
    const V8 fa = FM(v8_cuflt_small(byteA, 147), v8_set1(C_W255));
    const V8 fb = FM(v8_cuflt_small(byteB, 147), v8_set1(C_W255));
    const V8 m26 = FM(T, fb);
    const V8 m28 = FS(FMA(T, fa, fb), fa);
    const V8 gt = v8_fcgt(fb, fa);
    const V8 num = v8_selw(m26, m28, gt);
    const V8 den = FL(v8_selw(fa, fb, gt));
    const V8 zAB = _mm256_and_si256(zA, zB);
    V8 acc3_ = v8_zero();
    acc = &acc3_;
    const V8 e0 = v8_fi(den, v8_frest(den));
    const V8 rc = FMA(FNMS(den, e0, v8_set1(C_ONE)), e0, e0);
    const V8 s = v8_selw(FM(num, rc), v8_zero(), zAB);
    acc = &acc_;
    acc_ = _mm256_max_epu32(acc_, _mm256_andnot_si256(zAB, acc3_));
    const V8 w = FNMS(fa, s, FMA(fb, s, fa));
    V8 wi = v8_cflts(FMA(w, v8_set1(C_Q255), v8_set1(C_QRND)), 165);
    wi = v8_selw(wi, v8_set1(255), _mm256_cmpgt_epi32(wi, v8_set1(255)));
    wi = v8_selw(wi, v8_zero(), _mm256_cmpgt_epi32(v8_zero(), wi));
    {
        const __m256i pk = _mm256_shuffle_epi8(wi, _mm256_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                                                    0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1));
        const uint32_t lo = (uint32_t)_mm_cvtsi128_si32(_mm256_castsi256_si128(pk));
        const uint32_t hi = (uint32_t)_mm_cvtsi128_si32(_mm256_extracti128_si256(pk, 1));
        memcpy(wout, &lo, 4); memcpy(wout + 4, &hi, 4);
    }
    /* -- the float: A + s B - s A, the takes, the clamp -- */
    V8 r = FL(FNMS(va, s, FMA(vb, s, va)));
    r = v8_selw(r, va, zB);
    r = v8_selw(r, vb, zA);
    V8 cl = v8_selw(r, v8_set1(C_ONE), v8_fcgt(r, v8_set1(C_ONE)));
    cl = v8_selw(cl, v8_zero(), v8_fcgt(v8_zero(), r));
    *out = v8_selw(r, cl, _mm256_cmpeq_epi32(_mm256_and_si256(flg, v8_set1(1)), v8_set1(1)));
    return acc_;
}
static __attribute__((noinline)) void c17280_exact(V8 va, V8 vb, V8 byteA, V8 byteB, V8 flg, V8 T, V8* out, uint8_t w[8])
{
    (void)c17280(1, va, vb, byteA, byteB, flg, T, out, w);
}
static int k17280(u128* g, uint8_t* ls, long long* items)
{
    const uint32_t D = g[3]._u32[0], WO = g[4]._u32[0], A = g[5]._u32[0], WA = g[6]._u32[0], B = g[7]._u32[0];
    const uint32_t WB = g[8]._u32[0], FG = g[9]._u32[0], N = g[11]._u32[0];
    if (!N) return 1;
    if (N > 0x10000u) { a218_warn_once(11, "0x17280 count 0x%X: lifted%s%s", N, 0, 0); return 0; }
    const uint32_t NG = (N + 3u) >> 2;
    if (((D | A | B) & 15u) || ((WO | WA | WB | FG) & 3u)) {
        a218_warn_once(12, "0x17280 unaligned arrays (dst 0x%X A 0x%X B 0x%X): lifted", D, A, B);
        return 0;
    }
    /* written: the floats (in place over A or B, or apart) and the weights (in place over A's or B's, or apart);
     * read: A, B, both weight arrays, the flags */
    const a218_rng r[7] = { { D, D + 16u * NG, 1 }, { WO, WO + 4u * NG, 1 },
                            { A != D ? A : 0, A != D ? A + 16u * NG : 0, 0 }, { B != D ? B : 0, B != D ? B + 16u * NG : 0, 0 },
                            { WA && WA != WO ? WA : 0, WA && WA != WO ? WA + 4u * NG : 0, 0 },
                            { WB && WB != WO ? WB : 0, WB && WB != WO ? WB + 4u * NG : 0, 0 },
                            { FG ? FG : 0, FG ? FG + 4u * NG : 0, 0 } };
    if (!a218_ranges_ok(r, 7)) {
        a218_warn_once(13, "0x17280 arrays overlap or wrap (dst 0x%X A 0x%X B 0x%X): lifted", D, A, B);
        return 0;
    }
    const V8 T = v8_set1(g[10]._u32[0]);
    for (uint32_t gi = 0; gi < NG; gi += 2) {
        const int two = gi + 1 < NG;   /* the last group alone: its partner lanes get weights 255 and no flag */
        uint8_t ba[8], bb[8], bf[8];
        memset(ba, 0xFF, 8); memset(bb, 0xFF, 8); memset(bf, 0, 8);
        const uint32_t nb = two ? 8u : 4u;
        if (WA) memcpy(ba, ls + WA + 4u * gi, nb);
        if (WB) memcpy(bb, ls + WB + 4u * gi, nb);
        if (FG) memcpy(bf, ls + FG + 4u * gi, nb);
        const V8 byteA = _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)ba));
        const V8 byteB = _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)bb));
        const V8 flg = _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)bf));
        const V8 va = two ? sa_ld8(ls, A + 16u * gi, A + 16u * gi + 16u) : _mm256_castsi128_si256(sa_ld4(ls, A + 16u * gi));
        const V8 vb = two ? sa_ld8(ls, B + 16u * gi, B + 16u * gi + 16u) : _mm256_castsi128_si256(sa_ld4(ls, B + 16u * gi));
        V8 o; uint8_t w[8];
        const V8 acc = c17280(0, two ? va : _mm256_inserti128_si256(va, _mm_setzero_si128(), 1),
                              two ? vb : _mm256_inserti128_si256(vb, _mm_setzero_si128(), 1), byteA, byteB, flg, T, &o, w);
        if (__builtin_expect(_mm256_movemask_epi8(_mm256_cmpgt_epi32(acc, v8_set1(0x7F7FFFFEu))) != 0, 0)) {
            __atomic_fetch_add(&s_exact[K_17280], 1, __ATOMIC_RELAXED);
            c17280_exact(two ? va : _mm256_inserti128_si256(va, _mm_setzero_si128(), 1),
                         two ? vb : _mm256_inserti128_si256(vb, _mm_setzero_si128(), 1), byteA, byteB, flg, T, &o, w);
        }
        sa_st4(ls, D + 16u * gi, _mm256_castsi256_si128(o));
        if (two) sa_st4(ls, D + 16u * gi + 16u, _mm256_extracti128_si256(o, 1));
        memcpy(ls + WO + 4u * gi, w, nb);
    }
    *items += N;
    return 1;
}

/* ------------------------------------------------------------------ 0x4F60: 3x4 -> 4x4, backwards */
/* (an1, 2026-11-25; written by j218 on 2026-11-19 as work/bench/j218-4f60-kernel.c.txt, not built then: the native
 * registry was full) The finalize's last step before the world-matrix PUT (called once a job at 0x59E8, r3 = n, r4 =
 * source 3x4 records (48 bytes), r5 = destination 4x4 records (64 bytes), in place in every call): from the last record
 * to the first, three lqd of the record, eight shufb with the module's pattern quads (0x1DC80, 0x1DC90) and the
 * constant row at 0x1DCA0, four stqd. Pure byte moves: the patterns are read from the local store at each call and
 * composed into one byte map per output quad (shufb's special selectors included), so the output is the SPU's byte for
 * byte; the order (a record's loads, then its stores, last record first) is the SPU loop's, which makes the in-place
 * expansion safe. The loop is a do-while (n = 0 would run once on the record before the array): n = 0 and unaligned or
 * wrapping arrays go to the lifted code. A leaf without stack use; the caller reads no register after it.
 * PS3_NATIVE_ANIM_4F60=0 (or PS3_NATIVE_ANIM_OFF=4F60): the lifted function. */
static void s4f_shufb(const int16_t* a, const int16_t* b, const uint8_t* c, int16_t* out)
{
    /* sources: 0..47 = the record's bytes, 0x100 | v = the constant byte v */
    for (int i = 0; i < 16; i++) {
        const uint8_t x = c[i];
        if (x & 0x80) out[i] = (int16_t)(0x100 | ((x & 0xE0) == 0xE0 ? 0x80 : (x & 0xC0) == 0xC0 ? 0xFF : 0x00));
        else out[i] = (x & 0x10) ? b[x & 15] : a[x & 15];
    }
}
static int k4F60(u128* g, uint8_t* ls, long long* items)
{
    const uint32_t N = g[3]._u32[0], S = g[4]._u32[0], Dd = g[5]._u32[0];
    if (N == 0 || N > 0x1000u || ((S | Dd) & 15u) || S + 48u * N > SPU_LS_SIZE || Dd + 64u * N > SPU_LS_SIZE) {
        a218_warn_once(14, "0x4F60 n 0x%X src 0x%X dst 0x%X: lifted", N, S, Dd);
        return 0;
    }
    /* in place from the end: a later record's stores must not reach an earlier record's source before it is read */
    if (!(Dd == S || S + 48u * N <= Dd || Dd + 64u * N <= S)) {
        a218_warn_once(15, "0x4F60 overlapping arrays (n 0x%X src 0x%X dst 0x%X): lifted", N, S, Dd);
        return 0;
    }
    /* the byte map of the four output quads (r15 -> +0, r16 -> +0x10, r3 -> +0x20, r5 -> +0x30) */
    const uint8_t* p12 = ls + 0x1DC80u; const uint8_t* p11 = ls + 0x1DC90u; const uint8_t* p14 = ls + 0x1DCA0u;
    int16_t q0[16], q1[16], q2[16], q14[16], r20[16], r19[16], r17[16], r18[16], o[4][16];
    for (int i = 0; i < 16; i++) { q0[i] = (int16_t)i; q1[i] = (int16_t)(16 + i); q2[i] = (int16_t)(32 + i); q14[i] = (int16_t)(0x100 | p14[i]); }
    s4f_shufb(q1, q14, p11, r20); s4f_shufb(q0, q2, p11, r19); s4f_shufb(q0, q2, p12, r17); s4f_shufb(q1, q14, p12, r18);
    s4f_shufb(r19, r20, p11, o[3]); s4f_shufb(r19, r20, p12, o[2]); s4f_shufb(r17, r18, p11, o[1]); s4f_shufb(r17, r18, p12, o[0]);
    uint8_t m[4][3][16], k[4][16];
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 16; i++) {
            const int16_t v = o[j][i];
            for (int q = 0; q < 3; q++) m[j][q][i] = (v < 0x100 && v / 16 == q) ? (uint8_t)(v & 15) : 0x80u;
            k[j][i] = v >= 0x100 ? (uint8_t)(v & 0xFF) : 0u;
        }
    __m128i M[4][3], K[4];
    for (int j = 0; j < 4; j++) {
        for (int q = 0; q < 3; q++) M[j][q] = _mm_loadu_si128((const __m128i*)m[j][q]);
        K[j] = _mm_loadu_si128((const __m128i*)k[j]);
    }
    for (uint32_t i = N; i-- > 0; ) {
        const uint8_t* src = ls + S + 48u * i;
        uint8_t* dst = ls + Dd + 64u * i;
        const __m128i a = _mm_loadu_si128((const __m128i*)src), b = _mm_loadu_si128((const __m128i*)(src + 16)),
                      c = _mm_loadu_si128((const __m128i*)(src + 32));
        __m128i out[4];
        for (int j = 0; j < 4; j++)
            out[j] = _mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(a, M[j][0]), _mm_shuffle_epi8(b, M[j][1])),
                                  _mm_or_si128(_mm_shuffle_epi8(c, M[j][2]), K[j]));
        _mm_storeu_si128((__m128i*)(dst + 48), out[3]); _mm_storeu_si128((__m128i*)(dst + 32), out[2]);
        _mm_storeu_si128((__m128i*)(dst + 16), out[1]); _mm_storeu_si128((__m128i*)dst, out[0]);
    }
    *items += N;
    return 1;
}

/* ------------------------------------------------------------------ the entry points */
typedef int (*a218_kernel)(u128* g, uint8_t* ls, long long* items);
static int k16320_(u128* g, uint8_t* ls, long long* it) { return k16320(g, ls, it); }
static int k17780_(u128* g, uint8_t* ls, long long* it) { return k17780(g, ls, it); }
static int k18B80_(u128* g, uint8_t* ls, long long* it) { return k18B80(g, ls, it); }
static const a218_kernel s_kfn[K_N] = { k16320_, k17780_, k18B80_, k13FC0, k1D8E8, k1DAC0, k17280, k4F60 };

static __attribute__((noinline, cold)) int a218_check(spu_context* ctx, int k)
{
    /* the rewrite on a copy, then the lifted function on the real state; compare */
    static _Thread_local uint8_t* t_ls;
    if (!t_ls && !(t_ls = (uint8_t*)malloc(SPU_LS_SIZE))) return 0;
    memcpy(t_ls, ctx->ls, SPU_LS_SIZE);
    u128 t_g[128];
    memcpy(t_g, ctx->gpr, sizeof t_g);
    long long it = 0;
    const int ran = s_kfn[k](t_g, t_ls, &it);
    a218_lifted_fn fn = spu_lookup(s_kaddr[k], ctx->resident_ovl);
    if (!fn) return 0;
    const int32_t si = (int32_t)ctx->image_id;
    const uint32_t r0 = ctx->gpr[0]._u32[0];
    t_bypass = 1;
    ctx->host_depth++; fn(ctx); spu_drain_call(ctx, r0); ctx->host_depth--;
    spu_img_restore(ctx, si);
    t_bypass = 0;
    if (ran) {
        __atomic_fetch_add(&s_chk[k], 1, __ATOMIC_RELAXED);
        if (memcmp(&t_g[3], &ctx->gpr[3], 16) && k == K_13FC0) {
            const long long nb = __atomic_add_fetch(&s_bad[k], 1, __ATOMIC_RELAXED);
            if (nb <= 16) fprintf(stderr, "[native-218] CHECK %s: r3 native %08X lifted %08X\n", s_kname[k], t_g[3]._u32[0], ctx->gpr[3]._u32[0]);
        } else if (memcmp(t_ls, ctx->ls, SPU_LS_SIZE)) {
            uint32_t a = 0, lines = 0, first = 0;
            for (a = 0; a < SPU_LS_SIZE; a += 16)
                if (memcmp(t_ls + a, ctx->ls + a, 16)) { if (!lines) first = a; lines++; }
            uint32_t b = first; while (t_ls[b] == ctx->ls[b]) b++;
            const long long nb = __atomic_add_fetch(&s_bad[k], 1, __ATOMIC_RELAXED);
            if (nb <= 16)
                fprintf(stderr, "[native-218] CHECK %s differs: %u line(s), first byte LS 0x%05X native %02X lifted %02X (r3 %05X r4 %05X r7 %05X r8 %05X N %u)\n",
                        s_kname[k], lines, b, t_ls[b], ctx->ls[b], ctx->gpr[3]._u32[0], ctx->gpr[4]._u32[0],
                        ctx->gpr[7]._u32[0], ctx->gpr[8]._u32[0], ctx->gpr[10]._u32[0]);
        }
    }
    ctx->pc = ctx->gpr[0]._u32[0];
    return 1;
}

static inline int a218_entry(spu_context* ctx, int k)
{
    const int m = a218_mode();
    if (!m || t_bypass || s_koff[k]) return 0;
    if (__builtin_expect(m == 2, 0)) {   /* check one call in PS3_NATIVE_ANIM_CHECK (default every call); the others run native */
        static _Thread_local unsigned t_cn;
        if (++t_cn >= (unsigned)s_check_every) {
            t_cn = 0;
            const int r = a218_check(ctx, k);
            static _Thread_local unsigned t_nc;
            if (s_stats && (++t_nc & 255) == 0) a218_stats_print(ps3_ms_now());
            return r;
        }
    }
    const unsigned long long c0 = __rdtsc();
    long long it = 0;
    const int r = s_kfn[k](ctx->gpr, ctx->ls, &it);
    const unsigned long long c1 = __rdtsc();
    if (s_stats) {
        static _Thread_local unsigned t_n;
        if (__builtin_expect(s_sbatch, 1)) {
            /* (an1, PS3_NATIVE_STATS_BATCH) this thread's counts, added to the shared ones every 256 calls: three atomic
             * adds on shared cache lines a call were a line transfer between the pool threads each */
            static _Thread_local long long t_c[K_N], t_it[K_N], t_cy[K_N];
            if (r) { t_c[k]++; t_it[k] += it; t_cy[k] += (long long)(c1 - c0); }
            else __atomic_fetch_add(&s_decl[k], 1, __ATOMIC_RELAXED);
            if ((++t_n & 255) == 0) {
                for (int j = 0; j < K_N; j++)
                    if (t_c[j]) {
                        __atomic_fetch_add(&s_calls[j], t_c[j], __ATOMIC_RELAXED);
                        __atomic_fetch_add(&s_items[j], t_it[j], __ATOMIC_RELAXED);
                        __atomic_fetch_add(&s_cyc[j], t_cy[j], __ATOMIC_RELAXED);
                        t_c[j] = t_it[j] = t_cy[j] = 0;
                    }
                a218_stats_print(ps3_ms_now());
            }
        } else {
            if (r) {
                __atomic_fetch_add(&s_calls[k], 1, __ATOMIC_RELAXED);
                __atomic_fetch_add(&s_items[k], it, __ATOMIC_RELAXED);
                __atomic_fetch_add(&s_cyc[k], (long long)(c1 - c0), __ATOMIC_RELAXED);
            } else __atomic_fetch_add(&s_decl[k], 1, __ATOMIC_RELAXED);
            if ((++t_n & 255) == 0) a218_stats_print(ps3_ms_now());
        }
    }
    return r;
}
static int e16320(spu_context* ctx) { return a218_entry(ctx, K_16320); }
static int e17780(spu_context* ctx) { return a218_entry(ctx, K_17780); }
static int e18B80(spu_context* ctx) { return a218_entry(ctx, K_18B80); }
static int e13FC0(spu_context* ctx) { return a218_entry(ctx, K_13FC0); }
static int e1D8E8(spu_context* ctx) { return a218_entry(ctx, K_1D8E8); }
static int e1DAC0(spu_context* ctx) { return a218_entry(ctx, K_1DAC0); }
static int e17280(spu_context* ctx) { return a218_entry(ctx, K_17280); }
static int e4F60(spu_context* ctx) { return a218_entry(ctx, K_4F60); }

/* (deck-merge) J218_PICK: whose native takes 0x16320 (blend), 0x17780 (pose -> 3x4) and 0x18B80 (palette), both
 * rewrites have one (this file and natives/spu/{job218_native.c,native_218.c}); spu_native_entry runs the FIRST
 * registered native of an address and never a second one, so each address is registered by one file only.
 * Three letters in that order, o = ours (job218_native.c), t = upstream's (native_218.c), e.g. J218_PICK=ott;
 * "ours" / "theirs" = all three. Default J218_PICK_DEFAULT. The other functions are one file's only (ours 0x179C0,
 * 0x5814, 0x18EC0; upstream's 0x13FC0, 0x1D8E8, 0x1DAC0) and always registered. */
#define J218_PICK_DEFAULT "ttt"
static int j218_pick_theirs(int k)
{
    const char* e = getenv("J218_PICK");
    if (!e || !*e) e = J218_PICK_DEFAULT;
    if (!strcmp(e, "ours")) return 0;
    if (!strcmp(e, "theirs")) return 1;
    const char* d = J218_PICK_DEFAULT;
    const char c = (int)strlen(e) > k ? e[k] : d[k];
    return c == 't' || c == 'T';
}
__attribute__((constructor)) static void a218_register(void)
{
    if (j218_pick_theirs(0)) spu_native_register(ANIM_IMAGE, 0x16320u, e16320);
    if (j218_pick_theirs(1)) spu_native_register(ANIM_IMAGE, 0x17780u, e17780);
    if (j218_pick_theirs(2)) spu_native_register(ANIM_IMAGE, 0x18B80u, e18B80);
    spu_native_register(ANIM_IMAGE, 0x13FC0u, e13FC0);
    spu_native_register(ANIM_IMAGE, 0x1D8E8u, e1D8E8);
    spu_native_register(ANIM_IMAGE, 0x1DAC0u, e1DAC0);
    spu_native_register(ANIM_IMAGE, 0x17280u, e17280);   /* (deck, j218) */
    spu_native_register(ANIM_IMAGE, 0x4F60u, e4F60);     /* (an1) */
}
