/* rsx_steps.inc -- (GitHub issue 194) one image for each step of a small target.
 *
 * The game's glow uses each of its small targets several times a frame: a level is filled, blurred across into its
 * neighbour, and blurred down (times two) back over itself. On a Radeon R5 430 with AMD's 20.10.44 driver the first blur
 * read cache lines from before the fill, although the barrier between them is recorded: it got the last frame's doubled
 * picture, doubled it again, and in 16 frames a part of the screen was white.
 *
 * Here a small target that is drawn into after it was read (or for the first time in a frame) goes on in another image:
 * the n-th step of a frame has the n-th image. A read that comes too early then finds the same step of the frame before,
 * never a later step's result: nothing can feed on itself, and a glow that is one frame old cannot be seen.
 * A draw that keeps some of the target's pixels gets them copied into the new image first.
 *
 * PS3_RT_STEPS: 1 / 0; default: what the backend asks for (AMD cards). */
#define ST_IMGS 6u
#define ST_MAX_W 320u
#define ST_MAX_H 180u
static struct { u32 img[ST_IMGS]; u32 n, at, frame; } s_st[ENG_MAX_SURFACES];
static u64 s_st_n_new, s_st_n_copy, s_st_n_full;

#ifdef ST_STALE_TEST
/* Test builds only (never defined in the port's own build): the fault of #194 on any card. What reads a small target gets
 * it as it was before its last step. PS3_RT_STALE=1: the readers that are small targets themselves, 2: every reader. */
static struct { u32 of, old; } s_stale[256];
static u32 s_stale_n;
static int st_stale_mode(void) { static int m = -1; if (m < 0) { const char* e = getenv("PS3_RT_STALE"); m = e ? atoi(e) : 0; } return m; }
static void st_stale_keep(const eng_surface* s, u32 handle)
{
    u32 i = 0;
    while (i < s_stale_n && s_stale[i].of != handle) i++;
    if (i == s_stale_n) {
        if (i >= 256u) return;
        const u32 q = s->kq > 4u ? s->kq : 4u;
        const u32 h = (s->keep && g.be->color_target_create_guest)
            ? pcd_be()->color_target_create_guest(g.be->user, s->fmt, s->w, s->h, NULL, 0)
            : pcd_be()->color_target_create(g.be->user, s->fmt, eng_fxres_px(s->w, q), eng_fxres_px(s->h, q), NULL, 0);
        if (!h) return;
        s_stale[i].of = handle; s_stale[i].old = h; s_stale_n++;
    }
    pcd_be()->color_target_copy(g.be->user, s_stale[i].old, handle);
}
static u32 st_stale_read(u32 handle, int small)
{
    if (!st_stale_mode() || (!small && st_stale_mode() < 2)) return handle;
    for (u32 i = 0; i < s_stale_n; i++) if (s_stale[i].of == handle) return s_stale[i].old;
    return handle;
}
#endif

/* the slot's target is replaced or goes: its other images go with it (its handle is the caller's) */
static void st_drop(u32 slot)
{
    for (u32 i = 0; i < s_st[slot].n; i++)
        if (s_st[slot].img[i] && s_st[slot].img[i] != g.surfaces[slot].handle)
            pcd_be()->color_target_release(g.be->user, s_st[slot].img[i]);
    memset(&s_st[slot], 0, sizeof s_st[slot]);
    s_st_read &= ~(1ull << slot);
}
/* Something is about to be drawn into the slot's target; whole: every pixel of it, keeping none. */
static void st_write(u32 slot, int whole)
{
    if (slot >= ENG_MAX_SURFACES) return;
    eng_surface* s = &g.surfaces[slot];
    if (!s->handle || s->w > ST_MAX_W || s->h > ST_MAX_H) return;
    const u64 bit = 1ull << slot;
    const int first = !s_st[slot].n || s_st[slot].frame != g.frames;
    if (!first && !(s_st_read & bit)) return;           /* still the same step */
    s_st_read &= ~bit;
    if (!s_st[slot].n) { s_st[slot].img[0] = s->handle; s_st[slot].n = 1; s_st[slot].at = 0; }
    s_st[slot].frame = g.frames;
    const u32 at = s_st[slot].at, k = first ? 0u : at + 1u;
#ifdef ST_STALE_TEST
    if (st_stale_mode() && (!s_st_on || k == at || k >= ST_IMGS)) st_stale_keep(s, s->handle);
    if (!s_st_on) return;
#endif
    if (k == at) return;
    if (k >= ST_IMGS) { s_st_n_full++; return; }        /* more steps than images: the last one goes on, as without this */
    if (k >= s_st[slot].n) {
        const u32 q = s->kq > 4u ? s->kq : 4u;
        const u32 h = (s->keep && g.be->color_target_create_guest)
            ? pcd_be()->color_target_create_guest(g.be->user, s->fmt, s->w, s->h, NULL, 0)
            : pcd_be()->color_target_create(g.be->user, s->fmt, eng_fxres_px(s->w, q), eng_fxres_px(s->h, q), NULL, 0);
        if (!h) { s_st_n_full++; return; }
        s_st[slot].img[k] = h; s_st[slot].n = k + 1u;
    }
#ifdef ST_STALE_TEST
    if (st_stale_mode()) st_stale_keep(s, s_st[slot].img[k]);
    if (!whole) { pcd_be()->color_target_copy(g.be->user, s_st[slot].img[k], st_stale_read(s->handle, 1)); s_st_n_copy++; }
#else
    if (!whole) { pcd_be()->color_target_copy(g.be->user, s_st[slot].img[k], s->handle); s_st_n_copy++; }
#endif
    s->handle = s_st[slot].img[k];
    s_st[slot].at = k;
    s_st_n_new++;
    s_surf_gen++; s_dl_ev++;                            /* nothing kept of the old image holds */
}
/* no pixel is left out by its alpha: the test is off, or its rule is none of the seven that leave any out (as
 * rsx_fp_apply_alpha_test takes it; the glow's steps in the city come with the rule 0) */
static int st_no_alpha_test(void)
{
    const u32 f = PO_REG(M_ALPHA_FUNC);
    return !(PO_REG(M_ALPHA_TEST_ENABLE) & 1u) || f < 0x0200u || f > 0x0206u;
}
/* a draw of the engine, before any work for it */
static void st_draw(void)
{
    const u32 w = PO_REG(0x0200u) >> 16, h = PO_REG(0x0204u) >> 16, cm = PO_REG(M_COLOR_MASK) & 0x01010101u;
    if (!w || !h || w > ST_MAX_W || h > ST_MAX_H || !cm || !dc.n_packets || s_prt.on) return;
    u32 t[RSX_BE_MAX_COLOR_TARGETS];
    const u32 n = eng_current_target_set(t);
    const int whole = n == 1u && cm == 0x01010101u && !PO_REG(M_BLEND_ENABLE) && po_small() && po_whole_but_alpha() && st_no_alpha_test();
    for (u32 i = 0; i < n; i++) st_write(t[i], whole);
}
/* the two targets of a merged blur have changed places (rsx_post.inc) */
static void st_swap(u32 a, u32 b)
{
    const __typeof__(s_st[0]) x = s_st[a];
    const u64 ra = s_st_read >> a & 1u, rb = s_st_read >> b & 1u;
    s_st[a] = s_st[b]; s_st[b] = x;
    s_st_read = (s_st_read & ~(1ull << a | 1ull << b)) | rb << a | ra << b;
}
static void st_present(void)
{
    static int every = -1;
    if (every < 0) { const char* e = getenv("PS3_RT_STEPS_LOG"); every = e ? atoi(e) : 0; }
    if (every > 0 && g.frames && !(g.frames % (u32)every))
        fprintf(stderr, "[steps] frame %u: %llu new images for a step, %llu of them with a copy, %llu steps without one\n", g.frames,
                (unsigned long long)s_st_n_new, (unsigned long long)s_st_n_copy, (unsigned long long)s_st_n_full);
}
static void st_install(void)
{
    const char* e = getenv("PS3_RT_STEPS");
    s_st_on = !g.be->color_target_copy ? 0 : e && *e ? *e != '0' : g.be->rt_steps_wanted && g.be->rt_steps_wanted(g.be->user);
    if (s_st_on || e) fprintf(stderr, "[steps] small targets: %s (PS3_RT_STEPS)\n", s_st_on ? "an image for each step" : "one image");
}
