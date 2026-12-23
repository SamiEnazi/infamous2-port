/* inf2_tick_run.h -- the world's update loops with the world clock (track W1b, PS3_PC_TICK, default 1). Part of
 * inf2_dlogic.c, included once after tick_list, whose helpers it uses; inf2_tick_core.h decides who is due.
 *
 * What the game did in every drawn frame: go through ten phase lists (~415 members) and two tick lists (~640 items), ask each
 * item what it hangs on, order them anew, and tick all, over and over, until none says "not finished" (7 passes a frame).
 * Here: the members that are due, once; parents first; whoever waits for its animation job stands in a queue by job number,
 * of which only the first is asked about; whoever waits for its parent is run by its parent's end.
 *
 * The frame begins with phase 0 (0x46B7EC). A frame whose phases did not come through here (the module's phase group off) has
 * everybody due, and so has one without a world clock (PS3_PC_WORLDCLOCK=0) or with the game standing still.
 *
 * NEVER SKIPPED, by class (the code its update method leads to). Everything that is not in kPhase / kTick below, so also every
 * class nobody has read:
 *   tick 0x462F38 (40 classes, 2-4 items a frame) counts its frames of activity at +708, some also run while the game stands
 *   tick 0x398F34 (5)                             takes over the state of the object it is bound to
 *   tick 0x07776C (2)                             a light: the renderer reads its shadow direction; clears +933 each time
 *   tick 0x014858                                 an emitter's instance: writes the frame's own render record
 *   tick 0x2C6194, 0x2E9660                       curves and timelines played by another object's time
 *   tick 0x37C26C                                 one trail sample per tick
 *   main vtable 0x945F88 (ticks by 0x4A9EB0)      a big character drawn as Cole is: its submission 0x31EE84 -> 0x31E444 reads the
 *                                                 node's matrix (+0xB0) itself, twice a frame, past the blending
 *   vt+0xA4 0x46B0B0 (34), 0x490B60 (3), 0x49237C (2), 0x45C268      timelines that count frames, sums at +1428 / +1380
 *   ticks 0x46EA84, 0x6B0E88; vt+0xA4 0x062620, 0x07B03C, 0x2FCA44, 0x6A2BC4, 0x1938EC, 0x64ACF0      not read
 *   phase member 0x6A8EB0 (the characters' brains, ~43)   character_brain.cpp asks the clock itself, and looks in every frame
 *                                                 whether something happened to its character
 *   phase member 0x657224 (the AI manager), ~27 other members of phase 0, all of phases 5-9
 * A tick that may not be skipped keeps its tree at every frame (the clock is told: wc_promote); a phase member without an
 * entity runs by itself.
 * What may be skipped keeps what happened to it: its flags are only cleared by its own next update (0x361B3C's event list,
 * 0x1F4298's +2032 / +2036), its timers compare the clock's ticks. */
#include "inf2_tick.h"
#include "inf2_worldclock.h"
#include "inf2_tick_core.h"

/* the phase members with an entity: where it is. how 0: member - off, 1: the word at member + off */
static const struct { uint32_t code, off; uint8_t how; } kPhase[] = {
    { 0x0067F484u, 0x314, 0 },          /* a character's update 0x1F4298 */
    { 0x00028F44u, 0x090, 1 },          /* its marks, purged by time */
    { 0x0066F8A0u, 0x2B0, 0 },
    { 0x0067E8F4u, 0x2C4, 0 },          /* an emitter's audibility and state 0x1EC5C4 */
    { 0x0014A094u, 0x00C, 1 },          /* a character's ground probe (its query comes back later) */
    { 0x00148A8Cu, 0x00C, 1 },          /* its eight feelers' query */
    { 0x000323C8u, 0x618, 1 },          /* a model's clip fades */
};
enum { KPHASE = sizeof kPhase / sizeof kPhase[0] };
/* the ticks that may be skipped, with the vt+0xA4 they lead to */
static int tkr_may_skip(uint32_t vt, uint32_t tick, uint32_t a4)
{
    return vt != 0x00945F88u && (tick == 0x00323D8Cu || tick == 0x004A9EB0u) && (a4 == 0x0032557Cu || a4 == 0x004A95A4u || a4 == 0x0035C8D4u);
}

static int s_tkr;                                        /* PS3_PC_TICK */
static struct {
    int open, ok, clock;                                 /* phase 0 came through here; this frame is ours; the world clock is on */
    float dt;                                            /* the own time that is on (wc_enter), 0 = none */
    uint32_t base;                                       /* the twelve lists: world + 51020, 20 bytes each */
    uint8_t* done; int32_t *first, *next, *stack; int32_t room;
    struct tkr_pend { int32_t k; uint32_t mgr, tok; uint16_t at; uint8_t seq; }* pend; int32_t npend;
    int32_t* retry; int32_t nretry;
    volatile uint64_t phase_runs, runs, own_steps, asked, waits, woken, retries;
} K;

/* a tick list's item of this entity, in one of the two lists? */
static int tkr_listed(uint32_t e)
{
    if (!gok(e) || (e & 3u) || R32(e + 0xA8u) == 0xFFFFFFFFu) return 0;
    const uint32_t k = R32(e + 0xA4u);
    for (int w = 0; w < 2; w++) {
        const uint32_t at = K.base + 20u * (uint32_t)(TK_TICK0 + w), slots = R32(at);
        if (slots && k < R32(at + 4) && R32(slots + 4u * k) == e + 0xA0u) return 1;
    }
    return 0;
}
static uint32_t tkr_entity(uint32_t m, int kind)         /* a phase member's entity, 0 = none (yet) */
{
    if (!kPhase[kind].how) return tkr_listed(m - kPhase[kind].off) ? m - kPhase[kind].off : 0;
    const uint32_t e = R32(m + kPhase[kind].off);        /* (some keep the entity, some its tick item) */
    return tkr_listed(e) ? e : gok(e) && tkr_listed(e - 0xA0u) ? e - 0xA0u : 0;
}
static tk_class TK_CLASSIFY(void* ctx, int list, uint32_t obj)
{
    (void)ctx;
    tk_class c = { 0, TK_ALONE, 0 };
    const uint32_t vt = R32(obj);
    if (list < TK_TICK0) {
        const uint32_t code = R32(R32(vt + 8));
        for (int k = 0; k < KPHASE; k++)
            if (kPhase[k].code == code) {
                c.flags = (uint8_t)((k + 1) * TK_AUX);
                c.e = tkr_entity(obj, k);
                if (c.e) c.cat = TK_SCHED; else c.flags |= TK_LATE;
            }
        return c;
    }
    const int s = vt8_slot(vt);
    const uint32_t tick = s_vt8[s].thru ? s_vt8[s].thru : s_vt8[s].code, main = R32(obj - 0xA0u), a4 = R32(R32(main + 0xA4u));
    c.e = obj - 0xA0u;
    c.cat = tkr_may_skip(main, tick, a4) ? TK_SCHED : TK_EVERY;
    if (gp_kind(vt) != GP_4A9980) c.flags = TK_ASKPARENT;   /* (a rider's mount, 0x35C614; 0x465978) */
    return c;
}
static uint32_t TK_PARENT(void* ctx, uint32_t e, uint32_t item, int ask)
{
    if (!ask || !item) return R32(e + 0x1Cu);
    const uint32_t p = get_parent((ppu_context*)ctx, item, 0x0032E464u);
    return p ? p - 0xA0u : 0;
}

static uint64_t* s_tks[4];                              /* pc_stats.h: trees, due, entities, due */
static void tkr_stats_frame(void)
{
    static uint64_t was[4];
    if (!s_tks[0]) return;
    const uint64_t now[4] = { T.st.trees, T.st.due_trees, T.st.rows, T.st.due_rows };
    for (int i = 0; i < 4; i++) { pc_stat_add(s_tks[i], now[i] - was[i]); was[i] = now[i]; }
}
/* the frame's length for what runs next: dt, 0 = the frame's own. Put on only when it changes */
static void tkr_clock(float dt)
{
    if (dt == K.dt) return;
    if (K.dt != 0) wc_leave();
    if (dt != 0) wc_enter(dt);
    K.dt = dt;
}
static int tkr_begin(ppu_context* c, uint32_t base, int mine)
{
    K.base = base;
    for (int k = 0; k < TK_LISTS; k++) T.l[k].at = base + 20u * (uint32_t)k;
    const uint32_t w0 = R32(0x00A2C500u + 0x08u), w1 = R32(0x00A2C500u + 0x18u), w2 = R32(0x00A2C500u);
    float step, second, real;
    memcpy(&step, &w0, 4); memcpy(&second, &w1, 4); memcpy(&real, &w2, 4);
    K.dt = 0;
    K.clock = wc_on();
    if (K.clock) wc_frame();
    K.ok = tk_begin(c, step, real, !mine || !K.clock || !(second > 0));
    return K.ok;
}

int inf2_tick_phase(ppu_context* c, uint32_t state, uint32_t phase, uint32_t return_address)
{
    if (!s_tkr || c->thread_id != 1 || phase >= TK_TICK0) return 0;
    if (phase == 0) tkr_stats_frame();
    if (phase == 0) K.open = tkr_begin(c, state + 12u, 1);
    else if (!K.ok) return 0;
    if (!K.ok) return 0;
    tk_list* const l = &T.l[phase];
    if (!tk_sync(c, (int)phase)) return K.ok = 0;        /* (members that joined since) */
    for (int32_t k = 0;; k++) {
        k = tk_next_set(l->due, k, l->n);
        if (k >= l->n) {                                 /* the end; who joined while the list ran comes now, as in the game */
            if (R32(l->at + 4) == (uint32_t)l->n) break;
            const int32_t had = l->n;
            if (!tk_sync(c, (int)phase) || l->n <= had) break;
            k = had - 1;
            continue;
        }
        const uint32_t m = l->obj[k];
        if (!m || R32(R32(l->at) + 4u * (uint32_t)k) != m) continue;        /* it left meanwhile */
        const int32_t soon = tk_next_set(l->due, k + 1, l->n);
        if (soon < l->n) {
            const uint32_t a = l->obj[soon];
            __builtin_prefetch(vm_base + a); __builtin_prefetch(vm_base + (uint32_t)(a + 0x40u)); __builtin_prefetch(vm_base + (uint32_t)(a + 0x80u));
            if (phase == 4) { __builtin_prefetch(vm_base + (uint32_t)(a + 0x600u)); __builtin_prefetch(vm_base + (uint32_t)(a + 0x780u)); }
        }
        const int kind = l->flags[k] / TK_AUX - 1;
        if (l->row[k] >= 0 && kind >= 0 && kPhase[kind].how && tkr_entity(m, kind) != T.r[l->row[k]].e) tk_rehome(c, (int)phase, k);
        W32(state + 4, (uint32_t)k);                     /* the place of the one at work */
        tkr_clock(tk_step((int)phase, k));
        c->gpr[3] = m;
        gvcall(c, R32(R32(m) + 8), return_address);
        K.phase_runs++;
    }
    tkr_clock(0);
    return 1;
}

/* ---- the tick lists ---- */
static int tkr_room(int32_t n)
{
    if (n <= K.room) return 1;
    const int32_t want = n + n / 2 + 1024;
    if (!(TK_GROW(K.done, want) && TK_GROW(K.first, want) && TK_GROW(K.next, want) && TK_GROW(K.stack, 2 * want) && TK_GROW(K.pend, 2 * want) && TK_GROW(K.retry, want))) return 0;
    K.room = want;
    return 1;
}
/* the item's animation job, if its tick would only ask about that (poll_not_done's tests) */
static int tkr_job(uint32_t item, uint32_t vt, struct tkr_pend* out)
{
    const int s = vt8_slot(vt), kind = s_vt8[s].kind;
    if (!s_poll || !kind) return 0;
    const uint32_t e = item + (uint32_t)s_vt8[s].adj;
    if (kind == 1 ? R32(e + 472) != 0 : (int32_t)R32(e + 708) <= 0) return 0;
    const uint32_t a = R32(e + 400);
    if (!a || !R8(a + 1644)) return 0;
    const int8_t slot = (int8_t)R8(a + 1552);
    if (slot == -1) return 0;
    const uint32_t w = R32(a + 1552);                    /* {slot, seq, number}: numbers rise within a seq */
    out->mgr = (uint32_t)(384 * (int32_t)slot + R32(0x0099F698u)); out->tok = a + 1552;
    out->seq = (uint8_t)(w >> 16); out->at = (uint16_t)w;
    return 1;
}
static int tkr_job_done(ppu_context* c, const struct tkr_pend* p)
{
    c->gpr[3] = p->mgr; c->gpr[4] = p->tok;
    gcall(c, F_38ABF8(), 0x00032FFCu);                   /* the token test, as 0x32F24 calls it */
    K.asked++;
    return (uint8_t)c->gpr[3] != 0;
}
static int tkr_tick(ppu_context* c, int list, int32_t k) /* 1 = finished */
{
    tk_list* const l = &T.l[list];
    const uint32_t item = l->obj[k];
    if (!item || R32(R32(l->at) + 4u * (uint32_t)k) != item) return 1;      /* it left meanwhile (0 on both sides: the tree already knows; p3 asked such a one forever) */
    const uint32_t vt = R32(item);
    const int s = vt8_slot(vt);
    tkr_clock(tk_step(list, k));
    if (K.dt != 0) K.own_steps++;
    if (s_half_on > 0 && !K.clock) { t_half_item = item; t_half_e = s_vt8[s].kind ? item + (uint32_t)s_vt8[s].adj : 0; }
    if (s_thru && s_vt8[s].tfn) {                        /* (native/sys3) past the thunk, as in tick_list */
        c->gpr[3] = (uint32_t)(item + (uint32_t)s_vt8[s].tadj);
        c->ctr = s_vt8[s].code;
        c->gpr[2] = R32(R32(vt + 8) + 4);
        c->lr = 0x0032E764u;
        s_vt8[s].tfn(c);
        c->gpr[2] = TOC;
        S.thru++;
    } else {
        c->gpr[3] = item;
        gvcall(c, R32(vt + 8), 0x0032E764u);
    }
    t_half_e = 0;
    const int done = (int32_t)(uint32_t)c->gpr[3] == 2;
    S.ticks++; K.runs++;
    if (s_stats_s > 0) th_note(s, !done, 0);
    if (done) { tk_ticked(list, k); return 1; }
    S.ticks_not2++;
    struct tkr_pend p = { .k = k };
    if (R32(R32(l->at) + 4u * (uint32_t)k) == item && tkr_job(item, vt, &p)) K.pend[K.npend++] = p;
    else K.retry[K.nretry++] = k;
    return 0;
}
/* item k, and when it is finished whoever waited for it, and so on */
static void tkr_run(ppu_context* c, int list, int32_t k)
{
    int32_t n = 0;
    K.stack[n++] = k;
    while (n) {
        k = K.stack[--n];
        if (!tkr_tick(c, list, k)) continue;
        K.done[k] = 1;
        for (int32_t j = K.first[k]; j >= 0; j = K.next[j]) { K.stack[n++] = j; K.woken++; }     /* (the last to wait stands first: the first runs first) */
        K.first[k] = -1;
    }
}
/* the jobs' queue once through: whoever's job is done goes on. Of the jobs of one manager and seq the later ones are not done
 * before an earlier one is: one question each time, not one per item. 1 = somebody went on */
static int tkr_continue(ppu_context* c, int list, struct tkr_pend* first)
{
    struct { uint32_t mgr; uint16_t at; uint8_t seq; } held[16];
    int nheld = 0, moved = 0;
    const int32_t n = K.npend;                           /* (who kicks a job now stands behind these) */
    int32_t w = 0;
    first->mgr = 0;
    for (int32_t i = 0; i < n; i++) {
        const struct tkr_pend p = K.pend[i];
        int h = 0;
        while (h < nheld && !(held[h].mgr == p.mgr && held[h].seq == p.seq && p.at >= held[h].at)) h++;
        if (h == nheld && tkr_job_done(c, &p)) { K.pend[i].k = -1; tkr_run(c, list, p.k); moved = 1; continue; }
        if (h == nheld && nheld < 16) { held[nheld].mgr = p.mgr; held[nheld].at = p.at; held[nheld++].seq = p.seq; }
        if (!first->mgr) *first = p;
    }
    for (int32_t i = 0; i < K.npend; i++) if (K.pend[i].k >= 0) K.pend[w++] = K.pend[i];
    K.npend = w;
    return moved;
}
/* one tick list. 0 = no memory: the old loop does it */
static int tkr_list(ppu_context* c, uint32_t L, int w, uint32_t sp)
{
    const int list = TK_TICK0 + w;
    tk_list* const l = &T.l[list];
    if (!K.ok || !tk_refresh(c, list) || !tkr_room(l->n)) return K.ok = 0;
    const int32_t n = l->n;
    if (!n) return 1;
    W64(sp + 0x28, TOC);
    memset(K.done, 0, (size_t)n);
    memset(K.first, 0xFF, sizeof(int32_t) * (size_t)n);
    K.npend = K.nretry = 0;
    const uint64_t t2 = tsc();
    inf2_xf_list xl = { c, L, l->obj, l->parent, l->due, K.done, n };
    tk_xf_begin(&xl);                                    /* C3 takes what only has to know where it is; the rest that is not due is done */
    __atomic_store_n(&g_wws_crit_window, 1, __ATOMIC_RELAXED);
    S.passes++;
    for (int32_t k = 0; k < n; k++) {
        if (k + 8 <= n) { uint64_t e; memcpy(&e, K.done + k, 8); if (e == 0x0101010101010101ull) { k += 7; continue; } }
        if (K.done[k]) continue;
        const int32_t p = l->parent[k];
        if (p >= 0 && !K.done[p]) { K.next[k] = K.first[p]; K.first[p] = k; continue; }       /* its parent's end runs it */
        if (s_ahead) {
            int32_t a = k + 1;
            while (a < n && a < k + 8 && K.done[a]) a++;
            if (a < n && !K.done[a]) {
                const uint32_t e = l->obj[a] - 0xA0u;
                for (uint32_t at = 0; at <= 0x280; at += 0x40) __builtin_prefetch(vm_base + (uint32_t)(e + at));
            }
        }
        tkr_run(c, list, k);
    }
    while (K.npend || K.nretry) {
        S.passes++;
        struct tkr_pend first;
        int moved = tkr_continue(c, list, &first);
        const int32_t nr = K.nretry;                     /* whoever said "not finished" without a job: asked again each round, as the game does */
        if (nr) {
            K.nretry = 0;
            memcpy(K.stack + K.room, K.retry, sizeof(int32_t) * (size_t)nr);           /* (its second half: tkr_run's stack is the first) */
            for (int32_t i = 0; i < nr; i++) { const int32_t k = K.stack[K.room + i]; K.retries++; tkr_run(c, list, k); moved |= K.done[k]; }
        }
        if (moved || !first.mgr) continue;
        S.idle_passes++;
        tkr_clock(0);                                    /* (what runs meanwhile is nobody's own time) */
        const uint64_t ran = inf2_dlogic_help_jobs;
        if (inf2_dlogic_help) inf2_dlogic_help(first.mgr, first.tok);       /* that job, or another of its manager, on this thread */
        if (inf2_dlogic_help_jobs == ran && !nr && inf2_dlogic_idle_wait) { K.waits++; inf2_dlogic_idle_wait(first.mgr, first.tok); }
    }
    __atomic_store_n(&g_wws_crit_window, 0, __ATOMIC_RELAXED);
    tkr_clock(0);
    tk_xf_end(&xl);
    S.t_p2 += tsc() - t2;
    S.items += (uint32_t)n;
    return 1;
}
/* before the tick lists. 0 = the old loops */
static int tkr_ticks(ppu_context* c, uint32_t world)
{
    if (!s_tkr || c->thread_id != 1) return 0;
    if (!K.open) tkr_begin(c, world + 51020u, 0);
    K.open = 0;
    return K.ok;
}

/* 0x4AF3D8 (r3 entity, r4 what it hangs on now, r5 bone) */
static ppu_hook_fn s_before_reparent;
static void hook_reparent(ppu_context* c, ppu_hook_body body)
{
    const uint32_t e = (uint32_t)c->gpr[3], main = c->thread_id == 1;
    if (s_before_reparent) s_before_reparent(c, body); else ppu_hook_call(c, body);
    if (!main) { __atomic_store_n(&T.recheck, 1, __ATOMIC_RELEASE); return; }
    const uint64_t r3 = c->gpr[3], r4 = c->gpr[4];       /* (a parent's getter may be the game's) */
    tk_reparented(c, e);
    c->gpr[3] = r3; c->gpr[4] = r4;
}
/* Who blends (wc_blending): pcb_on and pc_skin_blending come with pc/skin. A tree without it keeps every object at every
 * frame, and the clock's 30 s line says so. */
#if defined(__has_include)
#if __has_include("ps3emu/pc_skin.h")
#include "pc_blend.h"
#include "ps3emu/pc_skin.h"
#define TKR_BLENDING pcb_on, pc_skin_blending
#endif
#endif
#ifndef TKR_BLENDING
#define TKR_BLENDING NULL, NULL
#endif
static void tkr_install(void)
{
    wc_blending(TKR_BLENDING);
    s_tkr = env_flag("PS3_PC_TICK", 1) && s_tick && !s_tick_chk && !s_poll_chk && !g_crit_probe && !env_flag("PS3_D_CHANGE", 0);
    pc_switch_add("PS3_PC_TICK", "World", "the update loops visit only what is due", s_tkr, NULL);
    if (!s_tkr) { fprintf(stderr, "[tick] the world's update loops go through every object in every frame (PS3_PC_TICK=0, or a check of the old loops is on)\n"); return; }
    T.fn = (tk_clock_fns){ wc_tier, wc_turn, wc_due, wc_promote, wc_forget, wc_lead };
    s_tks[0] = pc_stat_slot("World", "update lists", "things the game keeps in its update lists", PC_STAT_COUNT);
    s_tks[1] = pc_stat_slot("World", "update lists due", "things in the update lists that were due", PC_STAT_COUNT);
    s_tks[2] = pc_stat_slot("World", "entities", "entities in the game's update lists", PC_STAT_COUNT);
    s_tks[3] = pc_stat_slot("World", "entities due", "entities that were due an update", PC_STAT_COUNT);
    if (ppu_hook_exists(0x004AF3D8u)) { s_before_reparent = ppu_hook_get(0x004AF3D8u); ppu_hook_set(0x004AF3D8u, hook_reparent); }
    else T.untold = 1;
    fprintf(stderr, "[tick] the world's update loops visit what is due (PS3_PC_TICK), %s; new parents %s\n",
            wc_on() ? "by the world clock" : "which is everything: PS3_PC_WORLDCLOCK=0", T.untold ? "looked for (this lift has no slot 004AF3D8)" : "told by the game");
}
/* one line per statistics interval (stats_loop) */
static void tkr_report(double frames)
{
    static tk_stats was;
    static uint64_t w[7];
    if (!s_tkr || !(frames > 0)) return;
    tk_stats now;
    memcpy(&now, &T.st, sizeof now);
    const uint64_t v[7] = { K.phase_runs, K.runs, K.own_steps, K.asked, K.waits, K.woken, K.retries };
#define PER(x) ((double)(now.x - was.x) / frames)
    fprintf(stderr, "[tick] a frame: %.0f trees (every frame %.0f, of them %.0f for a member that is never skipped; world %.0f, far %.0f, hidden %.0f), due %.0f; "
                    "entities %.0f, due %.0f; phase members run %.0f, ticks %.0f (%.0f with an own step) | clock asked %.0f, jobs asked %.1f, slept %.2f, run by their parent's end %.1f, "
                    "asked again %.1f | changes %.2f, trees made anew %.3f, reordered %.4f, compacted %.4f; the largest tree %d, %.0f trees hang on something that has no tick\n",
            PER(trees), PER(tier_trees[0]), PER(every_trees), PER(tier_trees[1]), PER(tier_trees[2]), PER(tier_trees[3]), PER(due_trees), PER(rows), PER(due_rows),
            (double)(v[0] - w[0]) / frames, (double)(v[1] - w[1]) / frames, (double)(v[2] - w[2]) / frames, PER(asked), (double)(v[3] - w[3]) / frames,
            (double)(v[4] - w[4]) / frames, (double)(v[5] - w[5]) / frames, (double)(v[6] - w[6]) / frames, PER(changes), PER(regroups), PER(reorders), PER(compactions),
            now.largest, PER(loose_tops));
#undef PER
    was = now;
    memcpy(w, v, sizeof w);
}
