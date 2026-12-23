/* pose_test.c -- the PC pose evaluator (engine/libs/game/pose/) against job 218's PC function, on recorded jobs.
 *   python -I build.py pose_test.c ../../engine/libs/game/pose/pose_eval.c ../../engine/libs/spurs/native_jobs/job218.c   (all three builds: see all.py)
 *   pose_test.exe <list of recordings> [mode ...]
 * Every recording: the job as it is, then the evaluator: full detail from the packed clips, full detail from the unpacked rows,
 * each level of detail at the distance where it sets in (error in dots on the screen), shared, damaged inputs (no crash, no NaN). */
#include "jrec218.h"
#include "pose/pc_pose.h"
#include <math.h>
#include <float.h>
extern const wws_nmod wws_nmod_218;
pp_count g_pp_count; int g_pp_lod = 1, g_pp_share = 0, g_pp_bake = 1;
#ifndef TEST_API
#define TEST_API pp_api_v3
#endif
static const pp_api* api = &TEST_API;

typedef struct { uint32_t ea, n; uint8_t* p; } wr;
typedef struct { wr w[64]; uint32_t n; uint8_t mem[1 << 18]; uint32_t used; } cap;
static cap A, B, C;
static void cap_put(cap* c, uint32_t ea, const uint8_t* p, uint32_t n) { if (c->n < 64 && c->used + n <= sizeof c->mem) { c->w[c->n] = (wr){ ea, n, c->mem + c->used }; memcpy(c->mem + c->used, p, n); c->used += n; c->n++; } else { printf("CAP\n"); exit(3); } }
static void ref_put(wws_njob* nj, uint32_t ea, const uint8_t* s, uint32_t n, const uint8_t* d) { (void)d; (void)nj; cap_put(&A, ea, s, n); }
static const uint8_t* my_read(void* me, uint32_t ea, uint32_t n) { (void)me; return (uint64_t)ea + n < 0x100000000ull && have(ea, n ? n : 1) ? vm + ea : NULL; }
static void my_write(void* me, uint32_t ea, const uint8_t* p, uint32_t n) { cap_put((cap*)me, ea, p, n); }
static int fetch(const cap* c, uint32_t ea, uint8_t* to, uint32_t n)
{
    uint32_t got = 0;
    for (uint32_t i = 0; i < c->n; i++) { const wr* w = &c->w[i]; if (w->ea >= ea && w->ea + w->n <= ea + n) { memcpy(to + (w->ea - ea), w->p, w->n); got += w->n; } }
    return got == n;
}
static float rf(const uint8_t* p) { const uint32_t v = be(p); float f; memcpy(&f, &v, 4); return f; }
static uint32_t u16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }

/* the recorded job as a request: what natives/main/pose_commands.cpp writes */
static uint8_t s_data[0x40000];
static int request(const wws_njob* nj, pp_req* q)
{
    memset(q, 0, sizeof *q);
    const uint8_t* kp = nj->params; const wws_nbuf *r = &nj->buf[1], *l = &nj->buf[2];
    if (r->list || !l->list) return 0;
    q->rig = r->ea; q->rig_size = r->size; q->now = (int32_t)be(kp + 0x30);
    for (int i = 0; i < 16; i++) q->root[i] = rf(kp + 0x40 + 4 * i);
    q->bones = be(kp + 0x80); q->palette = be(kp + 0x84); q->chans = be(kp + 0x88);
    q->nl = (uint16_t)u16(kp + 0x8E); q->nn = (uint16_t)u16(kp + 0x8C);
    uint32_t at = 0;
    for (uint32_t o = 0; o + 8 <= l->size; o += 8) {
        const uint32_t n = be(vm + l->ea + o) & 0x7FFF, ea = be(vm + l->ea + o + 4);
        if (!n) continue;
        if (!have(ea, n) || at + n + 32 > sizeof s_data) return 0;
        memcpy(s_data + at + (ea & 15), vm + ea, n); at += (n + 15) & ~15u;
    }
    memset(s_data + at, 0, 64);
    if (q->nl > PP_MAX_LEAVES || q->nn > PP_MAX_LEAVES) return 0;
    for (uint32_t i = 0; i < q->nl; i++) { const uint8_t* e = s_data + 16 * i; q->leaf[i] = (pp_leaf){ .clip = be(e), .time = rf(e + 8), .mirror = e[7] & 1, .swaps = e[12] & 1, .ntouch = e[12] & 2 ? e[13] : 0, .touch = (uint16_t)u16(e + 14) }; }
    for (uint32_t i = 0; i < q->nn; i++) { const uint8_t* e = s_data + 16 * (q->nl + i); q->node[i] = (pp_node){ .kind = (uint16_t)u16(e), .a = (uint16_t)u16(e + 2), .b = (uint16_t)u16(e + 4), .mirror = e[7] & 1, .swaps = e[12] & 1, .ntouch = e[12] & 2 ? e[13] : 0, .touch = (uint16_t)u16(e + 14), .t = rf(e + 8) }; }
    q->touch_at = 16 * (q->nl + q->nn); q->touch = q->touch_at + u16(kp + 0x90);
    q->cursor = q->touch + u16(kp + 0x92); q->cursor_size = u16(kp + 0x94); q->values = q->cursor + q->cursor_size;
    const uint32_t s60 = q->values + u16(kp + 0x96), np = u16(kp + 0x9A);
    q->data = s_data; q->data_size = at + 16; q->back_size = u16(kp + 0x98);
    for (uint32_t k = 0; k < np && q->nback < PP_MAX_BACK; k++) { const uint32_t n = be(s_data + s60 + 8 * k) & 0x7FFF, ea = be(s_data + s60 + 8 * k + 4); if (n) q->back[q->nback++] = (pp_piece){ n, ea }; }
    return 1;
}

static uint32_t rigN(const pp_req* q) { return u16(vm + q->rig + 2); }
typedef struct { double pos, pos_sum, skin, rot, ch, back; uint64_t n; uint32_t joint, sj; } err;
static const char* s_path;
/* the two results apart: joints' places (cm); a skinned point 8 cm off each joint; channels */
static int compare(const cap* a, const cap* b, const pp_req* q, err* e)
{
    static uint8_t x[64 * 512], y[64 * 512]; const uint32_t N = rigN(q);
    if (!fetch(a, q->bones, x, 64 * N) || !fetch(b, q->bones, y, 64 * N)) { printf("no bones %s\n", s_path); return 0; }
    for (uint32_t j = 0; j < N; j++) {
        double d = 0, r = 0;
        for (int k = 0; k < 3; k++) { const double u = rf(x + 64 * j + 48 + 4 * k) - rf(y + 64 * j + 48 + 4 * k); d += u * u; }
        for (int m = 0; m < 3; m++) for (int k = 0; k < 3; k++) { const double u = fabs(rf(x + 64 * j + 16 * m + 4 * k) - rf(y + 64 * j + 16 * m + 4 * k)); if (u > r) r = u; }
        d = sqrt(d); if (!(d < 1e9)) { printf("NaN joint %u %s\n", j, s_path); return 0; }
        e->pos_sum += d; e->n++;
        if (d > e->pos) { e->pos = d; e->joint = j; } if (r > e->rot) e->rot = r;
    }
    if (q->palette) {
        if (!fetch(a, q->palette, x, 48 * N) || !fetch(b, q->palette, y, 48 * N)) { printf("no palette %s\n", s_path); return 0; }
        const uint8_t* ib = vm + be(vm + q->rig + 0x24);
        for (uint32_t j = 0; j < N; j++) {
            /* the joint's place in the bind pose, and 8 cm above it: the inverse of the inverse matrix */
            const uint8_t* I = ib + 48 * j; double p[3], m_[3][3], t_[3];
            for (int r = 0; r < 3; r++) { for (int k = 0; k < 3; k++) m_[r][k] = rf(I + 16 * r + 4 * k); t_[r] = -rf(I + 16 * r + 12); }
            const double det = m_[0][0] * (m_[1][1] * m_[2][2] - m_[1][2] * m_[2][1]) - m_[0][1] * (m_[1][0] * m_[2][2] - m_[1][2] * m_[2][0]) + m_[0][2] * (m_[1][0] * m_[2][1] - m_[1][1] * m_[2][0]);
            if (fabs(det) < 1e-9) continue;
            for (int k = 0; k < 3; k++) {
                double z[3][3]; memcpy(z, m_, sizeof z); for (int r = 0; r < 3; r++) z[r][k] = t_[r];
                p[k] = (z[0][0] * (z[1][1] * z[2][2] - z[1][2] * z[2][1]) - z[0][1] * (z[1][0] * z[2][2] - z[1][2] * z[2][0]) + z[0][2] * (z[1][0] * z[2][1] - z[1][1] * z[2][0])) / det + (k == 1 ? 8 : 0);
            }
            double d = 0;
            for (int m = 0; m < 3; m++) { double u = rf(x + 48 * j + 16 * m + 12) - rf(y + 48 * j + 16 * m + 12); for (int k = 0; k < 3; k++) u += p[k] * (rf(x + 48 * j + 16 * m + 4 * k) - rf(y + 48 * j + 16 * m + 4 * k)); d += u * u; }
            d = sqrt(d); if (d > e->skin) { e->skin = d; e->sj = j; }
        }
    }
    if (q->chans) {
        const uint32_t nu = u16(vm + q->rig + 4 + u16(vm + q->rig + 4) + 0x12), n = (4 * nu + 15) & ~15u;
        if (n) { if (!fetch(a, q->chans, x, n) || !fetch(b, q->chans, y, n)) { printf("no channels\n"); return 0; }
        for (uint32_t i = 0; i < nu; i++) { const double d = fabs(rf(x + 4 * i) - rf(y + 4 * i)); if (d > e->ch) e->ch = d; } }
    }
    for (uint32_t k = 0; k < q->nback; k++) {
        const uint32_t n = q->back[k].size;
        if (n > sizeof x || !fetch(a, q->back[k].ea, x, n) || !fetch(b, q->back[k].ea, y, n)) { printf("no hand back\n"); return 0; }
        for (uint32_t i = 0; i + 4 <= n; i += 4) { const float u = rf(x + i), v = rf(y + i); if (be(x + i) != be(y + i) && fabsf(u) < 1e7f && fabsf(v) < 1e7f && fabsf(u) > 1e-6f) { const double d = fabs(u - v); if (d > e->back) e->back = d; } }
    }
    return 1;
}
static uint32_t s_rnd = 1; static uint32_t rnd(void) { return s_rnd = s_rnd * 1664525u + 1013904223u; }

int main(int c, char** v)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    vm = VirtualAlloc(0, 0x100000000ull, MEM_RESERVE, PAGE_READWRITE);
    FILE* f = fopen(v[1], "r"); char line[600]; int jobs = 0, skipped = 0, bad = 0, verbose = c > 2;
    err direct = {0}, rows = {0}, lod[PP_LODS] = {0}, sh = {0}; uint64_t kept[PP_LODS] = {0}, all[PP_LODS] = {0}, steps[PP_LODS] = {0}, lv[PP_LODS] = {0}, la[PP_LODS] = {0}, poses[PP_LODS] = {0}, fuzz_ok = 0, fuzz_no = 0; uint32_t why[8] = {0};
    double early = 0, worst_px[PP_LODS] = {0}, sum_px[PP_LODS] = {0}; uint64_t npx[PP_LODS] = {0}, over[PP_LODS] = {0};
    static const float limit[PP_LODS] = { 0, 3.0f, 8.0f, 13.0f, 22.0f };          /* level l sets in at 1.5 dots / 0.7 / this */
    while (fgets(line, sizeof line, f)) {
        char* t = strchr(line, '\t'); if (t) *t = 0;
        line[strcspn(line, "\r\n")] = 0; s_path = line;
        wws_njob nj; if (!jr_load(line, &nj)) { skipped++; continue; }
        pp_req q;
        if (!request(&nj, &q)) { skipped++; continue; }
        static uint8_t zero[0x8000];
        for (uint32_t k = 0; k < q.nback; k++) if (!have(q.back[k].ea, q.back[k].size)) prime(q.back[k].ea, zero, q.back[k].size);
        nj.put = ref_put; A.n = A.used = 0;
        if (!wws_nmod_218.run(&nj)) { skipped++; continue; }
        jobs++;
        pp_io io = { my_read, my_write, &B }; static uint8_t keep[sizeof s_data]; memcpy(keep, s_data, q.data_size);
        pp_req z = q; int no;
        g_pp_lod = 0; g_pp_share = 0; g_pp_bake = 0;
        B.n = B.used = 0; no = api->eval(&z, &io);
        if (no) { why[no & 7]++; bad++; if (verbose) printf("declined %d %s\n", no, line); continue; }
        const double w = direct.pos;
        if (!compare(&A, &B, &q, &direct)) bad++;
        if (verbose && direct.pos > w && direct.pos > 0.02) printf("direct: %.4f cm joint %u %s\n", direct.pos, direct.joint, line);
        /* far away before its clips are unpacked (the first poses of everybody who comes along) */
        if (rigN(&q) >= 48) for (int l = 1; l < PP_LODS; l++) {
            err e = {0}; g_pp_lod = 1; z = q; z.px_per_cm = 1.5f / 0.7f / limit[l] * 0.999f; memcpy(s_data, keep, q.data_size); B.n = B.used = 0;
            if (api->eval(&z, &io) || !compare(&A, &B, &q, &e)) { bad++; continue; }
            if (e.skin * z.px_per_cm > early) early = e.skin * z.px_per_cm;
            if (e.skin * z.px_per_cm > 8) { printf("level %d, not unpacked: joint %u, %.1f cm = %.1f dots off %s\n", l, e.sj, e.skin, e.skin * z.px_per_cm, line); bad++; }
        }
        g_pp_lod = 0;
        g_pp_bake = 1; z = q; memcpy(s_data, keep, q.data_size); B.n = B.used = 0; api->eval(&z, &io);
        while (api->bake_one(&io)) ;
        const uint64_t was = g_pp_count.direct;
        z = q; memcpy(s_data, keep, q.data_size); B.n = B.used = 0; no = api->eval(&z, &io);
        const double w2 = rows.pos;
        if (no || !compare(&A, &B, &q, &rows)) bad++;
        if (verbose && rows.pos > w2 && rows.pos > 0.05) printf("rows: %.4f cm joint %u %s (direct leaves %llu)\n", rows.pos, rows.joint, line, (unsigned long long)(g_pp_count.direct - was));
        if (rigN(&q) >= 48) {
            g_pp_lod = 1;
            for (int l = 0; l < PP_LODS; l++) {
                z = q; z.px_per_cm = l ? 1.5f / 0.7f / limit[l] * 0.999f : 100.0f;
                const pp_count k = g_pp_count; err e = {0};
                memcpy(s_data, keep, q.data_size); C.n = C.used = 0; io.me = &C; no = api->eval(&z, &io); io.me = &B;
                if (no || g_pp_count.lod[l] == k.lod[l]) { if (verbose) printf("lod %d: %d %s\n", l, no, line); bad++; continue; }
                if (!compare(&B, &C, &q, &e)) { bad++; continue; }
                kept[l] += g_pp_count.joints - k.joints; all[l] += g_pp_count.joints_all - k.joints_all; steps[l] += g_pp_count.steps - k.steps; lv[l] += g_pp_count.leaves - k.leaves; la[l] += g_pp_count.leaves_all - k.leaves_all; poses[l]++;
                if (getenv("JOINTS") && atoi(getenv("JOINTS")) == l) { static uint8_t x_[64 * 512], y_[64 * 512]; fetch(&B, q.bones, x_, 64 * rigN(&q)); fetch(&C, q.bones, y_, 64 * rigN(&q)); for (uint32_t j = 0; j < rigN(&q); j++) { double d = 0, r = 0; for (int k = 0; k < 3; k++) d += fabs(rf(x_ + 64 * j + 48 + 4 * k) - rf(y_ + 64 * j + 48 + 4 * k)); for (int k = 0; k < 12; k++) if ((k & 3) < 3) r += fabs(rf(x_ + 64 * j + 4 * k) - rf(y_ + 64 * j + 4 * k)); if (d > 0.5 || r > 0.05) printf("  joint %u off %.2f cm, turned %.3f\n", j, d, r); } }
                const double px = e.skin * z.px_per_cm;
                sum_px[l] += px; npx[l]++; if (px > worst_px[l]) { worst_px[l] = px; if (0) printf("lod %d: %.2f dots (%.2f cm) joint %u rig %X %s\n", l, px, e.skin, e.sj, q.rig, strrchr(line, 92)); if (getenv("MATS") && atoi(getenv("MATS")) == (int)e.sj) { static uint8_t x_[64 * 512], y_[64 * 512]; fetch(&B, q.bones, x_, 64 * rigN(&q)); fetch(&C, q.bones, y_, 64 * rigN(&q)); for (int r = 0; r < 4; r++) printf("   %9.3f %9.3f %9.3f | %9.3f %9.3f %9.3f\n", rf(x_ + 64 * e.sj + 16 * r), rf(x_ + 64 * e.sj + 16 * r + 4), rf(x_ + 64 * e.sj + 16 * r + 8), rf(y_ + 64 * e.sj + 16 * r), rf(y_ + 64 * e.sj + 16 * r + 4), rf(y_ + 64 * e.sj + 16 * r + 8)); } } if (px > 2.5) { over[l]++; if (verbose) printf("lod %d: %.2f dots (%.2f cm) joint %u rig %X %s\n", l, px, e.skin, e.sj, q.rig, strrchr(line, 92)); if (getenv("MATS") && atoi(getenv("MATS")) == (int)e.sj) { static uint8_t x_[64 * 512], y_[64 * 512]; fetch(&B, q.bones, x_, 64 * rigN(&q)); fetch(&C, q.bones, y_, 64 * rigN(&q)); for (int r = 0; r < 4; r++) printf("   %9.3f %9.3f %9.3f | %9.3f %9.3f %9.3f\n", rf(x_ + 64 * e.sj + 16 * r), rf(x_ + 64 * e.sj + 16 * r + 4), rf(x_ + 64 * e.sj + 16 * r + 8), rf(y_ + 64 * e.sj + 16 * r), rf(y_ + 64 * e.sj + 16 * r + 4), rf(y_ + 64 * e.sj + 16 * r + 8)); } }
                if (e.pos > lod[l].pos) lod[l].pos = e.pos; if (e.skin > lod[l].skin) lod[l].skin = e.skin;
            }
            /* shared: the second one of two alike must be the first one's */
            g_pp_share = 1; z = q; z.px_per_cm = 0.1f; memcpy(s_data, keep, q.data_size); io.me = &B; B.n = B.used = 0; api->eval(&z, &io);
            z = q; z.px_per_cm = 0.1f; memcpy(s_data, keep, q.data_size); C.n = C.used = 0; io.me = &C; no = api->eval(&z, &io); io.me = &B;
            if (no || !compare(&B, &C, &q, &sh)) bad++;
            g_pp_share = 0;
        }
        /* damaged: numbers of the request and of its values changed */
        g_pp_lod = 1;
        for (int k = 0; k < 6; k++) {
            z = q; memcpy(s_data, keep, q.data_size); z.px_per_cm = k & 1 ? 0.3f : 0;
            static const uint32_t odd[] = { 0xFFFFFFFF, 0x7FC00000, 0x7F800000, 0xFF800000, 0x7F7FFFFF, 0, 0x80000000, 0x00000001 };
            for (int m = 0; m < 3; m++) {
                const uint32_t r = rnd() >> 8, val = odd[rnd() >> 8 & 7]; float fv; memcpy(&fv, &val, 4);
                switch (r % 5) {
                case 0: z.leaf[r / 5 % q.nl].time = fv; break;
                case 1: if (q.nn) z.node[r / 5 % q.nn].t = fv; break;
                case 2: if (q.data_size > q.cursor + 24) { const uint32_t at = q.cursor + r / 5 % (q.data_size - q.cursor - 20); wbe(s_data + at, val); } break;
                case 3: if (q.nn) z.node[r / 5 % q.nn].a = (uint16_t)(rnd() >> 8); break;
                case 4: z.root[r / 5 % 16] = fv; break;
                }
            }
            B.n = B.used = 0; no = api->eval(&z, &io);
            if (no) { fuzz_no++; if (B.n) { printf("wrote and declined %s\n", line); bad++; } continue; }
            fuzz_ok++;
            const uint32_t N = rigN(&q); static uint8_t x[64 * 512];
            if (fetch(&B, q.bones, x, 64 * N)) for (uint32_t i = 0; i < 16 * N; i++) { const float u = rf(x + 4 * i); if (!(u == u) || fabsf(u) > FLT_MAX) { printf("damaged input: NaN out, joint %u %s\n", i / 16, line); bad++; break; } }
        }
        memcpy(s_data, keep, q.data_size);
        api->quiet((uint32_t)jobs, 64u << 20);
    }
#define SAY(what_, e) printf("%-8s joints' places: worst %.4f cm, mean %.5f; skinned point worst %.4f; axes %.5f; channels %.5f; handed back %.5f\n", what_, (e).pos, (e).n ? (e).pos_sum / (e).n : 0, (e).skin, (e).rot, (e).ch, (e).back)
    printf("%d jobs, %d skipped, %d bad; declined by reason %u %u %u %u %u %u %u\n", jobs, skipped, bad, why[1], why[2], why[3], why[4], why[5], why[6], why[7]);
    SAY("packed", direct); SAY("rows", rows); SAY("shared", sh);
    for (int l = 0; l < PP_LODS; l++) if (npx[l]) printf("level %d: joints %.1f of %.1f, steps %.1f, clips sampled %.2f of %.2f; worst skinned point %.2f dots, mean %.2f, over 2.5 dots %llu of %llu (%.2f cm)\n", l,
        (double)kept[l] / poses[l], (double)all[l] / poses[l], (double)steps[l] / poses[l], (double)lv[l] / poses[l], (double)la[l] / poses[l], worst_px[l], sum_px[l] / npx[l], (unsigned long long)over[l], (unsigned long long)npx[l], lod[l].skin);
    printf("far before the clips are unpacked: worst skinned point %.2f dots\n", early);
    printf("damaged: %llu done, %llu declined. bakes %llu (%.1f MB), stale %llu, evicted %llu, rigs %llu, plans %llu, shared %llu\n", (unsigned long long)fuzz_ok, (unsigned long long)fuzz_no, (unsigned long long)g_pp_count.bakes, g_pp_count.bake_bytes / 1048576.0, (unsigned long long)g_pp_count.stale, (unsigned long long)g_pp_count.evicted, (unsigned long long)g_pp_count.rigs, (unsigned long long)g_pp_count.plans, (unsigned long long)g_pp_count.shared);
    return bad != 0;
}
