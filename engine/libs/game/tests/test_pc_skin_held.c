/* test_pc_skin_held.c -- a character's body (../pc_skin_core.h) and what it holds (../pc_blend.c) are drawn as one. Both
 * real rules run on one made-up character in test_pc_blend.c's guest memory: updated at every tier's rate, its poses in two
 * records that take turns as in the game, some a frame late, teleports, changes of tier, out of the picture for a while.
 *     python -I test_pc_blend_run.py --test test_pc_skin_held.c */
#define main blend_main
#include "test_pc_blend.c"
#undef main
#include "../pc_skin_core.h"

#define NB 24u
typedef struct { D4 m[NB]; uint32_t ea, serial, tick; } record;
static record s_rec[2];
static uint32_t s_slot;
static psk_pool s_pool;
static D4 s_store[1024][NB];                            /* the poses' copies, by place */

static void copy(uint32_t unit) { memcpy(s_store[unit], s_rec[s_pool.pose[unit].ea >> 16 & 1u].m, sizeof s_store[0]); s_pool.pose[unit].state = PSK_READY; }
static int save(void* ctx, const psk_char* t, const psk_in* in)   /* (pc_skin.c pose_save) */
{
    (void)ctx;
    if (s_pool.pose[t->cur - 1u].state == PSK_EMPTY) {
        const record* o = &s_rec[in->slot ^ 1u];
        if (t->slot != (in->slot ^ 1u) || o->ea != t->ea || o->serial != t->serial || o->tick != t->tick) return 0;
        copy(t->cur - 1u);
    }
    return 1;
}

int main(void)
{
    static const double RATE[4] = { 0, 30, 15, 7.5 };
    vm_base = (uint8_t*)calloc(1, GUEST);
    if (!vm_base || !psk_pool_init(&s_pool, 1u << 20)) return 2;
    s_vt_plain = galloc(0x100);
    { const uint32_t d = galloc(16); const uint32_t h = galloc(16); W32(d, PLAIN_LOCAL); W32(s_vt_plain + 0x54, d); W32(h, HOLDER); W32(s_vt_plain + 0x98, h); }
    pcb_install();
    OK(pcb_on(), "not installed");
    s_what = "the body and what it holds";
    double worst = 0;
    uint32_t drawn = 0, blends = 0, back = 0, late = 0, jumps = 0, changes = 0, off = 0;
    for (int run = 0; run < 60; run++) {
        const double fps = run % 3 == 0 ? 60 : run % 3 == 1 ? 90 : 144;
        const thing man = thing_new(NB, 1);
        const int m = track(man), h = track(thing_new(1, 0));
        const double one[3] = {1, 1, 1}, hold[3] = {2, 9, 1}, q0[4] = {0, 0, 0, 1};
        D4 bind[NB];
        for (uint32_t k = 0; k < NB; k++) bind[k] = d_turn(frnd(-1, 1), 1, frnd(-1, 1), frnd(0, 3), frnd(-40, 40), frnd(-90, 90), frnd(-20, 20));
        attach(&s_things[h], man.node, 7, q0, one, hold);
        int tier = 1 + run % 3, due = 0, hidden = 0, was_seen = 0;
        clock_new(man.node, tier);
        psk_char t; memset(&t, 0, sizeof t);
        double last = 0, at = 0;
        uint32_t poses = 0;
        D4 root = d_id();
        int fresh = 1;
        for (uint32_t f = 1; f < 1500; f++) {
            const double now = f / fps;
            if (rnd(150) == 0) { const int to = (int)rnd(4); if (to != tier) { tier = to; clk(man.node)->tier = to; changes++; } }
            int pose = due; due = 0;
            if (fresh || !tier || now >= last + 1 / RATE[tier] - 1e-9) {
                if (rnd(60) == 0) { at += 5000; jumps++; }
                last = now;
                root = d_turn(0, 1, 0, 1.2 * now, 400 * now + at, 0, 150 * now);
                if (!fresh) updated(man.node);
                if (fresh || !tier || rnd(8)) pose = 1; else { due = 1; pose = 0; late++; }   /* its joints and its palette come a frame later */
                fresh = 0;
            }
            if (pose) {
                world_to(&man, root);
                s_slot ^= 1u;
                record* r = &s_rec[s_slot];
                r->ea = 0x100000u + (s_slot << 16); r->serial = ++poses; r->tick = 5000u + (uint32_t)(last * 1440.0 + 0.5);
                for (uint32_t k = 0; k < NB; k++) {
                    const D4 j = k ? d_mul(d_turn(1, k * 0.1, 0, sin(4 * last + k), 3.0 * k, 5, 1), root) : root;
                    put(man.matrices + 64u * k, j);
                    r->m[k] = d_mul(bind[k], get(man.matrices + 64u * k));
                }
                world_to(&s_things[h], d_mul(local_now(&s_things[h]), get(man.matrices + 64u * 8)));
            }
            clk(man.node)->alpha = tier ? (float)((now - last) * RATE[tier]) : 1.0f;
            frame((float)(1 / fps));
            if (hidden) hidden--; else if (rnd(100) == 0) hidden = 1 + (int)rnd(90);
            if (hidden) { was_seen = 0; continue; }     /* the body is not drawn; pc_blend.c still follows it */

            psk_in in; memset(&in, 0, sizeof in);
            pcb_skin_t sk;
            const record* r = &s_rec[s_slot]; const record* o = &s_rec[s_slot ^ 1u];
            in.model = man.node; in.body = 1; in.bones = NB; in.slot = s_slot;
            in.ea = r->ea; in.serial = r->serial; in.tick = r->tick; in.mark = r->serial;
            in.old_ea = poses > 1 ? o->ea : 0; in.old_serial = o->serial; in.old_tick = o->tick;
            for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) in.root[i][k] = (float)get(man.matrices).m[i][k];
            in.updates = wc_serial(man.node); in.known = 1; in.every = tier == 0; in.alpha = 1.0f;
            if (pcb_skin(man.node, &sk)) { in.follows = 1; in.updates = sk.serial; in.alpha = sk.t; memcpy(in.move, sk.move, 12); }
            int why;
            const int got = psk_step(&s_pool, &t, &in, f, f, save, NULL, &why);
            OK(!(got & PSK_NOROOM), "room");
            if ((got & PSK_NEW) || s_pool.pose[t.cur - 1u].state == PSK_EMPTY) copy(t.cur - 1u);
            drawn++; blends += (got & PSK_BLEND) != 0;
            if (!was_seen && (got & PSK_BLEND)) back++;
            double e = 0;
            for (uint32_t k = 0; k < NB; k++) {
                D4 body = s_store[t.cur - 1u][k];
                if (got & PSK_BLEND) body = d_lerp(s_store[t.prev - 1u][k], body, t.w);
                for (int i = 0; i < 3; i++) body.m[3][i] += t.move[i];
                const D4 joint = d_mul(bind[k], s_seen[m][k]);
                e = fmax(e, fmax(d_far(body, joint), 10 * d_axes(body, joint)));
            }
            const D4 want = d_mul(local_now(&s_things[h]), s_seen[m][8]);
            e = fmax(e, d_far(want, s_seen[h][0]));
            if (e > 0.1) { off++; if (off < 12) printf("  run %d frame %u tier %d: %g cm apart, w %g, %s, reason %d\n", run, f, tier, e, t.w, was_seen ? "seen before" : "just seen", why); }
            else worst = fmax(worst, e);
            was_seen = 1;
        }
        psk_forget(&s_pool, &t, 2000);
        s_pool.gone_out = s_pool.gone_in; free(s_pool.page); free(s_pool.pose); free(s_pool.gone); psk_pool_init(&s_pool, 1u << 20);
        clear();
    }
    OK(!off, "%u of %u frames with the body and its joints apart", off, drawn);
    OK(back > 100 && late > 100 && jumps > 100 && changes > 100, "too few cases: %u %u %u %u", back, late, jumps, changes);
    printf("%u frames drawn, %u blended; %u times back in the picture between two updates, %u late poses, %u teleports, %u changes of tier; at most %.4f cm apart\n",
           drawn, blends, back, late, jumps, changes, worst);
    printf("%s: %d checks, %d failed\n", s_fail ? "FAILED" : "OK", s_pass + s_fail, s_fail);
    return s_fail != 0;
}
