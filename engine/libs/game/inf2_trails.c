/* inf2_trails.c -- trails (sparks, embers) and streaks (flat pieces), the game's side (pc/arcs, PS3_PC_TRAILS, default 1;
 * 0 = the game's functions and the jobs 205 and 207).
 *
 * Their life is pc_trail_sim.h, their picture libs/video/pc_trail_eval.h; this file is the seam to the emitters, which are
 * still translated, as are the functions that ask for new pieces (0x2CCF2C, 0x2D637C) and that hand nodes to a render pass
 * (0x2CD590, 0x2D6FEC: they read a node's box, counts and "there are some" words, written here):
 *   0x2CD7E0(emitter)      a streak emitter's step: new pieces, the dead go; kicked job 207 per node and run
 *   0x2CC4C0(node, shader) its draw: four vertices a piece over the job's sprites
 *   0x2CD2C8(emitter)      a frame without a step (paused): copied the job's pieces into the new frame's buffers
 *   0x2D6A24, 0x2D5A74, 0x2D679C    the same three of a trail emitter (job 205)
 * All six or none. What a trail emitter asks the world (the plane below it, 0x2BFE5C, kept in the actor) is asked as before.
 *
 * streak emitter: +0x14 definition, +0x60 nodes. node: +0x00 box, +0x1C pieces, +0x20 new, +0x24 sprites, +0x28 and +0x30
 *   addresses (only "there are some"), +0x2C bytes of births, +0x34 births (144 bytes each, next at +0x80), +0x38 next,
 *   +0x3C the one before, +0x40 the job's token (stays -1: no job, nobody waits)
 * trail emitter: the same, +0x34 actor. node: +0x00 box, +0x74, +0x7C addresses, +0x78 points, +0x80 pieces, +0x84 new, +0xA4
 *   births (256 bytes), +0xA8 next, +0xAC the one before, +0xB0 token */
#include "inf2_fx_seam.h"
#include "pc_trail_sim.h"

#define FN_S_STEP 0x002CD7E0u
#define FN_S_DRAW 0x002CC4C0u
#define FN_S_KEEP 0x002CD2C8u
#define FN_T_STEP 0x002D6A24u
#define FN_T_DRAW 0x002D5A74u
#define FN_T_KEEP 0x002D679Cu
#define FN_PLANE  0x002BFE5Cu           /* (actor, -> how many, -> planes) */
#define FN_PLACE  0x004AB55Cu           /* (-> 4 columns, object) */

/* where the two kinds keep the same things */
typedef struct { uint32_t next, have, fresh, births, some, iters, wait, pool, pool_n, pool_free; int kind; } layout;
static const layout s_streak = { 0x38u, 0x1Cu, 0x20u, 0x34u, 0x30u, 0x0069F12Cu, 0x002CC8F4u, 0x00A80020u, 0x50u, 0x34u, PC_REC_STREAKS };
static const layout s_trail  = { 0xA8u, 0x80u, 0x84u, 0xA4u, 0x7Cu, 0x0069FA34u, 0x002D5CF8u, 0x00A844D0u, 0x40u, 0x24u, PC_REC_TRAILS };

typedef struct {
    tr_node  t;
    int      kind;
    uint32_t def, serial;
    tr_mat   m;                                             /* a trail: the world into the emitter's space */
    av3      pull;
    uint32_t rec_id, rec_serial;
    arc_frame rec_f;                                        /* the frame the record was made for */
} node_t;
static int node_made(void* n) { tr_node* t = &((node_t*)n)->t; t->pc = (tr_piece*)malloc(64u * sizeof *t->pc); t->room = t->pc ? 64u : 0u; return t->pc != NULL; }
static fx_table s_nodes = { .size = sizeof(node_t), .made = node_made };
static uint64_t s_n_step[2], s_n_node[2], s_n_new[2], s_n_rec[2], s_n_recp[2], s_n_draw[2], s_n_fade;

#define NSTYLE 256u
static struct { uint32_t def; tr_style s; } s_style[NSTYLE];
static const tr_style* style_of(uint32_t def, int kind)
{
    uint32_t i = ((def * 2654435761u) >> 24) & (NSTYLE - 1u);
    if (s_style[i].def != def) { const uint32_t j = i ^ 1u; if (s_style[j].def == def || (s_style[i].def && !s_style[j].def)) i = j; }
    if (s_style[i].def != def) { s_style[i].def = def; s_style[i].s.have = 0; }
    (void)tr_style_read(&s_style[i].s, kind, vm_base + def + 0x10u, vm_base + def + 0x130u);
    return &s_style[i].s;
}
static void frame_read(void)
{
    if (!fx_frame()) return;
    s_nodes.frame++;
    fx_sweep(&s_nodes);
    if (s_nodes.frame % 3000u || !(s_n_step[0] + s_n_step[1])) return;
    for (int k = 0; k < 2; k++)
        fprintf(stderr, "[trails] last 3000 frames of the effects' clock, %s: %llu emitter steps, %llu node updates, %llu pieces begun, %llu records of %llu pieces for %llu draws\n",
                k ? "trails" : "streaks", (unsigned long long)s_n_step[k], (unsigned long long)s_n_node[k], (unsigned long long)s_n_new[k],
                (unsigned long long)s_n_rec[k], (unsigned long long)s_n_recp[k], (unsigned long long)s_n_draw[k]);
    fprintf(stderr, "[trails] %llu light pictures sent; %u nodes\n", (unsigned long long)s_n_fade, s_nodes.nused);
    memset(s_n_step, 0, sizeof s_n_step); memset(s_n_node, 0, sizeof s_n_node); memset(s_n_new, 0, sizeof s_n_new);
    memset(s_n_rec, 0, sizeof s_n_rec); memset(s_n_recp, 0, sizeof s_n_recp); memset(s_n_draw, 0, sizeof s_n_draw); s_n_fade = 0;
}

/* the game's way to give a node back: whoever is walking the list is told, out of the list, to the pool */
static void node_free(ppu_context* c, const layout* l, uint32_t e, uint32_t node)
{
    gcall(c, l->iters, e + 0x60u, node, 0);
    const uint32_t next = R32(node + l->next), prev = R32(node + l->next + 4u);
    W32(prev ? prev + l->next : e + 0x60u, next);
    W32(next ? next + l->next + 4u : e + 0x64u, prev);
    W32(node + l->next + 4u, 0); W32(node + l->next, 0);
    gcall(c, l->wait, node, 0, 0);
    W32(l->pool + l->pool_n, R32(l->pool + l->pool_n) - 1u);
    W32(node, R32(l->pool + l->pool_free));
    W32(l->pool + l->pool_free, node);
}

/* ---- a node: the pieces it was asked for, then its update; what the game reads of it is written. 0 = no room for its state ---- */
typedef struct { tr_mat m; av3 pull; float planes[2][4]; uint32_t nplanes; const uint8_t *pts, *tris; } trail_in;
static int node_step(uint32_t ea, const layout* l, uint32_t def, const tr_style* s, const trail_in* in)
{
    static uint32_t salt;
    const uint32_t have = R32(ea + l->have), fresh = R32(ea + l->fresh), k = l->kind == PC_REC_TRAILS;
    fx_lock(&s_nodes);
    node_t* n = (node_t*)fx_find(&s_nodes, ea);
    const int known = n && have && n->kind == l->kind;
    if (!n) n = (node_t*)fx_get(&s_nodes, ea);
    if (!n) { fx_unlock(&s_nodes); return 0; }
    if (!known) { n->t.n = 0; n->t.moved = 1; n->rec_id = 0; }       /* its address is used again */
    n->kind = l->kind; n->def = def; n->serial++;
    tr_rnd j; tr_seed(&j, ea ^ (salt += 0x9E3779B9u));
    const uint32_t was = n->t.n;
    uint32_t b = R32(ea + l->births);
    if (!k) {
        n->pull = av(0, 0, 0);
        for (uint32_t i = 0; fresh && gptr(b) && i < 64u; i++, b = R32(b + 0x80u)) tr_birth_streaks(&n->t, s, &j, vm_base + b, s_fr.now);
    } else {
        n->m = in->m; n->pull = in->pull;
        if (fresh && gptr(b)) tr_birth_trails(&n->t, s, &j, vm_base + b, in->pts, in->tris, &n->m, s_fr.now, fresh);
        if (in->nplanes) {
            float pl[2][4];
            for (uint32_t i = 0; i < in->nplanes; i++) tr_plane_in(pl[i], in->planes[i], &n->m);
            tr_hits(&n->t, s, &j, (const float (*)[4])pl, in->nplanes, n->pull, s_fr.now, TR_AHEAD);
        }
    }
    s_n_new[k] += n->t.n - was; s_n_node[k]++;
    const uint32_t left = tr_update(&n->t, s, &s_fr, n->pull);
    const av3 lo = n->t.lo, hi = n->t.hi;
    fx_unlock(&s_nodes);
    if (left) { WV(ea, lo); WV(ea + 0xCu, hi); }
    W32(ea + l->have, left); W32(ea + l->fresh, 0); W32(ea + l->births, 0); W32(ea + l->some, ea);
    if (!k) { W32(ea + 0x24u, left); W32(ea + 0x28u, ea); W32(ea + 0x2Cu, 0); }
    else { W32(ea + 0x74u, ea); W32(ea + 0x78u, left * (s->steps + 1u)); }
    return 1;
}
static uint32_t nodes_step(ppu_context* c, const layout* l, uint32_t e, uint32_t def, const tr_style* s, const trail_in* in)
{
    uint32_t guard = 0;
    for (uint32_t node = R32(e + 0x60u), next; gptr(node) && guard++ < 4096u; node = next) {
        next = R32(node + l->next);
        const uint32_t have = R32(node + l->have);
        if (!(have + R32(node + l->fresh)) || (have && !R32(node + l->some)) || !node_step(node, l, def, s, in)) node_free(c, l, e, node);
    }
    return R32(e + 0x60u) != 0;
}

/* ---- the steps ---- */
static void hook_s_step(ppu_context* c, ppu_hook_body body)
{
    (void)body;
    const uint32_t e = (uint32_t)c->gpr[3], def = R32(e + 0x14u), sp0 = (uint32_t)c->gpr[1];
    const uint64_t lr = c->lr;
    (void)frame_in(c);
    fx_lock(&s_nodes); frame_read(); const tr_style* s = style_of(def, PC_REC_STREAKS); fx_unlock(&s_nodes);
    s_n_step[0]++;
    const uint32_t r = nodes_step(c, &s_streak, e, def, s, NULL);
    c->gpr[1] = sp0; c->lr = lr;
    c->gpr[3] = r;
}
/* the world into the space of the thing the emitter hangs on: a bone, an object, or the world itself */
static tr_mat trail_space(ppu_context* c, uint32_t actor, uint32_t tmp)
{
    tr_mat m = { av(1, 0, 0), av(0, 1, 0), av(0, 0, 1), av(0, 0, 0) };
    const uint32_t on = R32(actor + 0x180u);
    if (!gptr(on)) return m;
    const uint32_t vt = R32(on), what = gptr(vt) ? gcall_desc(c, R32(vt + 0x10u), on) : 0u, type = gptr(what) ? R32(what + 4u) : 0u;
    uint32_t at = R32(on + 0xF8u) + ((R32(actor + 0x184u) + 1u) << 6);
    if ((int32_t)type <= 4 || (int32_t)type > 0xD9 || !gptr(at)) { gcall(c, FN_PLACE, tmp, on, 0); at = tmp; }
    const tr_mat w = tr_columns(vm_base + at);
    const av3 a = av_cross(w.y, w.z), b = av_cross(w.z, w.x), d = av_cross(w.x, w.y);      /* the rows of its inverse, times the determinant */
    const float det = av_dot(d, w.z);
    if (!(fabsf(det) > 1e-20f) || !(fabsf(det) < 1e20f)) return m;
    const float k = 1.0f / det;
    m.x = av_mul(av(a.x, b.x, d.x), k); m.y = av_mul(av(a.y, b.y, d.y), k); m.z = av_mul(av(a.z, b.z, d.z), k);
    m.t = av_mul(tr_turn(&m, w.t), -1.0f);
    return m;
}
static void trail_input(ppu_context* c, uint32_t e, uint32_t def, uint32_t tmp, trail_in* in)
{
    const uint32_t actor = R32(e + 0x34u), mesh = R32(def + 0xD0u), how = R32(def + 0xECu);
    memset(in, 0, sizeof *in);
    if (R8(def + 0x17Cu)) {
        W32(tmp, 0);
        gcall(c, FN_PLANE, actor, tmp, tmp + 0x20u);
        in->nplanes = R32(tmp) < 2u ? R32(tmp) : 2u;
        for (uint32_t k = 0; k < in->nplanes; k++) ab_f4(in->planes[k], vm_base + tmp + 0x20u + 16u * k);
    }
    if (gptr(mesh) && R16(def + 0x9Cu)) {
        const uint32_t p = R32(mesh), t = R32(mesh + 8u);
        if (gptr(p) && gptr(t)) { in->pts = vm_base + p; in->tris = vm_base + t; }
    }
    in->m = trail_space(c, actor, tmp + 0x40u);
    in->pull = how <= 1u ? RV(def + 0xB8u) : av(0, 0, 0);
    if (how == 1u) in->pull = tr_turn(&in->m, in->pull);
}
static void hook_t_step(ppu_context* c, ppu_hook_body body)
{
    (void)body;
    const uint32_t e = (uint32_t)c->gpr[3], def = R32(e + 0x14u), sp0 = (uint32_t)c->gpr[1];
    const uint64_t lr = c->lr;
    const uint32_t tmp = frame_in(c);
    fx_lock(&s_nodes); frame_read(); const tr_style* s = style_of(def, PC_REC_TRAILS); fx_unlock(&s_nodes);
    s_n_step[1]++;
    uint32_t r = 0;
    if (R32(e + 0x60u)) {                                   /* nothing in it: nothing to ask for */
        trail_in in;
        trail_input(c, e, def, tmp, &in);
        r = nodes_step(c, &s_trail, e, def, s, &in);
    }
    c->gpr[1] = sp0; c->lr = lr;
    c->gpr[3] = r;
}

/* ---- a frame without a step: births wait in the frame's memory, so they are taken now; nothing else changes ---- */
static void nodes_keep(ppu_context* c, const layout* l)
{
    const uint32_t e = (uint32_t)c->gpr[3], def = R32(e + 0x14u), sp0 = (uint32_t)c->gpr[1];
    const uint64_t lr = c->lr;
    const uint32_t tmp = frame_in(c);
    fx_lock(&s_nodes); frame_read(); const tr_style* s = style_of(def, l->kind); fx_unlock(&s_nodes);
    trail_in in; int asked = 0;
    uint32_t guard = 0;
    for (uint32_t node = R32(e + 0x60u), next; gptr(node) && guard++ < 4096u; node = next) {
        next = R32(node + l->next);
        const uint32_t have = R32(node + l->have), fresh = R32(node + l->fresh);
        fx_lock(&s_nodes); const void* known = fx_find(&s_nodes, node); fx_unlock(&s_nodes);
        if (!(have + fresh) || (have && !known)) { node_free(c, l, e, node); continue; }
        if (!fresh) continue;
        if (l->kind == PC_REC_TRAILS && !asked) { trail_input(c, e, def, tmp, &in); asked = 1; }
        if (!node_step(node, l, def, s, &in)) node_free(c, l, e, node);
    }
    c->gpr[1] = sp0; c->lr = lr;
}
static void hook_s_keep(ppu_context* c, ppu_hook_body body) { (void)body; nodes_keep(c, &s_streak); }
static void hook_t_keep(ppu_context* c, ppu_hook_body body) { (void)body; nodes_keep(c, &s_trail); }

/* ---- the draws ---- */
static uint32_t fade_record(void)                           /* the light picture and its view, once per frame that has a faded piece */
{
    static uint32_t id; static arc_frame made;
    if (!s_fr.use_grid) return 0;
    if (id && pc_arcs_fresh(id) && !memcmp(&made, &s_fr, sizeof made)) return id;
    static float r[PC_FADE_RECROWS][4];
    id = pc_arcs_publish((const float (*)[4])r, tr_record_fade(r, &s_fr));
    made = s_fr; s_n_fade++;
    return id;
}
static uint32_t node_record(uint32_t ea, int kind)          /* the record for this frame, made at its first draw */
{
    static const float quad[16] = { 0, 0, 0.5f, -0.5f, 1, 0, -0.5f, -0.5f, 1, 1, -0.5f, 0.5f, 0, 1, 0.5f, 0.5f }, side[2] = { 0, 1 };
    frame_read();
    node_t* n = (node_t*)fx_find(&s_nodes, ea);
    if (!n || n->kind != kind || !n->t.n) return 0;
    if (n->rec_id && n->rec_serial == n->serial && pc_arcs_fresh(n->rec_id) && !memcmp(&n->rec_f, &s_fr, sizeof s_fr)) return n->rec_id;
    const tr_style* s = style_of(n->def, kind);
    static float rec[PC_REC_ROWS][4];
    const int k = kind == PC_REC_TRAILS;
    const uint32_t rows = tr_record(rec, &n->t, s, &s_fr, k ? tr_place(&n->m, s_fr.eye) : s_fr.eye, n->pull, fade_record(), k ? side : quad, s_fr.now);
    n->rec_id = rows ? pc_arcs_publish((const float (*)[4])rec, rows) : 0u;
    n->rec_serial = n->serial; n->rec_f = s_fr;
    if (rows) { s_n_rec[k]++; s_n_recp[k] += k ? (rows - PC_TRAIL_HEAD) / PC_TRAIL_ROWS : (rows - PC_STREAK_HEAD) / PC_STREAK_ROWS; }
    return n->rec_id;
}
static void draw(ppu_context* c, int kind)
{
    fx_lock(&s_nodes);
    const uint32_t id = node_record((uint32_t)c->gpr[3], kind);
    fx_unlock(&s_nodes);
    if (id) s_n_draw[kind == PC_REC_TRAILS] += (uint32_t)inf2_arcs_draw(c, id);
}
static void hook_s_draw(ppu_context* c, ppu_hook_body body) { (void)body; draw(c, PC_REC_STREAKS); }
static void hook_t_draw(ppu_context* c, ppu_hook_body body) { (void)body; draw(c, PC_REC_TRAILS); }

void inf2_trails_install(void)
{
    static const struct { uint32_t a; ppu_hook_fn f; } h[] = { { FN_S_STEP, hook_s_step }, { FN_S_DRAW, hook_s_draw }, { FN_S_KEEP, hook_s_keep },
                                                               { FN_T_STEP, hook_t_step }, { FN_T_DRAW, hook_t_draw }, { FN_T_KEEP, hook_t_keep } };
    if (!pc_trails_on()) { fprintf(stderr, "[trails] trails and streaks: the game's own (PS3_PC_TRAILS=0)\n"); return; }
    for (int i = 0; i < 6; i++) if (!ppu_hook_exists(h[i].a)) { fprintf(stderr, "[trails] trails and streaks: the game's own (no hook slot 0x%08X in this lift)\n", h[i].a); return; }
    if (!fx_chunk(&s_nodes, 64)) return;
    for (int i = 0; i < 6; i++) ppu_hook_set(h[i].a, h[i].f);
    fprintf(stderr, "[trails] trails and streaks: one record per node, points on the GPU at the drawn frame's time (PS3_PC_TRAILS=0: jobs 205 and 207)\n");
}
