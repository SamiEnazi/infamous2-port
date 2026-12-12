/* audio_stretch.h (agent st1, 2026-11-30): the time stretcher of PS3_AUDIO_HOLD_STRETCH (cellAudio.c; docs/AUDIO_TIMING.md
 * section 11). Header only: cellAudio.c includes it, and so does the offline harness (work/bench/st1/sttest.c), so the
 * engine and the sound checks run the same code.
 *
 * What it does. When the title's audio writer runs late, the mixer plays the title's blocks a little longer, so it takes
 * them more slowly and the writer catches up before the buffer reaches its floor (where the pad, PS3_AUDIO_HOLD_PAD,
 * would feed silence). The stretch keeps the pitch: it is WSOLA (waveform-similarity overlap-add) in its sparse form.
 * Most blocks go through untouched; now and then one block is spliced: the mixer finds, by a similarity search, the lag L
 * (2.7..13.3 ms) at which the block's 256 frames best match the sound L frames earlier, cross-fades the block into that
 * earlier sound over the block's 256 frames (a raised-cosine fade: one overlap-add), and then plays on from there to the
 * block's end. The block comes out 256 + L frames long: L frames of the title's own sound, repeated where it repeats best
 * (a whole number of pitch periods for a voice or a note). The ratio r sets how often: r = 1.04 adds 256 x 0.04 = 10.24
 * frames of credit a block, and a splice spends L of it. No samples are held back: each block leaves in the same pass
 * as it was mixed, so the stretcher adds no delay of its own.
 *
 * At r = 1 it is a plain bypass: ast_block() returns 0 and writes nothing; the caller plays the mixed block itself, as
 * before (the only work is the copy of the block into the history, a read).
 *
 * The match: normalised cross-correlation of the mono sum (L + R) over the block's 256 frames, first on a 4x box-filtered
 * copy (lags in steps of 4), then at full rate +-3 frames around the best. A poor match (a transient, a change of sound)
 * defers the splice: the bar starts at 0.7 and falls 0.1 a deferred block, so a splice waits at most 7 blocks (37 ms)
 * for a good place. Two digital silences match perfectly. */
#ifndef AUDIO_STRETCH_H
#define AUDIO_STRETCH_H
#include <math.h>
#include <string.h>

#define AST_BLOCK   256u                       /* frames in a mixed block (cellAudio's CELL_AUDIO_BLOCK_SAMPLES) */
#define AST_LMIN    128u                       /* the shortest repeat: 2.67 ms */
#define AST_LMAX    640u                       /* the longest repeat: 13.3 ms (a 75 Hz period) */
#define AST_HIST    AST_LMAX                   /* history frames kept, oldest first */
#define AST_OUT_MAX (AST_BLOCK + AST_LMAX)     /* the longest block out */

typedef struct {
    float    hist[AST_HIST * 2];               /* the last AST_HIST frames mixed before the current block (stereo) */
    unsigned avail;                            /* frames of hist that the output played without a break (a pad resets it) */
    double   credit;                           /* frames of stretch owed (> 0) or given ahead (< 0) */
    unsigned deferred;                         /* blocks a splice was owed but no good match was found */
    float    cc;                               /* the last splice's match (normalised cross-correlation) */
} ast_state;

static float s_ast_win[AST_BLOCK];             /* the fade-in: 0.5 - 0.5 cos(pi (n + 0.5) / 256) */

static void ast_init(ast_state* s)
{
    memset(s, 0, sizeof *s);
    if (s_ast_win[AST_BLOCK - 1] == 0.0f)
        for (unsigned n = 0; n < AST_BLOCK; n++)
            s_ast_win[n] = (float)(0.5 - 0.5 * cos(3.14159265358979323846 * ((double)n + 0.5) / (double)AST_BLOCK));
}

/* the output broke (a pad of silence, the stretch switched off): no splice reaches back across it, and no credit owed */
static void ast_break(ast_state* s)
{
    s->avail = 0;
    if (s->credit > 0.0) s->credit = 0.0;
    s->deferred = 0;
}

/* the block into the history (after it was played) */
static void ast_push(ast_state* s, const float* blk)
{
    memmove(s->hist, s->hist + AST_BLOCK * 2, (AST_HIST - AST_BLOCK) * 2 * sizeof(float));
    memcpy(s->hist + (AST_HIST - AST_BLOCK) * 2, blk, AST_BLOCK * 2 * sizeof(float));
    s->avail = s->avail + AST_BLOCK > AST_HIST ? AST_HIST : s->avail + AST_BLOCK;
}

/* frame i of the stream, relative to the block's start (i < 0: the history), channel c */
static inline float ast_x(const ast_state* s, const float* blk, int i, int c)
{
    return i >= 0 ? blk[i * 2 + c] : s->hist[(AST_HIST + i) * 2 + c];
}

static double ast_ncc(double ab, double aa, double bb)
{
    const double tiny = 1e-12;
    if (aa < tiny && bb < tiny) return 1.0;    /* two silences */
    if (aa < tiny || bb < tiny) return 0.0;
    return ab / sqrt(aa * bb);
}

/* the splice: the best lag in [AST_LMIN, lmax] (and within the history); 0 = none (no room, or the best match < thr).
 * With L > 0, out = 256 + L frames: the block cross-faded into the sound L frames earlier, then on to the block's end. */
static unsigned ast_splice(ast_state* s, const float* blk, float* out, unsigned lmax, float thr)
{
    unsigned lhi = lmax < s->avail ? lmax : s->avail;
    if (lhi > AST_LMAX) lhi = AST_LMAX;
    if (lhi < AST_LMIN) return 0;
    /* the mono sum over [-lhi, 256), and its 4x box filter over the whole groups of 4 from the block's start back */
    float m[AST_HIST + AST_BLOCK];
    float* const m0 = m + lhi;                 /* m0[i] = frame i (i >= -lhi) */
    for (int i = -(int)lhi; i < (int)AST_BLOCK; i++) m0[i] = ast_x(s, blk, i, 0) + ast_x(s, blk, i, 1);
    const int g = (int)(lhi / 4u);             /* groups of 4 before the block */
    float d[(AST_HIST + AST_BLOCK) / 4];
    float* const d0 = d + g;                   /* d0[t] = frames 4t .. 4t + 3, t >= -g */
    for (int t = -g; t < (int)(AST_BLOCK / 4u); t++)
        d0[t] = m0[4 * t] + m0[4 * t + 1] + m0[4 * t + 2] + m0[4 * t + 3];
    double aa = 0.0;
    for (int t = 0; t < (int)(AST_BLOCK / 4u); t++) aa += (double)d0[t] * d0[t];
    const int k_lo = (int)((AST_LMIN + 3u) / 4u), k_hi = g;
    int best_k = -1; double best = -2.0;
    double bb = 0.0;                           /* sum of d0[t - k]^2, t = 0..63, kept as k grows */
    for (int t = 0; t < (int)(AST_BLOCK / 4u); t++) bb += (double)d0[t - k_lo] * d0[t - k_lo];
    for (int k = k_lo; k <= k_hi; k++) {
        if (k > k_lo) {                        /* slide: drop t - k = 63 - (k - 1), add t - k = -k */
            const double o = d0[(int)(AST_BLOCK / 4u) - k], n = d0[-k];
            bb += n * n - o * o;
            if (bb < 0.0) bb = 0.0;
        }
        double ab = 0.0;
        for (int t = 0; t < (int)(AST_BLOCK / 4u); t++) ab += (double)d0[t] * d0[t - k];
        const double c = ast_ncc(ab, aa, bb);
        if (c > best) { best = c; best_k = k; }
    }
    if (best_k < 0) return 0;
    /* full rate, +-3 frames around the best coarse lag */
    double aa1 = 0.0;
    for (int i = 0; i < (int)AST_BLOCK; i++) aa1 += (double)m0[i] * m0[i];
    int lo = best_k * 4 - 3, hi = best_k * 4 + 3;
    if (lo < (int)AST_LMIN) lo = (int)AST_LMIN;
    if (hi > (int)lhi) hi = (int)lhi;
    int L = 0; double bestc = -2.0;
    for (int l = lo; l <= hi; l++) {
        double ab = 0.0, bb1 = 0.0;
        for (int i = 0; i < (int)AST_BLOCK; i++) { const double b = m0[i - l]; ab += (double)m0[i] * b; bb1 += b * b; }
        const double c = ast_ncc(ab, aa1, bb1);
        if (c > bestc) { bestc = c; L = l; }
    }
    if (L <= 0 || bestc < (double)thr) return 0;
    s->cc = (float)bestc;
    /* out: n < 256: (1 - w) x(n) + w x(n - L); n in [256, 256 + L): x(n - L). The weights sum to 1, so no sample of
     * the fade steps further than its two sources do (a level-keeping gain for poor matches was tried offline: it
     * removed the fade's dip, up to -3.7 dB, but made steps up to 0.04 larger than the source's; not kept) */
    for (int n = 0; n < (int)AST_BLOCK; n++) {
        const float w = s_ast_win[n];
        for (int c = 0; c < 2; c++)
            out[n * 2 + c] = (1.0f - w) * blk[n * 2 + c] + w * ast_x(s, blk, n - L, c);
    }
    for (int n = (int)AST_BLOCK; n < (int)AST_BLOCK + L; n++)
        for (int c = 0; c < 2; c++) out[n * 2 + c] = ast_x(s, blk, n - L, c);   /* n - L < 0 when L > 256: the history */
    return (unsigned)L;
}

/* one mixed block (256 stereo frames) through the stretcher at the ratio r (1 = a bypass). Returns L: 0 = the caller
 * plays blk as it is (out untouched); > 0 = out holds 256 + L frames to play instead. lmax: the most frames the device
 * queue may take on top of the block. rmax: while r = 1, credit given ahead (< 0) comes back at rmax's rate, so a new
 * episode can splice at once again. */
static unsigned ast_block(ast_state* s, const float* blk, float* out, double r, unsigned lmax, double rmax)
{
    unsigned L = 0;
    if (r > 1.0) {
        s->credit += (double)AST_BLOCK * (r - 1.0);
        const unsigned reach = lmax < s->avail ? lmax : s->avail;
        if (s->credit > 0.0 && reach >= AST_LMIN) {   /* the first block of an episode splices at once: the time comes first */
            const float thr = s->deferred >= 7u ? -2.0f : 0.7f - 0.1f * (float)s->deferred;
            L = ast_splice(s, blk, out, lmax, thr);
            if (L) { s->credit -= (double)L; s->deferred = 0; } else s->deferred++;
        }
    } else {
        if (s->credit > 0.0) s->credit = 0.0;
        else if (s->credit < 0.0) { s->credit += (double)AST_BLOCK * (rmax - 1.0); if (s->credit > 0.0) s->credit = 0.0; }
        s->deferred = 0;
    }
    ast_push(s, blk);
    return L;
}

#endif /* AUDIO_STRETCH_H */
