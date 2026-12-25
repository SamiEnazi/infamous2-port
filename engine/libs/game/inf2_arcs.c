/* inf2_arcs.c -- lightning arcs, the game's side (pc/arcs, PS3_PC_ARCS, default 1; 0 = the game's functions and job 217).
 *
 * What makes an arc (pc_arc_sim.h) and what draws it (libs/video/pc_arcs.h) is PC code on PC data; this file is the seam to
 * the game's effect actors, which are still translated:
 *   0x2CFAB8(emitter)        an emitter's step: its two ends (0x2CEC70: a bone, a point, an actor), then every node: job 217
 *                            was kicked here, one per node and run
 *   0x2CF8F0(emitter, pass)  hands the nodes to a render pass (0x2BB874)
 *   0x2CDF88(node, shader)   the pass's draw: one draw per arc over the job's vertices
 *   0x2CFEC8(emitter)        a frame without a step (paused): copied the job's arcs into the new frame's buffers
 * All four or none. Nothing in the game reads the arcs themselves: who is hit is the attack code's business (ray and sphere
 * casts of the powers, which then hand the arcs their ends); it reads a node's counts, box and light, written here as the
 * job wrote them.
 *
 * emitter: +0x14 definition, +0x20 middle of the ends (written), +0x34 actor, +0x70 / +0xD0 the two ends, +0x148 nodes.
 * node: +0x00 box, +0x50 ends and directions, +0x80 swing rates, +0x8C branch lean limits (cosines), +0x94 light sum,
 * +0xA4 swing start, +0xA8 pulse, +0xB0 arcs, +0xB4 vertices (addresses on the PS3; only "there are some" is read), +0xB8
 * vertices seen, +0xBA arcs made, +0xBB alive, +0xBC lit, +0xBD to make, +0xBE own points, +0xC4 colour odds, +0xD0 /
 * +0x130 ends of its own, +0x190 next, +0x198 the job's token (stays -1: no job, nobody waits). */
#include "inf2_fx_seam.h"
#include "inf2_worldclock.h"
#include "pc_fp.h"

/* ---- the game's functions ---- */
#define FN_STEP  0x002CFAB8u
#define FN_HAND  0x002CF8F0u
#define FN_DRAW  0x002CDF88u
#define FN_KEEP  0x002CFEC8u
#define FN_END   0x002CEC70u            /* (end, -> place, -> direction) */
#define FN_FREE  0x002CF808u            /* (emitter, node) */
#define FN_WORLD 0x002C11ACu            /* (-> 4 columns, actor) */
#define FN_VARI  0x002BC334u            /* (emitter, node) -> the shader variant */
#define FN_PASS  0x002BB874u            /* SubmitDraws; [arccol] and Black Lightning know this call by its return address */
#define LR_PASS  0x002CFA40u
#define FN_ROOM  0x00549E30u            /* (context, base index): a register through the game's setter, which makes room */

static fx_table  s_nodes = { .size = sizeof(arc_node) };
static uint64_t  s_n_step, s_n_node, s_n_whole, s_n_branch, s_n_rec, s_n_recarcs, s_n_draw, s_n_hidden, s_n_words, s_n_lost;

/* ---- settings and the frame, decoded when they change ---- */
#define NSTYLE 256u
static struct { uint32_t def; arc_style s; } s_style[NSTYLE];
static const arc_style* style_of(uint32_t def)              /* read where it lies every time: the lightning colours are written into it */
{
    uint32_t i = ((def * 2654435761u) >> 24) & (NSTYLE - 1u);
    if (s_style[i].def != def) { const uint32_t j = i ^ 1u; if (s_style[j].def == def || (s_style[i].def && !s_style[j].def)) i = j; }
    if (s_style[i].def != def) { s_style[i].def = def; s_style[i].s.have = 0; }
    (void)arc_style_read(&s_style[i].s, vm_base + def + 0x10u, vm_base + def + 0x130u);
    return &s_style[i].s;
}
static void frame_read(void)
{
    if (fx_frame()) {
        s_nodes.frame++;
        fx_sweep(&s_nodes);
        if (!(s_nodes.frame % 3000u) && s_n_node) {
            fprintf(stderr, "[arcs] last 3000 frames of the effects' clock: %llu emitter steps, %llu node updates (%llu out of view), %llu arcs + %llu branches begun,"
                            " %llu records of %llu arcs for %llu draws, %llu draws as PS3 words, %llu without room; %u nodes\n",
                    (unsigned long long)s_n_step, (unsigned long long)s_n_node, (unsigned long long)s_n_hidden, (unsigned long long)s_n_whole, (unsigned long long)s_n_branch,
                    (unsigned long long)s_n_rec, (unsigned long long)s_n_recarcs, (unsigned long long)s_n_draw, (unsigned long long)s_n_words, (unsigned long long)s_n_lost, s_nodes.nused);
            s_n_step = s_n_node = s_n_hidden = s_n_whole = s_n_branch = s_n_rec = s_n_recarcs = s_n_draw = s_n_words = s_n_lost = 0;
        }
    }
}

/* ---- 0x2CFAB8: an emitter's step ---- */
static uint32_t node_step(uint32_t ea, uint32_t def, const arc_style* s, const arc_in* in, uint32_t fresh, uint32_t born)
{
    fx_lock(&s_nodes);
    arc_node* n = (arc_node*)(fresh ? fx_get(&s_nodes, ea) : fx_find(&s_nodes, ea));
    if (!n) { fx_unlock(&s_nodes); return 0; }
    if (fresh) { static uint32_t salt; arc_reset(n, ea ^ (salt += 0x9E3779B9u)); }
    arc_move(n, in);
    if (born) {
        const uint32_t od = R32(ea + 0xC4u), p = R32(def + 0xD0u), npt = gptr(p) ? R16(def + 0x9Cu) : 0u, had = n->total;
        const uint32_t pts = npt ? R32(p) : 0u, pairs = npt ? R32(p + 0x10u) : 0u;
        static const uint8_t even[2] = { 85, 170 };
        arc_spawn(n, s, s_fr.now, born, gptr(od) ? vm_base + od : even, gptr(pts) ? vm_base + pts : NULL, npt, gptr(pairs) ? vm_base + pairs : NULL, R16(def + 0xA0u));
        s_n_whole += born; s_n_branch += n->total - had - born;
    }
    arc_out o;
    const uint32_t alive = arc_update(n, s, &s_fr, &o), total = n->total;
    const uint32_t at = n->in.pulse_at; const float per = n->in.pulse_per;
    fx_unlock(&s_nodes);
    s_n_node++; s_n_hidden += !o.seen;
    if (alive) { WV(ea, o.lo); WV(ea + 0xCu, o.hi); }
    for (uint32_t k = 0; k < 4u; k++) WF(ea + 0x94u + 4u * k, o.light[k]);
    if (at != in->pulse_at) { W32(ea + 0xA8u, at); WF(ea + 0xACu, per); }
    W32(ea + 0xB0u, ea); W32(ea + 0xB4u, ea);
    W32(ea + 0xB8u, (o.seen ? 1u : 0u) << 16 | (total < 255u ? total : 255u) << 8 | alive);
    W32(ea + 0xBCu, o.nlight << 24 | (R32(ea + 0xBCu) & 0x0000FFFFu));      /* lit; nothing left to make */
    return 1;
}
static void hook_step(ppu_context* c, ppu_hook_body body)
{
    (void)body;
    const uint32_t e = (uint32_t)c->gpr[3], def = R32(e + 0x14u), sp0 = (uint32_t)c->gpr[1];
    const uint64_t lr = c->lr;
    const uint32_t tmp = frame_in(c);
    fx_lock(&s_nodes);
    frame_read();
    const arc_style* s = style_of(def);
    fx_unlock(&s_nodes);
    s_n_step++;
    gcall(c, FN_END, e + 0x70u, tmp, tmp + 0x18u);          /* place, place, direction, direction: as a node holds them */
    gcall(c, FN_END, e + 0xD0u, tmp + 0xCu, tmp + 0x24u);
    arc_ends all = { RV(tmp), RV(tmp + 0xCu), RV(tmp + 0x18u), RV(tmp + 0x24u) };
    const uint32_t own = R8(def + 0x234u);
    float m[3][4]; int have_m = 0;
    uint32_t guard = 0;
    for (uint32_t node = R32(e + 0x148u), next; gptr(node) && guard++ < 4096u; node = next) {
        next = R32(node + 0x190u);
        const uint32_t cnt = R32(node + 0xB8u), total = cnt >> 8 & 255u, alive = cnt & 255u, b = R32(node + 0xBCu), born = b >> 16 & 255u;
        if (!(alive + born) || (total && !R32(node + 0xB0u))) { gcall(c, FN_FREE, e, node, 0); continue; }
        arc_in in;
        memset(&in, 0, sizeof in);
        in.ends = all;
        if (own && (R32(node + 0x120u) != R32(e + 0xC0u) || R32(node + 0x180u) != R32(e + 0x120u))) {     /* left behind on what it was made for */
            gcall(c, FN_END, node + 0xD0u, tmp, tmp + 0x18u);
            gcall(c, FN_END, node + 0x130u, tmp + 0xCu, tmp + 0x24u);
            in.ends.p0 = RV(tmp); in.ends.p1 = RV(tmp + 0xCu); in.ends.d0 = RV(tmp + 0x18u); in.ends.d1 = RV(tmp + 0x24u);
        }
        in.local = (b >> 8 & 255u) != 0;
        if (in.local) {
            if (!have_m) {
                gcall(c, FN_WORLD, tmp + 0x40u, R32(e + 0x34u), 0);
                for (uint32_t r = 0; r < 3u; r++) for (uint32_t k = 0; k < 4u; k++) m[r][k] = RF(tmp + 0x40u + 16u * k + 4u * r);
                have_m = 1;
            }
            memcpy(in.m, m, sizeof m);
        }
        WV(node + 0x50u, in.ends.p0); WV(node + 0x5Cu, in.ends.p1); WV(node + 0x68u, in.ends.d0); WV(node + 0x74u, in.ends.d1);
        for (uint32_t k = 0; k < 6u; k++) in.rate[k] = (float)R16(node + 0x80u + 2u * k) * 0.001f;
        in.cos_lo = RF(node + 0x8Cu); in.cos_hi = RF(node + 0x90u);
        in.swing_from = R32(node + 0xA4u); in.pulse_at = R32(node + 0xA8u); in.pulse_per = RF(node + 0xACu);
        if (!node_step(node, def, s, &in, !total && !alive, born)) { gcall(c, FN_FREE, e, node, 0); continue; }
        W32(node + 0xC4u, 0);
    }
    WV(e + 0x20u, av_mul(av_add(all.p0, all.p1), 0.5f)); WF(e + 0x2Cu, 0.0f);
    c->gpr[1] = sp0; c->lr = lr;
    c->gpr[3] = R32(e + 0x148u) != 0;
}

/* ---- 0x2CFEC8: a frame without a step ---- */
static void hook_keep(ppu_context* c, ppu_hook_body body)
{
    (void)body;
    const uint32_t e = (uint32_t)c->gpr[3], sp0 = (uint32_t)c->gpr[1];
    const uint64_t lr = c->lr;
    (void)frame_in(c);
    uint32_t guard = 0;
    for (uint32_t node = R32(e + 0x148u), next; gptr(node) && guard++ < 4096u; node = next) {
        next = R32(node + 0x190u);
        fx_lock(&s_nodes); const void* t = fx_find(&s_nodes, node); fx_unlock(&s_nodes);
        if (!R8(node + 0xBBu) || !R32(node + 0xB0u) || !t) gcall(c, FN_FREE, e, node, 0);
    }
    c->gpr[1] = sp0; c->lr = lr;
}

/* ---- 0x2CF8F0: the nodes in view to a pass ---- */
static void hook_hand(ppu_context* c, ppu_hook_body body)
{
    (void)body;
    const uint32_t e = (uint32_t)c->gpr[3], pass = (uint32_t)c->gpr[4], sp0 = (uint32_t)c->gpr[1];
    if (!(R32(pass + 0x288u) & 1u)) return;
    const uint64_t lr = c->lr;
    const uint32_t tmp = frame_in(c);
    uint32_t guard = 0;
    for (uint32_t node = R32(e + 0x148u), next; gptr(node) && guard++ < 4096u; node = next) {
        next = R32(node + 0x190u);
        if (!R8(node + 0xBBu) || !R32(node + 0xB0u)) { gcall(c, FN_FREE, e, node, 0); continue; }
        if (!R16(node + 0xB8u)) continue;
        if (g_pc_fp_body && pc_fp_arc(e, node)) continue;       /* (first person) */
        W32(tmp, gcall(c, FN_VARI, e, node, 0));
        for (uint32_t k = 0; k < 4u; k++) { W32(tmp + 0x10u + 4u * k, R32(node + 4u * k)); W32(tmp + 0x20u + 4u * k, R32(node + 0xCu + 4u * k)); }
        if (g_pc_fp_body) {                              /* (first person: the box follows it to his hands) */
            float box[2][3]; for (uint32_t k = 0; k < 6u; k++) { const uint32_t v = R32(node + 4u * k); memcpy(&box[k / 3u][k % 3u], &v, 4); }
            pc_fp_arc_box(box[0], box[1]);
            for (uint32_t k = 0; k < 6u; k++) { uint32_t v; memcpy(&v, &box[k / 3u][k % 3u], 4); W32(tmp + (k < 3u ? 0x10u + 4u * k : 0x20u + 4u * (k - 3u)), v); }
        }
        c->gpr[6] = tmp; c->gpr[7] = R32(R32(e + 0x14u) + 0x120u); c->gpr[8] = node; c->gpr[9] = tmp + 0x10u;
        c->lr = LR_PASS;
        gcall(c, FN_PASS, e, pass, 1);
    }
    c->gpr[1] = sp0; c->lr = lr;
}

/* ---- 0x2CDF88: the draw ---- */
static uint32_t node_record(uint32_t node)                  /* the record for this frame, made at its first draw */
{
    const uint32_t e = R32(node + 0xC0u);
    if (!gptr(e)) return 0;
    const uint32_t def = R32(e + 0x14u), actor = R32(e + 0x34u);
    frame_read();
    const arc_style* s = style_of(def);
    arc_node* n = (arc_node*)fx_find(&s_nodes, node);
    if (!n) return 0;
    const float blend = wc_on() && gptr(actor) && wc_serial(actor) ? wc_alpha(actor) : 1.0f;
    uint32_t eye; { uint32_t b[3]; memcpy(b, &s_fr.eye, 12); eye = b[0] ^ b[1] * 31u ^ b[2] * 961u; }
    if (n->rec_id && n->rec_now == s_fr.now && n->rec_serial == n->serial && n->rec_eye == eye && n->rec_blend == blend && pc_arcs_fresh(n->rec_id)) return n->rec_id;
    static float rec[PC_ARC_RECROWS(PC_ARC_MAX)][4];
    const uint32_t rows = arc_record(n, s, &s_fr, blend, rec);
    if (rows && g_pc_fp_body) pc_fp_arc_lead(rec + PC_ARC_HEAD, (rows - PC_ARC_HEAD) / PC_ARC_ROWS, PC_ARC_ROWS);      /* (first person) */
    n->rec_id = rows ? pc_arcs_publish((const float (*)[4])rec, rows) : 0u;
    n->rec_now = s_fr.now; n->rec_serial = n->serial; n->rec_eye = eye; n->rec_blend = blend;
    if (rows) { s_n_rec++; s_n_recarcs += (rows - PC_ARC_HEAD) / PC_ARC_ROWS; }
    return n->rec_id;
}
#define OPH(op, n) ((uint32_t)(op) << 24 | (uint32_t)(n))
static void hook_draw(ppu_context* c, ppu_hook_body body)
{
    (void)body;
    const uint32_t node = (uint32_t)c->gpr[3];
    fx_lock(&s_nodes);
    const uint32_t id = node_record(node);
    fx_unlock(&s_nodes);
    if (id) s_n_draw += (uint32_t)inf2_arcs_draw(c, id);
}
int inf2_arcs_draw(ppu_context* c, uint32_t id)
{
    const uint32_t ctx = R32(R32(P_GCM));
    /* the id in a register, a draw the engine fills from the record (rsx_draw_arcs.inc), the register cleared */
    const uint32_t ops[] = { OPH(PCR_OP_REGS, 3), 1, PC_ARC_REG, id, OPH(PCR_OP_DRAWX, 5), 5, 0, 3, 0, ~0u, OPH(PCR_OP_REGS, 3), 1, PC_ARC_REG, 0 };
    if (inf2_gfx_ops(ctx, ops, sizeof ops / sizeof ops[0], 1, 22)) return 1;
    const uint32_t w[] = { 1u << 18 | PC_ARC_REG, id, 1u << 18 | 0x1808u, 5, 1u << 18 | 0x1814u, 2u << 24, 1u << 18 | 0x1808u, 0, 1u << 18 | PC_ARC_REG, 0 };
    for (int i = 0; i < 2; i++) {
        const uint32_t cur = R32(ctx + 8u);
        if (cur >= R32(ctx) && cur + sizeof w <= R32(ctx + 4u)) {
            for (uint32_t k = 0; k < sizeof w / 4u; k++) W32(cur + 4u * k, w[k]);
            W32(ctx + 8u, cur + (uint32_t)sizeof w);
            s_n_words++;
            return 1;
        }
        const uint32_t sp0 = (uint32_t)c->gpr[1]; const uint64_t lr = c->lr;
        (void)frame_in(c);
        gcall(c, FN_ROOM, ctx, 0, 0);
        c->gpr[1] = sp0; c->lr = lr;
    }
    s_n_lost++;
    return 0;
}

static void arcs_install(void)
{
    static const struct { uint32_t a; ppu_hook_fn f; } h[] = { { FN_STEP, hook_step }, { FN_HAND, hook_hand }, { FN_DRAW, hook_draw }, { FN_KEEP, hook_keep } };
    if (!pc_arcs_on()) { fprintf(stderr, "[arcs] lightning arcs: the game's own (PS3_PC_ARCS=0)\n"); return; }
    for (int i = 0; i < 4; i++) if (!ppu_hook_exists(h[i].a)) { fprintf(stderr, "[arcs] lightning arcs: the game's own (no hook slot 0x%08X in this lift)\n", h[i].a); return; }
    if (!fx_chunk(&s_nodes, 64)) return;
    for (int i = 0; i < 4; i++) ppu_hook_set(h[i].a, h[i].f);
    fprintf(stderr, "[arcs] lightning arcs: one record per arc, shapes on the GPU, flicker on the game's 1/30 s (PS3_PC_ARCS=0: job 217)\n");
}
void inf2_arcs_install(void)
{
    void inf2_trails_install(void);                                             /* inf2_trails.c: a switch of its own */
    arcs_install();
    inf2_trails_install();
}
