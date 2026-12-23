/* pc_walk_made_up.h -- objects written by hand for pc_walk_test.c, in the game's stream format. */

static uint8_t s_mem[1 << 20];                          /* guest 0x100000.. */
static uint32_t s_top;
static void mem_new(void) { memset(s_mem, 0, sizeof s_mem); s_top = 0x100010u; free(s_blk); s_blk = (blk*)calloc(1, sizeof *s_blk); s_nblk = 1; s_blk[0].ea = 0x100000u; s_blk[0].n = sizeof s_mem; s_blk[0].p = s_mem; }
static uint8_t* mem(uint32_t ea) { return s_mem + (ea - 0x100000u); }
static void wf(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); P32(p, v); }

typedef struct { uint8_t b[4096]; uint32_t n; } strm;
static uint8_t* put(strm* s, uint32_t n) { uint8_t* p = s->b + s->n; memset(p, 0, n); s->n += n; return p; }
static void q_box(uint8_t* p, int cx, int cy, int cz, int e) { p[0] = 0; p[1] = (uint8_t)cx; p[2] = (uint8_t)cy; p[3] = (uint8_t)cz; p[4] = 0; p[5] = p[6] = p[7] = (uint8_t)e; }
static void op_item(strm* s, uint32_t bucket, uint32_t index) { uint8_t* p = put(s, 8); p[0] = 7; p[1] = (uint8_t)bucket; P16(p + 2, index); }
static uint32_t op_box(strm* s, int cx, int cy, int cz, int e) { uint8_t* p = put(s, 12); p[0] = 1; q_box(p + 4, cx, cy, cz, e); return s->n; }
static void end_box(strm* s, uint32_t from) { P16(s->b + from - 12 + 2, s->n - from); }
static uint32_t op_lod_in(strm* s, int band, int cx) { uint8_t* p = put(s, 12); p[0] = 3; p[1] = (uint8_t)band; P16(p + 2, (uint32_t)(cx / 4) & 0xFFFF); return s->n; }
static void end_lod(strm* s, uint32_t from) { P16(s->b + from - 12 + 8, s->n - from); }
static uint32_t store(const strm* s) { const uint32_t ea = s_top; memcpy(mem(ea), s->b, s->n); s_top = (s_top + s->n + 15u) & ~15u; return ea; }
static void op_near_far(strm* s, int band, int cx, const strm* a, const strm* b, int group)
{
    const uint32_t ea = store(a), eb = store(b); uint8_t* p = put(s, 24);
    p[0] = group >= 0 ? 6 : 5; p[1] = (uint8_t)band; P16(p + 2, (uint32_t)(cx / 4) & 0xFFFF);
    P16(p + 8, a->n); P32(p + 12, ea); P32(p + 16, eb); P16(p + 20, b->n); if (group >= 0) p[22] = (uint8_t)group;
}
static void record(uint8_t r[72], const strm* s, float x, uint32_t base, uint32_t inst, int e)
{
    memset(r, 0, 72); r[0] = 11; r[1] = e > 0; P16(r + 2, s->n); P32(r + 4, store(s)); P32(r + 8, base); P32(r + 12, inst);
    wf(r + 16, 1); wf(r + 32, 1); wf(r + 48, 1); wf(r + 52, x);
    if (e > 0) q_box(r + 64, 0, 0, 0, e);
}
static pw_view look_along_x(void)                       /* from the origin towards +x, everything in y, z within 1000 */
{
    pw_view v; memset(&v, 0, sizeof v);
    v.hscale = 1.f; for (int i = 0; i < 7; i++) v.radius2[i] = pw_square(100.f * (float)(i + 1)); v.radius2[6] = FLT_MAX;
    v.planes = 3; v.plane[0][0] = 1.f; v.plane[1][1] = 1.f; v.plane[1][3] = -1000.f; v.plane[2][1] = -1.f; v.plane[2][3] = -1000.f;
    return v;
}
static uint32_t s_own_from = 1, s_own_to = 0;
static int own_range(uint32_t e, uint32_t pass) { (void)pass; return e >= s_own_from && e < s_own_to; }
static uint32_t run_view(pw_list* L, const pw_view* v, pw_out* o) { pw_counts c = { 0, 0, 0 }; o->n = 0; CHECK(pw_cull(L, v, o, &c), "memory"); return o->n; }
static int has(const pw_out* o, uint32_t e) { for (uint32_t i = 0; i < o->n; i++) if (o->entry[i] == e) return 1; return 0; }

static uint32_t rnd(void) { static uint32_t x = 0x1234567u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }

static void consistent(const pw_list* L, const char* when)
{
    uint32_t left = 0, live = 0, vis = 0;
    for (uint32_t i = 0; i < L->objs; i++) for (uint32_t k = 0; L->obj[i].live && k < L->obj[i].cls; k++) {
        const pw_cluster* c = &L->cl[L->obj[i].cl0 + k]; live += c->items; left += c->left; vis += c->left != 0;
        CHECK((c->visit >= 0) == (c->left != 0), "%s: cluster in the visit arrays without a draw, or the other way", when);
        if (c->visit >= 0) CHECK((uint32_t)c->visit < L->visits && &L->cl[L->vcl[c->visit]] == c, "%s: a cluster's place is wrong", when);
        for (uint32_t q = 0; q < c->items; q++) CHECK((L->item[c->item0 + q].owned != 0) == (q >= c->left), "%s: the order of the draws", when);
    }
    CHECK(left == L->items_left && live == L->items_live && vis == L->visits, "%s: counts %u/%u %u/%u %u/%u", when, left, L->items_left, live, L->items_live, vis, L->visits);
}

/* the game's own way of keeping a cell's tree: blocks of 32 records, added at the end, a hole filled with the last one */
enum { BL = 8 };
static uint32_t s_block[BL], s_recs;
static uint8_t* rec_at(uint32_t i) { return mem(s_block[i / 32] + 8 + 72 * (i % 32)); }
static void chain_heads(void)
{
    for (uint32_t b = 0; b < BL; b++) {
        const uint32_t n = s_recs > 32 * b ? (s_recs - 32 * b > 32 ? 32 : s_recs - 32 * b) : 0, m = s_recs > 32 * (b + 1) ? (s_recs - 32 * (b + 1) > 32 ? 32 : s_recs - 32 * (b + 1)) : 0;
        uint8_t* p = mem(s_block[b]); p[0] = 18; p[1] = 72; p[2] = (uint8_t)n; p[3] = (uint8_t)m; P32(p + 4, m ? s_block[b + 1] : 0);
    }
}
static uint32_t s_own_mask; static int own_mask(uint32_t e, uint32_t pass) { (void)pass; return (s_own_mask >> ((e >> 8) & 31)) & 1u; }
static void same_as_new(pw_tree* T, uint32_t root, const pw_view* v, const char* when)
{
    pw_tree F; memset(&F, 0, sizeof F); int many = 100000; pw_out o, p; memset(&o, 0, sizeof o); memset(&p, 0, sizeof p);
    CHECK(pw_tree_sync(&F, root, rd, NULL, own_mask, 0, 1, &many), "a new tree is refused");
    run_view(&T->L, v, &o); run_view(&F.L, v, &p);
    uint32_t x, y; diff(s_a, ours(&o, s_a), s_b, ours(&p, s_b), &x, &y); CHECK(!x && !y, "%s: %u draws too many, %u lost, of %u", when, x, y, p.n);
    pw_tree_free(&F); free(o.entry); free(o.inst); free(o.bucket); free(p.entry); free(p.inst); free(p.bucket);
}
static void trees(void)
{
    mem_new();
    pw_tree T; memset(&T, 0, sizeof T); pw_list tmp; memset(&tmp, 0, sizeof tmp);
    pw_view v = look_along_x(); v.planes = 0;
    static uint8_t recs[256][72]; uint32_t where[256], used = 0; int in[256] = { 0 };
    for (uint32_t b = 0; b < BL; b++) { s_block[b] = s_top; s_top += 8 + 72 * 32 + 8; }
    for (uint32_t i = 0; i < 256; i++) { strm z = { .n = 0 }; const uint32_t cnt = 1 + rnd() % 4u; for (uint32_t q = 0; q < cnt; q++) { const uint32_t u = op_box(&z, (int)(rnd() % 100u) - 50, 0, 0, 1 + (int)(rnd() % 20u)); op_item(&z, rnd() % 248u, q); end_box(&z, u); } record(recs[i], &z, (float)i, 0x10000u + 0x100u * i, i, 100); }
    s_recs = 0; chain_heads();
    const uint32_t root = s_block[0]; uint32_t gen = 1, waits = 0; s_own_mask = 0x0F0F0F0Fu; (void)where; (void)used;
    int none = 0; CHECK(pw_tree_sync(&T, 0, rd, NULL, own_mask, 0, gen, &none) && pw_tree_watch(&T, 0, rd, NULL, &tmp), "no tree at all");
    for (int t = 0; t < 4000; t++) {
        const uint32_t many = rnd() % 8u == 0 ? 40u : 1u; const int told = rnd() % 4u != 0;
        for (uint32_t q = 0; q < many; q++) {
            const uint32_t i = rnd() % 256u;
            if (in[i]) { for (uint32_t k = 0; k < s_recs; k++) if (!memcmp(rec_at(k), recs[i], 72)) { memmove(rec_at(k), rec_at(s_recs - 1), 72); s_recs--; break; } in[i] = 0; }
            else if (s_recs < 32 * BL) { memcpy(rec_at(s_recs++), recs[i], 72); in[i] = 1; }
        }
        chain_heads();
        if (rnd() % 16u == 0) { s_own_mask = rnd(); gen++; }
        if (told || !pw_tree_watch(&T, root, rd, NULL, &tmp)) {
            int steps = 0, budget = 16;
            while (!pw_tree_sync(&T, root, rd, NULL, own_mask, 0, gen, &budget)) { CHECK(T.why == PW_OK, "refused: %d", T.why); budget = 16; waits++; if (++steps > 64) { CHECK(0, "never ready"); break; } }
        } else {
            /* nobody told us: found by looking at a few in turn */
            uint32_t n = 0; for (uint32_t k = 0; k < T.places || k < 1; k++) { if (!pw_tree_watch(&T, root, rd, NULL, &tmp)) break; n++; }
            int budget = 100000; if (n < T.places || !T.places) { CHECK(pw_tree_sync(&T, root, rd, NULL, own_mask, 0, gen, &budget), "not ready"); } else if (s_recs == T.places) { int b2 = 100000; pw_tree_sync(&T, root, rd, NULL, own_mask, 0, gen, &b2); }
        }
        for (int q = 0; T.gen != gen && q < 100; q++) pw_tree_owners(&T, gen, own_mask, 0, 64);
        CHECK(T.gen == gen, "the draws were not all asked");
        consistent(&T.L, "a tree"); if (t % 20 == 0) same_as_new(&T, root, &v, "a tree that changed");
    }
    /* the city gives everything back without a word: seen in one step */
    s_own_mask = 0xFFFFFFFFu; gen++; for (int q = 0; T.gen != gen && q < 100; q++) pw_tree_owners(&T, gen, own_mask, 0, 64);
    CHECK(!T.L.visits, "visits although the city has all");
    s_own_mask = 0; pw_tree_owners(&T, gen, own_mask, 0, 1); CHECK(T.L.items_left == T.L.items_live, "draws given back are not taken up at once (%u of %u)", T.L.items_left, T.L.items_live);
    same_as_new(&T, root, &v, "given back");
    /* a stream written over in place: found in turn */
    { const uint32_t o = T.order[T.places / 2]; const uint32_t ea = R32(T.L.obj[o].rec + 4); mem(ea)[12 + 1] ^= 1; uint32_t n = 0; while (pw_tree_watch(&T, root, rd, NULL, &tmp) && n < 1000) n++; CHECK(n < T.places, "a stream written over is not found"); int b = 100; CHECK(pw_tree_sync(&T, root, rd, NULL, own_mask, 0, gen, &b), "not ready"); same_as_new(&T, root, &v, "written over"); }
    /* a record no list can hold: refused, and good again when it is gone */
    { strm z = { .n = 0 }; uint8_t* p = put(&z, 4); p[0] = 99; uint8_t r[72]; record(r, &z, 0.f, 0, 0, 1); s_recs = s_recs > 200 ? 200 : s_recs; memcpy(rec_at(s_recs++), r, 72); chain_heads(); int b = 1000;
      CHECK(!pw_tree_sync(&T, root, rd, NULL, own_mask, 0, gen, &b) && T.why == PW_BAD_OP && T.why_op == 99, "a bad object is taken"); s_recs--; chain_heads(); b = 1000; CHECK(pw_tree_sync(&T, root, rd, NULL, own_mask, 0, gen, &b), "not good again"); same_as_new(&T, root, &v, "after a refusal"); }
    CHECK(waits > 0, "the budget was never used up"); pw_tree_free(&T); pw_list_free(&tmp);
}

static void made_up(void)
{
    pw_list L; memset(&L, 0, sizeof L);
    pw_out o; memset(&o, 0, sizeof o);
    pw_view v = look_along_x();
    uint8_t r[72];
    mem_new();
    /* one object: a draw of the whole, a box ahead of it and one behind it, a near / far pair, a group pair */
    strm s = { .n = 0 }, a = { .n = 0 }, b = { .n = 0 }, ga = { .n = 0 }, gb = { .n = 0 };
    op_item(&s, 3, 0);
    uint32_t k = op_box(&s, 100, 0, 0, 5); op_item(&s, 4, 1);
    uint32_t k2 = op_box(&s, 100, 100, 0, 5); op_item(&s, 5, 2); end_box(&s, k2);
    op_item(&s, 4, 3); end_box(&s, k);
    k = op_box(&s, -100, 0, 0, 5); op_item(&s, 6, 4); end_box(&s, k);
    op_item(&a, 7, 5); op_item(&b, 7, 6); op_near_far(&s, 1, 0, &a, &b, -1);
    op_item(&ga, 8, 7); op_item(&gb, 8, 8); op_near_far(&s, 5, 0, &ga, &gb, 200);
    k = op_lod_in(&s, 0, 0); op_item(&s, 9, 9); end_lod(&s, k);
    op_item(&s, 10, 10);
    record(r, &s, 50.f, 0x5000, 0x77, 120);
    CHECK(!pw_object_add(&L, r, 0x4000, rd, NULL, NULL, 0, 0, 0, NULL), "a good object is refused");
    consistent(&L, "after adding");
    uint32_t n = run_view(&L, &v, &o);
    /* 50 from the camera: bands 0 (100) and 1 (200) are in; group 200 is off; the box at -100 + 50 is behind */
    CHECK(n == 8 && has(&o, 0x5000) && has(&o, 0x5010) && has(&o, 0x5020) && has(&o, 0x5030) && !has(&o, 0x5040) && has(&o, 0x5050) && !has(&o, 0x5060) && !has(&o, 0x5070) && has(&o, 0x5080) && has(&o, 0x5090) && has(&o, 0x50A0) - 1 == 0, "the draws of one object (%u)", n);
    v.group[6] = 1u << 8;                               /* group 200 on: the near one (band 5: 600) */
    run_view(&L, &v, &o); CHECK(has(&o, 0x5070) && !has(&o, 0x5080), "a group bit");
    v.cam[0] = -5000.f; run_view(&L, &v, &o); CHECK(!has(&o, 0x5050) && has(&o, 0x5060) && !has(&o, 0x5090) && !has(&o, 0x5070) && has(&o, 0x5080), "far away");
    v.cam[0] = 0.f; v.minsize2 = 400.f; run_view(&L, &v, &o); CHECK(!has(&o, 0x5010) && has(&o, 0x5000), "the least size"); v.minsize2 = 0.f;
    v.clip = 1; v.clipz = 6.f; run_view(&L, &v, &o); CHECK(!has(&o, 0x5010) && has(&o, 0x5000), "the height cut"); v.clip = 0;
    v.ratio = 1.f; v.cam[0] = -200.f; run_view(&L, &v, &o); CHECK(!has(&o, 0x5010) && !has(&o, 0x5020), "small for its distance"); v.ratio = 0.f; v.cam[0] = 0.f;
    /* the city takes the draws over and gives them back */
    s_own_from = 0x5000; s_own_to = 0x5060;
    for (uint32_t i = 0; i < L.cls; i++) pw_cluster_owners(&L, i, own_range, 0);
    consistent(&L, "taken over"); run_view(&L, &v, &o);
    CHECK(!has(&o, 0x5000) && !has(&o, 0x5010) && !has(&o, 0x5050) && has(&o, 0x50A0), "an owned draw is still visited");
    s_own_from = 0; s_own_to = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < L.cls; i++) pw_cluster_owners(&L, i, own_range, 0);
    consistent(&L, "all taken"); CHECK(!L.visits && !run_view(&L, &v, &o), "visits left although the city draws all");
    s_own_from = 1; s_own_to = 0;
    for (uint32_t i = 0; i < L.cls; i++) pw_cluster_owners(&L, i, own_range, 0);
    consistent(&L, "given back"); v.group[6] = 0; CHECK(run_view(&L, &v, &o) == 8, "given back");
    /* a facing part */
    strm f = { .n = 0 }, fc = { .n = 0 }; op_item(&fc, 11, 11);
    { const uint32_t ea = store(&fc); uint8_t* p = put(&f, 24); p[0] = 10; P16(p + 2, fc.n); P32(p + 4, ea); wf(p + 8, -1.f); wf(p + 20, 10.f); }     /* faces -x, at x = -10 of the object */
    record(r, &f, 100.f, 0x6000, 0x78, 0);
    CHECK(!pw_object_add(&L, r, 0x4048, rd, NULL, NULL, 0, 0, 0, NULL), "the facing object is refused");
    v.facing = 1; run_view(&L, &v, &o); CHECK(has(&o, 0x60B0), "seen from the front");
    v.cam[0] = 95.f; run_view(&L, &v, &o); CHECK(!has(&o, 0x60B0), "seen from behind");
    v.facing = 0; run_view(&L, &v, &o); CHECK(has(&o, 0x60B0), "a view without the facing test"); v.cam[0] = 0.f;
    /* damaged streams leave nothing behind */
    {
        const uint32_t c0 = L.cls, i0 = L.items, o0 = L.objs;
        strm bad = { .n = 0 }; op_item(&bad, 1, 1); { uint8_t* p = put(&bad, 4); p[0] = 77; } record(r, &bad, 0.f, 0x7000, 1, 5);
        CHECK(pw_object_add(&L, r, 0, rd, NULL, NULL, 0, 0, 0, NULL) == PW_BAD_OP, "an unknown opcode");
        strm big = { .n = 0 }; op_item(&big, 250, 1); record(r, &big, 0.f, 0x7000, 1, 5);
        CHECK(pw_object_add(&L, r, 0, rd, NULL, NULL, 0, 0, 0, NULL) == PW_BAD_BUCKET, "a bucket past the table");
        strm self = { .n = 0 }; { uint8_t* p = put(&self, 8); p[0] = 16; P16(p + 2, 8); P32(p + 4, s_top); } record(r, &self, 0.f, 0x7000, 1, 5);
        CHECK(pw_object_add(&L, r, 0, rd, NULL, NULL, 0, 0, 0, NULL) == PW_BAD_DEPTH, "a stream that names itself");
        strm gone = { .n = 0 }; { uint8_t* p = put(&gone, 8); p[0] = 16; P16(p + 2, 64); P32(p + 4, 0x900000u); } record(r, &gone, 0.f, 0x7000, 1, 5);
        CHECK(pw_object_add(&L, r, 0, rd, NULL, NULL, 0, 0, 0, NULL) == PW_BAD_READ, "a stream that is not there");
        strm jump = { .n = 0 }; { uint32_t q = op_lod_in(&jump, 0, 0); op_item(&jump, 1, 1); { uint8_t* p = put(&jump, 4); P16(p + 2, 12); } end_lod(&jump, q); op_item(&jump, 1, 2); } record(r, &jump, 0.f, 0x7000, 1, 5);
        CHECK(pw_object_add(&L, r, 0, rd, NULL, NULL, 0, 0, 0, NULL) == PW_BAD_JUMP, "a jump out of its scope");
        CHECK(c0 == L.cls && i0 == L.items && o0 == L.objs, "a refused object left something behind"); consistent(&L, "after refusals");
        for (int t = 0; t < 20000; t++) {               /* random bytes: an answer, never a crash or a hang */
            strm z = { .n = 0 }; uint8_t* p = put(&z, 64); for (int i = 0; i < 64; i++) p[i] = (uint8_t)rnd(); for (int i = 0; i < 64; i += 8) p[i] %= 21;
            s_top = 0x140000u; record(r, &z, 0.f, 0x7000, 1, 5); pw_object_add(&L, r, 0x9000, rd, NULL, NULL, 0, 0, 0, NULL);
            if (L.objs > 50) { for (uint32_t i = 2; i < L.objs; i++) pw_object_remove(&L, i); CHECK(pw_list_compact(&L, NULL), "memory"); }
        }
        for (uint32_t i = 2; i < L.objs; i++) pw_object_remove(&L, i);
        CHECK(pw_list_compact(&L, NULL) && L.objs == 2, "compact"); consistent(&L, "after random streams");
        s_top = 0x120000u;
    }
    v = look_along_x(); CHECK(run_view(&L, &v, &o) == 9, "the first two objects after all that (%u)", o.n);
    /* NaN and infinity: drawn rather than lost, and no fault */
    {
        const float odd[4] = { NAN, INFINITY, -INFINITY, 3e38f };
        for (int q = 0; q < 4; q++) {
            strm z = { .n = 0 }; const uint32_t u = op_box(&z, 1, 1, 1, 5); op_item(&z, 1, 1); end_box(&z, u);
            record(r, &z, odd[q], 0x7000, 1, 5); wf(r + 16, odd[q]);
            CHECK(!pw_object_add(&L, r, 0xA000, rd, NULL, NULL, 0, 0, 0, NULL), "refused");
            run_view(&L, &v, &o); CHECK(has(&o, 0x7010), "a box with %f is lost", (double)odd[q]);
            pw_object_remove(&L, L.objs - 1);
            pw_view w = v; w.cam[0] = w.cam[1] = odd[q]; w.ratio = 0.1f; w.plane[0][0] = NAN; w.radius2[2] = NAN; w.hscale = odd[q]; run_view(&L, &w, &o);
        }
        CHECK(pw_square(NAN) == 0.f && pw_square(INFINITY) == FLT_MAX && pw_square(-1.f) == 0.f && pw_square(3.f) == 9.f, "a radius");
    }
    /* an object read again: the same, until a byte of its stream changes; a block link that is filled in later is noted */
    {
        pw_list T; memset(&T, 0, sizeof T); pw_list M; memset(&M, 0, sizeof M);
        strm z = { .n = 0 }, more = { .n = 0 }; const uint32_t u = op_box(&z, 1, 1, 1, 5); op_item(&z, 1, 1); op_item(&z, 2, 2); op_item(&z, 2, 3); end_box(&z, u);
        op_item(&more, 3, 4); const uint32_t em = store(&more); s_top += 0x200u; { uint8_t* p = put(&z, 12); p[0] = 15; }
        record(r, &z, 0.f, 0x7000, 1, 50); const uint32_t ez = R32(r + 4);
        CHECK(!pw_object_add(&M, r, 0xB000, rd, NULL, NULL, 0, 0, 0, NULL) && M.links == 1 && M.link[0].was == 0 && M.link[0].ea == ez + z.n - 4, "a block link is not noted");
        CHECK(pw_object_same(&M, 0, &T, rd, NULL), "the same object is not the same");
        s_own_from = 0x7010; s_own_to = 0x7020; for (uint32_t i = 0; i < M.cls; i++) pw_cluster_owners(&M, i, own_range, 0); s_own_from = 1; s_own_to = 0;
        CHECK(pw_object_same(&M, 0, &T, rd, NULL), "the same object with a draw taken over is not the same");
        mem(ez)[12 + 1] ^= 1; CHECK(!pw_object_same(&M, 0, &T, rd, NULL), "another bucket is not seen"); mem(ez)[12 + 1] ^= 1;
        mem(ez)[4 + 1] ^= 1; CHECK(!pw_object_same(&M, 0, &T, rd, NULL), "another box is not seen"); mem(ez)[4 + 1] ^= 1;
        memset(mem(em), 20, 512); memcpy(mem(em), more.b, more.n); P32(mem(M.link[0].ea), em); CHECK(!pw_object_same(&M, 0, &T, rd, NULL), "a filled in block link is not seen");
        pw_object_remove(&M, 0); CHECK(!pw_object_add(&M, r, 0xB000, rd, NULL, NULL, 0, 0, 0, NULL) && M.links == 2 && M.items_live == 4, "the linked block");
        uint32_t moved[2]; CHECK(pw_list_compact(&M, moved) && moved[0] == 0xFFFFFFFFu && moved[1] == 0 && M.links == 1 && M.link[0].obj == 0 && M.link[0].was == em, "the links after the compacting");
        pw_list_free(&M); pw_list_free(&T); s_top += 0x400u;
    }
    /* many objects come and go: the same draws as a list made from scratch */
    {
        pw_list M; memset(&M, 0, sizeof M);
        uint8_t recs[200][72]; int live[200] = { 0 };
        for (int i = 0; i < 200; i++) { strm z = { .n = 0 }; const int cnt = 1 + (int)(rnd() % 5u); for (int q = 0; q < cnt; q++) { const uint32_t u = op_box(&z, (int)(rnd() % 100u) - 50, (int)(rnd() % 100u) - 50, 0, 1 + (int)(rnd() % 20u)); op_item(&z, rnd() % 248u, (uint32_t)q); end_box(&z, u); } if (s_top > 0x1F0000u) s_top = 0x120000u; record(recs[i], &z, (float)((int)(rnd() % 4000u) - 2000), 0x10000u + 0x100u * (uint32_t)i, (uint32_t)i, 100); }
        s_own_from = 0x10000u; s_own_to = 0x10000u + 0x100u * 60u;
        for (int t = 0; t < 3000; t++) {
            const int i = (int)(rnd() % 200u);
            if (live[i]) { for (uint32_t q = 0; q < M.objs; q++) if (M.obj[q].live && M.obj[q].at == (uint32_t)i) pw_object_remove(&M, q); live[i] = 0; }
            else { CHECK(!pw_object_add(&M, recs[i], (uint32_t)i, rd, NULL, own_range, 0, 0, 0, NULL), "refused"); live[i] = 1; }
            if (M.cls_dead > 64 && M.cls_dead * 2 > M.cls) CHECK(pw_list_compact(&M, NULL), "memory");
            if (t % 100 == 99) {
                consistent(&M, "coming and going");
                pw_list F; memset(&F, 0, sizeof F); pw_out p2; memset(&p2, 0, sizeof p2);
                for (int q = 0; q < 200; q++) if (live[q]) pw_object_add(&F, recs[q], (uint32_t)q, rd, NULL, own_range, 0, 0, 0, NULL);
                run_view(&M, &v, &o); run_view(&F, &v, &p2);
                uint32_t x, y; diff(s_a, ours(&o, s_a), s_b, ours(&p2, s_b), &x, &y); CHECK(!x && !y && o.n == p2.n, "coming and going: %u %u differ", x, y);
                for (uint32_t q = 0; q < o.n; q++) CHECK(o.entry[q] >= s_own_to, "an owned draw came through");
                pw_list_free(&F); free(p2.entry); free(p2.inst); free(p2.bucket);
            }
        }
        pw_list_free(&M); s_own_from = 1; s_own_to = 0;
    }
    /* the batches: every draw once, in its bucket, at most 1,792 in one */
    {
        o.n = 0; CHECK(pw_out_room(&o, 5000), "memory");
        for (o.n = 0; o.n < 5000; o.n++) { o.entry[o.n] = o.n; o.inst[o.n] = ~o.n; o.bucket[o.n] = (uint8_t)(rnd() % 100u * (rnd() % 3u)); }
        static uint32_t order[5000]; uint32_t ends[PW_BUCKETS]; static uint8_t hdr[512], list[8 * PW_BATCH_ITEMS], seen[5000];
        pw_sort(&o, order, ends); const pw_batch_key key = { 0x1234, 7, 1 }; uint32_t total = 0;
        for (uint32_t at = 0; at < o.n; at += PW_BATCH_ITEMS) {
            const uint32_t m = o.n - at < PW_BATCH_ITEMS ? o.n - at : PW_BATCH_ITEMS;
            pw_batch(&o, order, ends, at, m, &key, hdr, list);
            CHECK(R32(hdr) == 0x1234 && R32(hdr + 4) == 7 && hdr[12] == 1 && !hdr[14] && !hdr[15], "a batch's key");
            uint32_t from = 0;
            for (uint32_t q = 0; q < 248; q++) { const uint32_t to = R16(hdr + 0x10 + 2 * q); CHECK(to >= from && to <= m, "a bucket's end"); for (; from < to; from++) { const uint32_t e = R32(list + 8 * from); CHECK(e < 5000 && !seen[e] && o.bucket[e] == q && R32(list + 8 * from + 4) == ~e, "a draw in the wrong place"); seen[e] = 1; total++; } }
            CHECK(from == m, "a batch that does not end");
        }
        CHECK(total == 5000, "draws lost between the batches (%u)", total);
    }
    pw_list_free(&L); free(o.entry); free(o.inst); free(o.bucket);
    free(s_blk); s_blk = NULL; s_nblk = 0;
    trees(); free(s_blk); s_blk = NULL; s_nblk = 0;
    printf("made-up objects: %s\n", s_bad ? "WRONG" : "all right");
}
