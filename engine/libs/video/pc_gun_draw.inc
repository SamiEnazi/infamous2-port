/* pc_gun_draw.inc -- (guns) Cole's gun, a model of our own (rsx_pcr_lists.c; the pack and its place: libs/game/pc_gun_model.c).
 *
 * The game's renderer draws a character piece by piece, in every pass (shadow maps, depth, light, picture). The gun is one more
 * piece of Cole: after a piece of his that has the right kind of material, the same pass draws the gun with that piece's
 * programs and state, our mesh, our pictures, and Cole's own pose (PCR_OP_POSE). So it is lit, shadowed, fogged and blended
 * between two poses exactly as his hand is, and it cannot slip out of it: its vertices hang on the hand's own bone. */
#include "../game/pc_gun_model.h"
#include "../game/pc_fp.h"
int pc_guns_on(void);                           /* game/pc_guns.c */
static const pcr_mesh* s_gun_piece;             /* the owned mesh of the piece being drawn */
#include "../../include/ps3emu/pc_skin.h"
static int s_gun_log = -1;

/* PS3_PC_GUN_PIECES=<ms>: every piece of every character of Cole's bone count, so long after the first one, for 60 ms */
extern uint8_t* vm_base;
static void gun_piece_log(rsx_dispatch* e, const pcr_pose* ps, const pcr_mesh* m, u32 nidx)
{
    unsigned long long ps3_ms_now(void);
    static unsigned long long at; static int n;
    static u64 mine[128]; static u32 nmine;
    if (s_gun_log == 0) return;
    static const pcr_pose nopose;
    if (!ps) {                                    /* drawn with a palette of its own: only the meshes seen on Cole */
        u32 k = 0; while (k < nmine && mine[k] != m->guid) k++;
        if (k == nmine) return;
        ps = &nopose;
    } else if (ps->bones != g_pc_gun_bones) return;
    else { u32 k = 0; while (k < nmine && mine[k] != m->guid) k++; if (k == nmine && nmine < 128u) mine[nmine++] = m->guid; }
    if (s_gun_log < 0) { const char* v = getenv("PS3_PC_GUN_PIECES"); s_gun_log = v ? atoi(v) : 0; if (!s_gun_log) return; }
    const unsigned long long t = ps3_ms_now();
    if (!at) at = t + (unsigned long long)s_gun_log;
    if (t < at) return;
    if (t - at > 60u || n > 1500) { s_gun_log = 0; return; }
    n++;
    const u32* r = e->regs;
#define R_(m) r[(m) >> 2]
    fprintf(stderr, "[gun-log] cur %u bones %u | mesh %llx numv %u nidx %u key %08X npal %u | ca %08X z %08X fmt %08X rect %08X %08X mask %08X blend %u | fp %08X vps %u | va",
            ps->cur, ps->bones, (unsigned long long)m->guid, m->numv, nidx, m->key, ps->npal, R_(0x0210), R_(0x0214), R_(0x0208), R_(0x0200), R_(0x0204), R_(0x0324), R_(0x0310), R_(0x08E4), R_(0x1EA0));
    for (u32 a = 0; a < 16u; a++) if (R_(0x1740 + 4 * a) >> 4 & 15u) fprintf(stderr, " %u:%08X/%08X", a, R_(0x1740 + 4 * a), R_(0x1680 + 4 * a));
    fprintf(stderr, " | tex");
    for (u32 u = 0; u < 16u; u++) if (R_(0x1A0C + 32 * u) >> 31) fprintf(stderr, " %u:%08X/%08X/%08X", u, R_(0x1A00 + 32 * u), R_(0x1A04 + 32 * u), R_(0x1A18 + 32 * u));
    for (u32 u = 0; u < 16u; u++) if (R_(0x1A0C + 32 * u) >> 31 && R_(0x1A18 + 32 * u) == 0x00010001u) {
        const uint8_t* b = vm_base + 0xC0000000u + R_(0x1A00 + 32 * u);
        fprintf(stderr, " =%u:%02X%02X%02X%02X%02X%02X%02X%02X", u, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
    }
    fprintf(stderr, "\n");
#undef R_
}

/* Which piece it follows. Cole's pieces come once a pass each; the one with a plain material (one colour picture, no bumps, no shine
 * picture: its other pictures are one dot) has programs that need nothing we do not have. It is told apart by its vertex and index
 * counts, as the shadow pass draws another copy of the same piece.
 * Not every outfit has one: in the robe's (cole_kessler) one of the four dots is a picture, in cole_reaper all are. The programs are the
 * same, so the gun is drawn with dots of its own in their place. Looked for in this order, each for a part of a second: 4 dots, 3 dots,
 * then any of that material: up to three real ones behind the colour, then a dot, and the light pass has no sixth picture */
static struct { u32 numv, nidx; int plain, dots; u32 seen, bones; } s_gun_near;
static u32 s_gun_n[4];                          /* drawn: with a material, depth only; not his; no plain piece */
static int gun_real(const u32* r, u32 u)        /* a material's picture: DXT with mips */
{
    const u32 f = r[(0x1A04 + 32 * u) >> 2] >> 8 & 0x9Fu, f2 = r[(0x1A04 + 32 * u) >> 2] >> 16 & 0xFFu;
    return r[(0x1A0C + 32 * u) >> 2] >> 31 && f >= 0x86u && f <= 0x88u && f2 >= 2u;
}
static int gun_dot(const u32* r, u32 u) { return r[(0x1A18 + 32 * u) >> 2] == 0x00010001u; }
static int gun_unit(const u32* r, int need)     /* the unit of the piece's colour picture: 0, behind the light's picture 1; -1 = not plain enough */
{
    for (u32 u = 0; u < 2u; u++) {
        if (!gun_real(r, u)) continue;
        int dots = 0, real = 0;
        for (u32 k = 1; k < 5u; k++) { if (gun_dot(r, u + k)) dots++; else real += gun_real(r, u + k); }
        if (dots == 4) return (int)u;
        return dots < need || dots + real != 4 || !gun_dot(r, u + 4) || (!u && gun_real(r, 5)) ? -1 : (int)u;
    }
    return -1;
}
static void gun_draw(rsx_dispatch* e, u32 ix_off, u32 ix_fmt, u32 nidx)
{
    static int on = -1;
    if (on < 0) on = pc_guns_on();
    const pcr_pose* const ps = g_pcr_pose;
    const u32 bones = g_pc_gun_bones;
    if (!on || !ps || !bones || ps->bones != bones || !s_gun_piece) return;
    if (__builtin_expect(s_gun_near.bones != bones, 0)) { memset(&s_gun_near, 0, sizeof s_gun_near); s_gun_near.bones = bones; s_gun_near.dots = 4; pc_gun_model_can(1); }    /* another rig: another outfit */
    const u32 key = g_pcr_skin_key, *r = e->regs;
    const int depth = (key >> 4 & 0xFFu) == 0xFFu;           /* only the place is skinned: a shadow map's piece */
    int unit = -1;
    if (!depth) {
        unit = gun_unit(r, s_gun_near.dots);
        if (unit >= 0 && !s_gun_near.plain && (!unit || s_gun_near.dots == 4) && r[(0x1740 + 12) >> 2] == 0xA44u && r[(0x1740 + 32) >> 2] == 0xA33u && pc_gun_model_mine(pc_skin_row_ea(ps->cur))) { s_gun_near.numv = s_gun_piece->numv; s_gun_near.nidx = nidx; s_gun_near.plain = 1; s_gun_near.seen = 0; pc_gun_model_can(1); }
    }
    if (!s_gun_near.plain) {
        if (depth) return;                                   /* (says nothing about its pictures) */
        s_gun_n[3]++;
        if (s_gun_near.seen == 600u) s_gun_near.dots = 3;
        else if (s_gun_near.seen == 1400u) s_gun_near.dots = 0;
        if (++s_gun_near.seen == 3000u) {                    /* about a second of him: this outfit cannot carry it: no pose without a gun */
            pc_gun_model_can(0);
            fprintf(stderr, "[gun-draw] no plain piece among his (%u looked at): no gun with this outfit, his own pose stays\n", s_gun_n[3]);
        }
        return;
    }
    if (s_gun_piece->numv != s_gun_near.numv || nidx != s_gun_near.nidx) {
        /* the plain piece not seen for long: he wears something else: look again */
        if (++s_gun_near.seen > 4000u) { s_gun_near.plain = 0; s_gun_near.seen = 0; s_gun_near.dots = 4; }
        return;
    }
    s_gun_near.seen = 0;
    if (!depth && (unit < 0 || r[(0x1740 + 12) >> 2] != 0xA44u || r[(0x1740 + 32) >> 2] != 0xA33u)) return;
    pc_gun_look look;
    const pcr_mesh* const m = pc_gun_model_mesh(pc_skin_row_ea(ps->cur), pc_fp_gun_at(ps->cur), &look);
    if (!m) { s_gun_n[2]++; return; }
    if (!depth) pc_gun_model_draws(pc_skin_ram(ps->cur), pc_skin_ram(ps->prev), ps->prev != ps->cur ? ps->w : 1.0f, ps->move, bones, m->idx && pc_gun_model_belted(m) ? PC_GUN_AT_BELT : PC_GUN_AT_HAND);
    /* the piece's own state, but for its arrays and its picture */
    static const u16 at[5] = { 0x1680 + 12, 0x1680 + 32, 0x1A00, 0x1A04, 0x1A18 };
    u32 reg[5 + 3 * 4], was[5 + 3 * 4], n = 0;
    if (!depth) {
        u32 v2[5 + 3 * 4];
        const u32 v[5] = { look.colour, look.uv, look.picture, look.format, look.size };
        if (s_gun_near.dots < 4) {                           /* the pictures where a plain piece has its dots (no bumps, white, black, white) */
            static const u8 dot[5] = { 0, PC_GUN_DOT_FLAT, PC_GUN_DOT_WHITE, PC_GUN_DOT_BLACK, PC_GUN_DOT_WHITE };
            for (u32 k = 1; k < 5u; k++) {
                const u32 u = (u32)unit + k;
                if (gun_dot(r, u)) continue;
                reg[n] = 0x1A00 + 32 * u; v2[n++] = pc_gun_model_dot(dot[k]);
                reg[n] = 0x1A04 + 32 * u; v2[n++] = 0x00018629u;
                reg[n] = 0x1A18 + 32 * u; v2[n++] = 0x00010001u;
            }
        }
        for (u32 k = 0; k < 5u; k++) { reg[n] = at[k] + (k >= 2u ? 32u * (u32)unit : 0u); v2[n++] = v[k]; }
        for (u32 k = 0; k < n; k++) { was[k] = r[reg[k] >> 2]; pcr_reg(e, reg[k], v2[k]); }
    }
    static pcr_mesh mine; static pcr_pose pose;
    mine = *m; mine.key = s_gun_piece->key;
    pose = *ps; pose.mesh_lo = (u32)(uintptr_t)&mine; pose.mesh_hi = (u32)((u64)(uintptr_t)&mine >> 32);
    const u32 keep[4] = { s_mesh_sk.numv, s_mesh_sk.key, 0, 0 };
    const u8* const idx = g_pcr_mesh_idx; const u32 nidx0 = g_pcr_mesh_nidx; const float* const vtx = g_pcr_skin_vtx;
    const u64 uid = g_pcr_mesh_uid, guid = g_pcr_mesh_guid;
    s_mesh_sk.numv = mine.numv;
    g_pcr_skin_vtx = mine.vtx; g_pcr_pose = &pose; g_pcr_mesh_idx = mine.idx; g_pcr_mesh_nidx = mine.nidx;
    g_pcr_mesh_uid = mine.uid; g_pcr_mesh_guid = mine.guid;
    pcr_draw(e, ix_off, ix_fmt, mine.nidx);
    s_gun_n[depth]++;
    s_mesh_sk.numv = keep[0]; g_pcr_skin_vtx = vtx; g_pcr_pose = ps; g_pcr_mesh_idx = idx; g_pcr_mesh_nidx = nidx0; g_pcr_mesh_uid = uid; g_pcr_mesh_guid = guid;
    while (n--) pcr_reg(e, reg[n], was[n]);
    static u32 said;
    if (!depth && said != s_gun_near.nidx) { said = s_gun_near.nidx; fprintf(stderr, "[gun-draw] the gun follows his piece of %u vertices, %u indexes (picture in unit %d, %s, %u joints)\n", s_gun_near.numv, s_gun_near.nidx, unit, s_gun_near.dots == 4 ? "plain" : "with dots of our own", bones); }
}
