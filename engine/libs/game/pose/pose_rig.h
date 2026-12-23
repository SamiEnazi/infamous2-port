/* pose_rig.h -- a character kind's rig as host tables, and what a level of detail needs of it (part of pose_eval.c).
 *
 * A rig (the game's data, big-endian: job218.c says how it is laid out) is read once. Its joints get an order of their own: a joint
 * comes before the ones that move less of the picture, and never before its parent. How much a joint moves: its reach, the way from
 * its parent to the farthest joint that hangs on it. So the joints of a level of detail are a front part of every table.
 * A joint that is left out follows the nearest one that is kept, as in the rest pose: its skinning matrix is that one's.
 *
 * A plan = the program's steps for one level, one set of steps the game has values for, one set of joints something hangs on:
 * walked from the last step back to the first, a step or a joint of a step stays only if something after it reads what it makes. */
#ifndef POSE_RIG_H
#define POSE_RIG_H

#define TOP 0xFFFFu
typedef struct pp_fk { uint16_t c[4], p[4]; uint8_t own, top, unused[2]; } pp_fk;     /* slots: child, parent; bit k: takes the parent's own scale off / the parent is the root */
typedef struct pp_pair { uint16_t c, p; uint8_t own; } pp_pair;                       /* joints; p TOP = the root */
typedef struct pp_step { uint8_t op; int8_t want; uint16_t n; const uint8_t* at; pp_pair* pair; } pp_step;   /* want: which of the steps the game may have values for, -1 = none of those */
typedef struct pp_pstep { uint8_t op, unused; uint16_t n; uint32_t count; const uint8_t* at; pp_fk* fk; } pp_pstep;
typedef struct pp_drop { uint16_t joint, slot, up; } pp_drop;                          /* a joint left out: its slot and the kept one's it follows */

typedef struct pp_plan {
    struct pp_plan* next;
    uint64_t hash, want, need[PP_MAX_JOINTS / 64], keep_[PP_MAX_JOINTS / 64];     /* the key, with lod: the steps, the joints they work on, others that stay */
    uint32_t lod, ngroup, nkept, ndrop, nstep, npair;
    uint16_t* group;                                         /* the fours of slots with a kept joint in them */
    uint8_t* keep;                                           /* bits of each such four */
    pp_drop* drop;
    pp_pstep step[PP_MAX_STEPS];
} pp_plan;

typedef struct pp_rig {
    uint32_t ea, size, sign, tot, N, NU, G, spare, perm;     /* G: fours of animated joints; spare: the slot of a joint number out of range */
    uint8_t *bytes; const uint8_t *end, *par, *comp, *refi, *refq, *mirror_, *swap_, *switch_, *keep01;
    uint32_t nmirror, nswitch, nstep, nwant;
    uint16_t slot[PP_MAX_JOINTS + 1], joint[PP_MAX_JOINTS + 8];
    int16_t up[PP_MAX_JOINTS + 1], over[PP_MAX_JOINTS + 1];  /* the parent; the nearest one above that clips move (between two of those the rig puts joints of its own) */
    uint8_t cls[PP_MAX_JOINTS + 1], own[PP_MAX_JOINTS + 1];
    uint16_t twin[PP_MAX_JOINTS + 1];                        /* the joint it swaps with in a mirrored clip (itself: none) */
    float reach[PP_MAX_JOINTS + 1];
    jnt *rest, *more;                                        /* rest pose by joint (N, rounded up to 4); the joints no clip moves */
    v4 (*ib)[3]; mat* bind;                                  /* by slot: model -> joint (three rows over a point), joint -> model, both of the rest pose */
    pp_step step[PP_MAX_STEPS];
    pp_plan* volatile plans; volatile uint32_t nplans;
    volatile uint64_t roams[PP_MAX_JOINTS / 64];             /* joints a clip that was played carries away from where they rest (pose_bake.h) */
    volatile uint32_t used;                                  /* the frame it was last posed in */
    void* block[4];
} pp_rig;

/* what a class of joints reaches at most (cm), and so which level of detail leaves it out. Class 5: a face's joints (a dozen or
 * more leaves on one joint): they move a centimetre or two */
static const float s_class_reach[6] = { 1e9f, 40.0f, 22.0f, 13.0f, 8.0f, 3.0f };
#define PP_CLASSES 6

static uint32_t mix32(uint32_t h, uint32_t v) { h = (h ^ v) * 0x9E3779B1u; return h ^ h >> 15; }
/* some words of guest data: enough to notice that other data lies there now */
static uint32_t sign_of(const uint8_t* p, uint32_t n)
{
    uint32_t h = n * 0x85EBCA77u, v; const uint32_t head = n < 128 ? n & ~3u : 128;
    for (uint32_t i = 0; i < head; i += 4) { memcpy(&v, p + i, 4); h = mix32(h, v); }
    if (n >= 256) for (uint32_t k = 1; k <= 24; k++) { memcpy(&v, p + (((uint64_t)(n - 4) * k / 24) & ~3ull), 4); h = mix32(h, v); }
    return h ? h : 1;
}
#define NEEDS(j) (need[(j) >> 6] >> ((j) & 63) & 1)
#define NEED(set, j) ((set)[(j) >> 6] |= 1ull << ((j) & 63))
#define UNNEED(set, j) ((set)[(j) >> 6] &= ~(1ull << ((j) & 63)))
#define HAS(set, j) ((set)[(j) >> 6] >> ((j) & 63) & 1)

static void rig_free(pp_rig* r)
{
    if (!r) return;
    for (pp_plan* p = r->plans; p;) { pp_plan* n = p->next; pp_free(p); p = n; }
    for (int i = 0; i < 4; i++) pp_free(r->block[i]);
    pp_free(r);
}

/* the joints of a rig in the order of their classes */
static void rig_order(pp_rig* r)
{
    const uint32_t N = r->N; uint16_t depth[PP_MAX_JOINTS], kids[PP_MAX_JOINTS], leaves[PP_MAX_JOINTS];
    memset(kids, 0, sizeof kids); memset(leaves, 0, sizeof leaves);
    for (uint32_t j = 0; j < N; j++) { r->reach[j] = 0; if (r->over[j] >= 0) kids[r->over[j]]++; }
    for (uint32_t j = 0; j < N; j++) {
        const v4 at = r->bind[j].r[3]; uint32_t d = 0;                 /* (bind lies by joint until the slots are known) */
        for (int32_t a = (int32_t)j; a >= 0 && d < N; a = r->over[a], d++) {
            const float w = r->over[a] >= 0 ? len3(sub4(at, r->bind[r->over[a]].r[3])) : 1e6f;
            if (w > r->reach[a] || !(w == w)) r->reach[a] = w == w ? w : 1e6f;
        }
        /* a joint that rests elsewhere than the skin was made for: clips put it somewhere (a thing held, a target): never left out */
        if (r->up[j] >= 0 && r->up[j] == r->over[j]) {
            const float a = len3(r->rest[j].t), b = len3(sub4(at, r->bind[r->up[j]].r[3]));
            if (!(absf(a - b) < 5.0f)) r->reach[j] = 1e6f;
        }
        depth[j] = (uint16_t)d;
        if (!kids[j] && r->over[j] >= 0) leaves[r->over[j]]++;
    }
    for (uint32_t j = 0; j < N; j++) {
        const float w = r->reach[j] + 4.0f; uint8_t c = 0;             /* (4: the flesh around the joint) */
        while (c < 4 && w < s_class_reach[c + 1]) c++;
        if (N >= 48 && c && !kids[j] && r->over[j] >= 0 && leaves[r->over[j]] >= 12) c = 5;
        if (N < 48) c = 0;                                             /* props: small enough as they are */
        r->cls[j] = c;
    }
    /* a mirrored pose swaps two joints: both or none */
    for (uint32_t k = 0; k < r->nmirror; k++) {
        const uint32_t a = RU(r->mirror_ + 8 * k), b = RU(r->mirror_ + 8 * k + 2);
        if (a < N && b < N) r->cls[a] = r->cls[b] = r->cls[a] < r->cls[b] ? r->cls[a] : r->cls[b];
    }
    for (int pass = 1; pass;) {                                        /* a parent never goes before its child does */
        pass = 0;
        for (uint32_t j = 0; j < N; j++) if (r->over[j] >= 0 && r->cls[r->over[j]] > r->cls[j]) { r->cls[r->over[j]] = r->cls[j]; pass = 1; }
    }
    uint32_t at = 0, most = 0;
    for (uint32_t j = 0; j < N; j++) if (depth[j] > most) most = depth[j];
    for (uint32_t c = 0; c < PP_CLASSES; c++) for (uint32_t d = 0; d <= most; d++) for (uint32_t j = 0; j < N; j++)
        if (r->cls[j] == c && depth[j] == d) { r->slot[j] = (uint16_t)at; r->joint[at++] = (uint16_t)j; }
    for (; at < 4 * r->G; at++) r->joint[at] = 0xFFFF;
    for (uint32_t j = N; j < r->tot; j++) { r->slot[j] = (uint16_t)(4 * r->G + j - N); r->cls[j] = PP_CLASSES; }
    r->slot[r->tot] = (uint16_t)r->spare;
    uint32_t h = N * 31u + r->tot;
    for (uint32_t j = 0; j < N; j++) h = mix32(h, r->slot[j]);
    if (r->nmirror) for (uint32_t k = 0; k < r->nmirror; k++) h = mix32(h, RW(r->mirror_ + 8 * k) ^ RW(r->mirror_ + 8 * k + 4) * 3u);
    for (uint32_t j = 0; j < 12 * N; j++) h = mix32(h, ((const uint32_t*)r->rest)[j]);        /* a clip lies over the rest pose */
    r->perm = h ? h : 1;
}

/* the rig at `ea`: NULL = not one we know (the reason in *why) */
static pp_rig* rig_make(const pp_io* io, uint32_t ea, uint32_t size, int* why)
{
    *why = PP_NO_RIG;
    const uint8_t* g = io->read(io->me, ea, size);
    if (!g || size < 0x40) return NULL;
    pp_rig* r = pp_alloc(sizeof *r);
    if (!r) { *why = PP_NO_MEM; return NULL; }
    memset(r, 0, sizeof *r);
    uint8_t* b = r->bytes = r->block[0] = pp_alloc(size + 64);
    if (!b) { *why = PP_NO_MEM; goto no; }
    memcpy(b, g, size); memset(b + size, 0, 64);
    r->ea = ea; r->size = size; r->sign = sign_of(b, size); r->end = b + size;
    const uint32_t so = 4 + RU(b + 4);
    if (so + 0x30 > size) goto no;
    const uint8_t* sk = b + so;
    const uint32_t tot = r->tot = RU(b), N = r->N = RU(b + 2), NU = r->NU = RU(sk + 0x12), dpo = so + 0x18 + RW(sk + 0x18), ko = so + 0x2C + RW(sk + 0x2C);
    if (RW(sk) != 0x45533033 || !N || tot < N || tot > PP_MAX_JOINTS - 8 || RU(sk + 0x10) != N || NU > 0x400 || dpo > size || dpo + 48 * N > size || ko > size || ko + NU > size) goto no;   /* "ES03" */
    r->G = (N + 3) / 4; r->spare = 4 * r->G + tot - N;
    r->par = b + 0x12 + RU(b + 0x12); r->comp = b + 0x16 + RU(b + 0x16);
    r->refi = RU(b + 0x14) ? b + 0x14 + RU(b + 0x14) : NULL; r->refq = RU(b + 8) ? b + 8 + RU(b + 8) : NULL;
    if (r->par + 2 * tot > r->end || r->comp + (tot + 7) / 8 > r->end || (r->refi && r->refi + tot > r->end)) goto no;
    if (RU(b + 10) && b + 10 + RU(b + 10) + 8 * RU(b + 12) <= r->end) { r->mirror_ = b + 10 + RU(b + 10); r->nmirror = RU(b + 12); }
    if (RU(b + 14)) r->swap_ = b + 14 + RU(b + 14);
    r->nswitch = RU(b + 24); r->switch_ = b + 26 + RU(b + 26);
    if (r->nswitch && r->switch_ + 20 * r->nswitch > r->end) r->nswitch = (uint32_t)(r->switch_ < r->end ? (r->end - r->switch_) / 20 : 0);
    r->keep01 = b + ko;
    for (uint32_t j = 0; j <= tot; j++) r->twin[j] = (uint16_t)j;
    for (uint32_t k = 0; k < r->nmirror; k++) {
        const uint32_t x = RU(r->mirror_ + 8 * k), y = RU(r->mirror_ + 8 * k + 2);
        if (x < N && y < N) { r->twin[x] = (uint16_t)y; r->twin[y] = (uint16_t)x; }
    }
    const uint32_t n4 = 4 * r->G, all = r->spare + 1;
    const uint8_t* inv = io->read(io->me, RW(b + 0x24), 48 * N); const uint8_t* more = tot > N ? io->read(io->me, RW(b + 0x20), 48 * (tot - N)) : NULL;
    if (!inv || (tot > N && !more)) { *why = PP_NO_ADDR; goto no; }
    uint8_t* m = r->block[1] = pp_alloc(sizeof(jnt) * (n4 + tot - N + 1) + (sizeof(mat) + 48) * all + 64);
    mat* tmp = r->block[2] = pp_alloc(sizeof(mat) * all);
    if (!m || !tmp) { *why = PP_NO_MEM; goto no; }
    r->rest = (jnt*)m; r->more = r->rest + n4; r->bind = tmp;
    for (uint32_t i = 0; i < 3 * N; i++) ((v4*)r->rest)[i] = RV(b + dpo + 16 * i);
    for (uint32_t i = N; i < n4; i++) r->rest[i] = s_idj;
    for (uint32_t i = 0; i < 3 * (tot - N); i++) ((v4*)r->more)[i] = RV(more + 16 * i);
    for (uint32_t j = 0; j < tot; j++) {
        const int32_t p = RH(r->par + 2 * j);
        r->up[j] = (int16_t)(p >= 0 && p < (int32_t)tot && p != (int32_t)j ? p : -1);
        r->own[j] = r->comp[j >> 3] >> (j & 7) & 1;
    }
    for (uint32_t j = 0; j < tot; j++) {
        uint32_t d = 0; int32_t a = (int32_t)j;
        for (; a >= 0; a = r->up[a]) if (++d > tot) goto no;           /* a ring of parents */
        for (a = r->up[j]; a >= (int32_t)N;) a = r->up[a];
        r->over[j] = (int16_t)a;
    }
    v4 (*ibj)[3] = (v4 (*)[3])(m + sizeof(jnt) * (n4 + tot - N + 1) + sizeof(mat) * all);
    for (uint32_t j = 0; j < N; j++) {
        v4 I[4] = { RV(inv + 48 * j), RV(inv + 48 * j + 16), RV(inv + 48 * j + 32), IDQ };
        _MM_TRANSPOSE4_PS(I[0], I[1], I[2], I[3]);
        mat t; for (int k = 0; k < 4; k++) t.r[k] = I[k];
        r->bind[j] = minv(&t);
        for (int k = 0; k < 4; k++) if (bad3(r->bind[j].r[k])) r->bind[j].r[k] = _mm_setzero_ps();
    }
    rig_order(r);
    /* the matrices to the slots' order */
    mat* bs = (mat*)(m + sizeof(jnt) * (n4 + tot - N + 1));
    memset(bs, 0, sizeof(mat) * all); memset(ibj, 0, 48 * all);
    for (uint32_t j = 0; j < N; j++) { bs[r->slot[j]] = tmp[j]; for (int k = 0; k < 3; k++) ibj[r->slot[j]][k] = RV(inv + 48 * j + 16 * k); }
    r->bind = bs; r->ib = ibj; pp_free(tmp); r->block[2] = NULL;

    /* the program */
    const uint8_t *p = b + 16 + RU(b + 16), *pairs = b + 6 + RU(b + 6);
    uint32_t np = 0;
    *why = PP_NO_STEP;
    for (const uint8_t* q = p;;) {
        if (q >= r->end || r->nstep == PP_MAX_STEPS) goto no;
        if (!q[0]) break;
        const uint32_t len = q + 8 <= r->end ? op_len(q) : 0;
        if (!len || q + len > r->end) goto no;
        pp_step* s = &r->step[r->nstep++];
        s->op = q[0]; s->at = q; s->want = q[0] >= 9 ? (int8_t)r->nwant++ : -1;
        if (q[0] <= 4) { s->n = (uint16_t)(4 * RU(q + 6)); if (pairs + 16 * RU(q + 4) + 4 * (uint32_t)s->n > r->end) goto no; np += s->n; }
        q += len;
    }
    pp_pair* to = r->block[2] = pp_alloc(sizeof(pp_pair) * (np + 1));
    if (!to) { *why = PP_NO_MEM; goto no; }
    for (uint32_t i = 0; i < r->nstep; i++) {
        pp_step* s = &r->step[i];
        if (s->op > 4) continue;
        const uint8_t* e = pairs + 16 * RU(s->at + 4);
        s->pair = to;
        for (uint32_t k = 0; k < s->n; k++, e += 4) {
            const uint32_t c = RU(e), w = RU(e + 2), pa = w & 0x7FFF;
            to[k].c = (uint16_t)(c < tot ? c : tot); to[k].p = pa > 0x3FFF ? TOP : (uint16_t)(pa < tot ? pa : tot); to[k].own = w >> 15 && pa <= 0x3FFF;
        }
        to += s->n;
    }
    *why = PP_OK;
    return r;
no:
    rig_free(r);
    return NULL;
}

/* ---- which joints the game's values for this character name ----
 * Goes through the values as the steps will (job218_ops.h: wanted, data1, data2) and notes every joint they touch or read. A step
 * whose values do not fit in what there is: the request is refused, as the step itself would refuse it. at[]: where the cursor
 * stands for each. */
static int limb_joints(const uint8_t* b, uint64_t* need, uint32_t tot)
{
    for (int i = 2; i <= 10; i += 2) { const int32_t j = RH(b + i); if ((uint32_t)j < tot) NEED(need, (uint32_t)j); }
    return 1;
}
static int steps_wanted(const pp_rig* r, anim* a, uint64_t* need, uint64_t* want, uint8_t* at[PP_MAX_STEPS])
{
    const uint32_t tot = r->tot; const uint8_t* b17 = NULL;
#define USE(j) do { const int32_t j_ = (j); if ((uint32_t)j_ < tot) NEED(need, (uint32_t)j_); } while (0)
    *want = 0;
    if (!a->sp) return 1;
    for (uint32_t i = 0; i < r->nstep; i++) {
        const pp_step* s = &r->step[i]; const uint8_t* p = s->at;
        uint8_t* const was = a->sp;
        if (s->want < 0 || !wanted(a)) continue;
        *want |= 1ull << s->want; at[s->want] = was;
        switch (s->op) {
        case 9:
            for (int l = 0; l < 2; l++) {
                if (a->sp + 4 > a->b1_end) return 0;
                const uint32_t n = RU(a->sp); a->sp += 2;
                if (!n) continue;
                const uint8_t* e = data1(a, 16 * (size_t)n);
                if (!e) return 0;
                for (uint32_t k = 0; k < n; k++) USE(jidx(a, RH(e + 16 * k + 14)));
            }
            break;
        case 10: {
            const uint8_t* d = data1(a, 456); data2(a, 72);
            if (!d || a->bad) return 0;
            const uint32_t n = RW(d + 448);
            USE(jidx(a, (int32_t)RW(d + 76)));
            for (uint32_t k = 0; k < n && k < 4; k++) USE(jidx(a, (int32_t)RW(d + 80 * k + 76)));
            break;
        }
        case 11: {
            const uint8_t* f = data1(a, 104); data1(a, 160); data2(a, 160);
            if (!f || a->bad) return 0;
            for (int k = 0; k < 5; k++) USE(RH(f + 64 + 8 * k));
            break;
        }
        case 12: for (int k = 0; k < 5; k++) USE(RH(p + 2 + 2 * k)); a->sp += 8; break;
        case 13: {
            const uint8_t* d = data1(a, 584);
            if (!d) return 0;
            const int32_t n = (int32_t)RW(d + 576) < 6 ? (int32_t)RW(d + 576) : 6;
            for (int32_t k = 0; k < n; k++) USE((int32_t)RW(d + 96 * k + 64));
            break;
        }
        case 14: {
            const uint8_t* h = data1(a, 8);
            if (!h) return 0;
            const uint32_t n = RU(h), at = RU(h + 2), many = n ? n : 1; const uint8_t* col = h + RU(h + 6);
            data1(a, 56); data1(a, 80 * (size_t)many); data1(a, 16 + 32 * (size_t)n); data2(a, 16 + 32 * (size_t)n);
            if (a->bad || at + 28 * (size_t)many > (size_t)(a->b1_end - h) || RU(h + 6) > a->b1_end - h) return 0;
            for (uint32_t k = 0; k < many; k++) {
                const uint8_t* l = h + at + 28 * k; const int32_t c = RH(l + 26);
                USE(RH(l + 24));
                if (c >= 0 && 20 * c + 20 <= a->b1_end - col) USE(RH(col + 20 * c + 16));
            }
            break;
        }
        case 15:
            limb_joints(p + 4, need, tot); limb_joints(p + 84, need, tot);
            for (int k = 164; k < 180; k += 2) USE(RH(p + k));
            a->sp += 8;
            break;
        case 16: limb_joints(p + 4, need, tot); break;
        case 17: {
            if (!b17) { b17 = data1(a, 16); if (!b17 || 160 * (int8_t)b17[0] > a->b1_end - b17 - 16) return 0; }
            for (int k = 0; k < (int8_t)b17[0]; k++) {
                const uint8_t* e = b17 + 16 + 160 * k;
                if ((int8_t)e[9] == (int8_t)p[1]) { USE(jidx(a, RH(e + 4))); USE(jidx(a, RH(e + 6))); }
            }
            break;
        }
        }
        if (a->bad) return 0;
    }
#undef USE
    return 1;
}

/* the joints a needed one stands on: its parents */
static void close_up(const pp_rig* r, uint64_t* need)
{
    for (uint32_t j = 0; j < r->tot; j++)
        if (NEEDS(j)) for (int32_t a = r->up[j]; a >= 0 && !NEEDS((uint32_t)a); a = r->up[a]) NEED(need, (uint32_t)a);
}

/* ---- the plan ---- */
static int step_sources(const pp_step* s, uint32_t tot, uint16_t* from, uint32_t most)      /* of steps 5, 6, 7 */
{
    const uint32_t n = RU(s->at + 4); uint32_t k = 0;
    for (uint32_t i = 0; i < n && k < most; i++) { const int32_t j = RH(s->at + 6 + 2 * i); if ((uint32_t)j < tot) from[k++] = (uint16_t)j; }
    return (int)k;
}
static uint32_t fk_groups(const pp_rig* r, const pp_step* s, const uint8_t* live, pp_fk* out)
{
    uint16_t lev[PP_MAX_JOINTS + 1], at[PP_MAX_JOINTS + 1]; uint8_t level[4 * PP_MAX_JOINTS]; uint32_t n = 0, most = 0; int plain = s->op != 3 || s->n > 4 * PP_MAX_JOINTS;
    /* a joint's level: one more than its parent's when that is made in this step before it. A parent made after it (none known) or
     * a joint made twice in two ways: the rig's own fours */
    memset(at, 0xFF, sizeof at); memset(lev, 0, sizeof lev);
    for (uint32_t k = 0; !plain && k < s->n; k++) {
        const pp_pair* e = &s->pair[k];
        if (at[e->c] != 0xFFFF) { if (s->pair[at[e->c]].p != e->p || s->pair[at[e->c]].own != e->own) plain = 1; level[k] = 255; continue; }
        lev[e->c] = 0; at[e->c] = (uint16_t)k;
        if (e->p != TOP && at[e->p] != 0xFFFF) lev[e->c] = (uint16_t)(lev[e->p] + 1);
        level[k] = (uint8_t)lev[e->c];
        if (lev[e->c] >= 250) plain = 1;
        if (level[k] > most) most = level[k];
    }
    for (uint32_t k = 0; !plain && k < s->n; k++) { const pp_pair* e = &s->pair[k]; if (e->p != TOP && at[e->p] != 0xFFFF && at[e->p] > k && level[k] != 255) plain = 1; }
#define PUT(f, i, e) do { (f)->c[i] = r->slot[(e)->c]; (f)->p[i] = (e)->p == TOP ? 0 : r->slot[(e)->p]; if ((e)->own) (f)->own |= (uint8_t)(1u << (i)); if ((e)->p == TOP) (f)->top |= (uint8_t)(1u << (i)); } while (0)
    if (plain) {
        for (uint32_t k = 0; k + 4 <= s->n; k += 4) {
            if (!(live[k] | live[k + 1] | live[k + 2] | live[k + 3])) continue;
            pp_fk* f = &out[n++]; memset(f, 0, sizeof *f);
            for (uint32_t i = 0; i < 4; i++) PUT(f, i, &s->pair[k + i]);
        }
        return n;
    }
    for (uint32_t l = 0; l <= most; l++) {
        uint32_t i = 0; pp_fk* f = NULL; const pp_pair* last = NULL;
        for (uint32_t k = 0; k < s->n; k++) {
            if (level[k] != l || !live[k]) continue;
            if (!i) { f = &out[n++]; memset(f, 0, sizeof *f); }
            last = &s->pair[k]; PUT(f, i, last);
            i = (i + 1) & 3;
        }
        for (; i & 3; i++) PUT(f, i, last);
    }
#undef PUT
    return n;
}
/* joints left out from level `lod` on: the class at which they go */
static uint32_t lod_class(uint32_t lod) { return PP_CLASSES - 1 - lod; }     /* the last class that stays: 5, 4, 3, 2, 1 */

static pp_plan* plan_make(pp_rig* r, uint32_t lod, uint64_t want, const uint64_t* need, const uint64_t* also)
{
    const uint32_t tot = r->tot, N = r->N; uint32_t np = 0;
    for (uint32_t i = 0; i < r->nstep; i++) np += r->step[i].op <= 4 ? r->step[i].n : 0;
    /* the joints that stay: the level's, the needed ones, the sources of a step whose joint stays */
    uint64_t K[PP_MAX_JOINTS / 64]; for (uint32_t w = 0; w < PP_MAX_JOINTS / 64; w++) K[w] = need[w] | also[w];
    for (uint32_t j = 0; j < N; j++) if (r->cls[j] <= lod_class(lod)) NEED(K, j);
    for (int again = 1; again;) {
        uint64_t was[PP_MAX_JOINTS / 64]; memcpy(was, K, sizeof K);
        for (uint32_t k = 0; k < r->nmirror; k++) {      /* a mirrored clip swaps two joints */
            const uint32_t a = RU(r->mirror_ + 8 * k), b = RU(r->mirror_ + 8 * k + 2);
            if (a < N && b < N && (HAS(K, a) || HAS(K, b))) { NEED(K, a); NEED(K, b); }
        }
        close_up(r, K);
        for (uint32_t i = 0; i < r->nstep; i++) {
            const pp_step* s = &r->step[i]; uint16_t from[64];
            if (s->op >= 5 && s->op <= 7) {
                const int32_t t = RH(s->at + 2);
                if ((uint32_t)t < tot && HAS(K, (uint32_t)t)) for (int k = step_sources(s, tot, from, 64); k-- > 0;) NEED(K, from[k]);
            } else if (s->op == 8) {                     /* its joints are read for the channels too: all of them, when one stays */
                const uint8_t* p = s->at; const uint32_t n = p[1], nj = n + p[2]; const uint8_t* jl = p + 8 + 8 * (uint32_t)p[3] + 16 * RU(p + 4); int any = 0;
                for (uint32_t k = 0; k < n; k++) { const uint32_t j = RU(jl + 2 * k); any |= j < tot && HAS(K, j); }
                for (uint32_t c = 0; c < p[3]; c++) { const int kind = (int8_t)p[8 + 8 * c + 6]; const uint32_t j = RU(p + 8 + 8 * c); if (kind >= 9) any = 1; else if (kind >= 0 && (kind < 3 || kind > 5)) any |= j < tot && HAS(K, j); }
                if (any) {
                    for (uint32_t k = 0; k < nj; k++) { const uint32_t j = RU(jl + 2 * k); if (j < tot) NEED(K, j); }
                    for (uint32_t c = 0; c < p[3]; c++) { const int kind = (int8_t)p[8 + 8 * c + 7]; const uint32_t j = RU(p + 8 + 8 * c + 2); if (kind >= 0 && kind < 9 && (kind < 3 || kind > 5) && j < tot) NEED(K, j); }
                }
            }
        }
        again = memcmp(was, K, sizeof K) != 0;
    }
    pp_plan* q = pp_alloc(sizeof *q + sizeof(uint16_t) * r->G + r->G + sizeof(pp_drop) * N + sizeof(pp_fk) * (np + 4 * PP_MAX_STEPS) + 64);
    if (!q) return NULL;
    memset(q, 0, sizeof *q);
    q->lod = lod; q->want = want; memcpy(q->need, need, sizeof q->need); memcpy(q->keep_, also, sizeof q->keep_);
    pp_fk* fk = (pp_fk*)(q + 1);
    q->drop = (pp_drop*)(fk + np + 4 * PP_MAX_STEPS); q->group = (uint16_t*)(q->drop + N); q->keep = (uint8_t*)(q->group + r->G);
    for (uint32_t g = 0; g < r->G; g++) {
        uint8_t k = 0;
        for (uint32_t i = 0; i < 4; i++) { const uint32_t j = r->joint[4 * g + i]; if (j != 0xFFFF && HAS(K, j)) k |= (uint8_t)(1u << i); }
        if (k) { q->group[q->ngroup] = (uint16_t)g; q->keep[q->ngroup++] = k; q->nkept += (uint32_t)__builtin_popcount(k); }
    }
    for (uint32_t s = 0; s < N; s++) {
        const uint32_t j = r->joint[s];
        if (HAS(K, j)) continue;
        int32_t a = r->over[j];
        while (a >= 0 && !HAS(K, (uint32_t)a)) a = r->over[a];
        q->drop[q->ndrop++] = (pp_drop){ (uint16_t)j, (uint16_t)s, a >= 0 ? r->slot[a] : 0xFFFF };
    }
    /* from the last step back: what is read after it */
    uint64_t M[PP_MAX_JOINTS / 64] = { 0 }, L[PP_MAX_JOINTS / 64] = { 0 };
    uint8_t* live = pp_alloc(4 * PP_MAX_JOINTS + 4 * 65536 / 64);
    if (!live) { pp_free(q); return NULL; }
    for (uint32_t j = 0; j < N; j++) if (HAS(K, j)) NEED(M, j);
    uint64_t special[PP_MAX_JOINTS / 64]; memcpy(special, need, sizeof special); close_up(r, special);
    uint32_t ns = 0, at_fk = 0; pp_pstep* back = q->step;
    for (uint32_t i = r->nstep; i-- > 0;) {
        const pp_step* s = &r->step[i]; pp_pstep o = { .op = s->op, .at = s->at };
        if (s->op <= 4) {
            int any = 0;
            if (s->n > 4 * PP_MAX_JOINTS) { pp_free(live); pp_free(q); return NULL; }
            for (uint32_t k = s->n; k-- > 0;) {
                const pp_pair* e = &s->pair[k]; uint64_t *out = s->op == 3 ? M : L; live[k] = 0;
                if (e->c >= tot || !HAS(out, e->c)) continue;
                int first = 1;                                   /* made twice in this step (the fours are filled up so): the first one counts */
                for (uint32_t m = k; m-- > 0;) if (s->pair[m].c == e->c && s->pair[m].p == e->p) { first = 0; break; }
                if (!first) continue;
                live[k] = 1; any = 1;
                UNNEED(out, e->c);
                if (s->op == 3) { NEED(L, e->c); if (e->p < tot) { NEED(M, e->p); if (e->own) NEED(L, e->p); } }
                else { NEED(M, e->c); if (e->p < tot) { NEED(M, e->p); if (e->own) NEED(L, e->p); } }
            }
            if (!any) continue;
            o.fk = fk + at_fk; o.n = (uint16_t)fk_groups(r, s, live, o.fk); at_fk += o.n; q->npair += 4u * o.n;
        } else if (s->op <= 7) {
            const int32_t t = RH(s->at + 2); uint16_t from[64];
            if ((uint32_t)t >= tot || !HAS(M, (uint32_t)t)) continue;
            for (int k = step_sources(s, tot, from, 64); k-- > 0;) NEED(M, from[k]);
        } else if (s->op == 8) {
            const uint8_t* p = s->at; const uint32_t n = p[1], nj = n + p[2]; const uint8_t* jl = p + 8 + 8 * (uint32_t)p[3] + 16 * RU(p + 4); int any = 0;
            for (uint32_t k = 0; k < n; k++) { const uint32_t j = RU(jl + 2 * k); any |= j < tot && HAS(L, j); }
            for (uint32_t c = 0; c < p[3]; c++) { const int kind = (int8_t)p[8 + 8 * c + 6]; const uint32_t j = RU(p + 8 + 8 * c); if (kind >= 9) any = 1; else if (kind >= 0 && (kind < 3 || kind > 5)) any |= j < tot && HAS(L, j); }
            if (!any) continue;
            for (uint32_t k = 0; k < nj; k++) { const uint32_t j = RU(jl + 2 * k); if (j < tot) NEED(L, j); }
            for (uint32_t c = 0; c < p[3]; c++) { const int kind = (int8_t)p[8 + 8 * c + 7]; const uint32_t j = RU(p + 8 + 8 * c + 2); if (kind >= 0 && kind < 9 && (kind < 3 || kind > 5) && j < tot) NEED(L, j); }
        } else {
            if (!(want >> s->want & 1)) continue;
            for (uint32_t w = 0; w < PP_MAX_JOINTS / 64; w++) { M[w] |= special[w]; L[w] |= special[w]; }
            o.count = (uint32_t)s->want;                          /* the cursor counts every such step, also the ones left out */
        }
        back[ns++] = o;
    }
    for (uint32_t i = 0; i < ns / 2; i++) { const pp_pstep t = back[i]; back[i] = back[ns - 1 - i]; back[ns - 1 - i] = t; }
    q->nstep = ns;
    pp_free(live);
    return q;
}
#endif
