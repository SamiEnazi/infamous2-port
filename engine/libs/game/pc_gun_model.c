/* pc_gun_model.c -- (guns) the gun's pack and its meshes. Not with PS3_PC_GUNS=0.
 *
 * The pack (tools/gun_pack.py, from the port's own model; nothing of the game in it) is read once at boot:
 *   PS3_PC_GUNS_PACK=<file>, else <PS3_PC_GUNS_DIR>/short_fuse.gunpack, else the folder "guns" beside the program, else the shipped
 *   assets/guns beside it or up to four folders above.
 * The gun's UVs, colours and picture lie in a corner of the guest's own address space nobody uses (the end of its stack area, which no
 * thread's stack reaches), so the renderer's normal ways to a vertex array and a picture take them. Its places, normals and tangents
 * are owned-mesh rows (ps3_pcr.h pcr_mesh), bound to ONE joint each: in the hand each part has one of its own (pc_gun_parts.h), on the belt
 * all is the pelvis' (the holster: always). They
 * are made when the pose first sees his rig, and again only for a rig with other bind matrices (another outfit). */
#include "pc_gun_model.h"
#include "pc_guns.h"
#include "../../include/ps3emu/ps3_pcr.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

extern uint8_t* vm_base;

#define CORNER     0xDF000000u              /* RSX local offset 0x1F000000: 0xC0000000 + it (cellGcmResolveLocated) */
#define LOCAL(ea)  ((ea) - 0xC0000000u)
#define PIC_AT     CORNER
#define ARRAY_AT   (CORNER + 0x100000u)     /* 10 bytes a vertex: colour (4 bytes), UV and side (3 half floats), as Cole's plain pieces have them */
#define DOTS_AT    (CORNER + 0xFF000u)     /* three pictures of one dot, 128 bytes apart */
#define MAX_V      16000u                   /* (one block of the skinning buffer) */

typedef struct { float p[3], n[3], t[4], uv[2], part; } pack_vertex;
typedef struct { uint32_t nv, ni, ngun, size, mips, pic_bytes, nfist, nway; } pack_head;

static struct {
    int ok;
    pack_head h;
    pc_gun_grip g;
    pack_vertex* v; uint8_t* idx;
    pc_gun_look look;
} s_pack;
/* [set]: rows made from one rig's bind matrices; the draw thread may still read the last set while the next is made */
enum { SETS = 4 };
static struct { uint8_t ib[2][48]; float* rows[2]; pcr_mesh mesh[2]; float in[12], back[12], arm[3][3]; } s_set[SETS];     /* in: gun space -> the mesh's, in the hand */
static volatile uint32_t s_newest;          /* 1 + which; 0 = none yet */
static volatile uint32_t s_lock;
static struct { volatile uint32_t ea; volatile uint32_t where; } s_pal[8];   /* Cole's palettes (the game has two, and a new pair a character) */
static volatile uint32_t s_pal_at;

static uint16_t half(float f)
{
    uint32_t u; memcpy(&u, &f, 4);
    const uint32_t s = u >> 16 & 0x8000u; const int e = (int)(u >> 23 & 255u) - 112;
    if (e <= 0) return (uint16_t)s;
    if (e >= 31) return (uint16_t)(s | 0x7BFFu);
    return (uint16_t)(s | (uint32_t)e << 10 | (u >> 13 & 0x3FFu));
}
static void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static int fine(const float* f, int n) { for (int i = 0; i < n; i++) if (!(fabsf(f[i]) < 1.0e5f)) return 0; return 1; }

static const char* pack_path(char* out, size_t n)
{
    const char* e = getenv("PS3_PC_GUNS_PACK"); struct stat st;
    if (e && *e) { snprintf(out, n, "%s", e); return out; }
    e = getenv("PS3_PC_GUNS_DIR");
    if (e && *e) { snprintf(out, n, "%s/short_fuse.gunpack", e); return out; }
#ifdef _WIN32
    char x[600]; const DWORD k = GetModuleFileNameA(NULL, x, sizeof x);
    char* c = k && k < sizeof x ? strrchr(x, '\\') : NULL;
#else
    char x[600]; const ssize_t k = readlink("/proc/self/exe", x, sizeof x - 1);
    char* c = NULL; if (k > 0) { x[k] = 0; c = strrchr(x, '/'); }
#endif
    if (c) *c = 0; else strcpy(x, ".");
    snprintf(out, n, "%s/guns/short_fuse.gunpack", x);   /* a player's own */
    char up[16] = "";
    for (int i = 0; i < 5 && stat(out, &st); i++, strcat(up, "../")) snprintf(out, n, "%s/%sassets/guns/short_fuse.gunpack", x, up);   /* the shipped one: as the weapon files are found (pc_guns.c) */
    return out;
}
static int read_pack(FILE* f)
{
    char magic[8]; float spare; pack_head* h = &s_pack.h; pc_gun_grip* g = &s_pack.g;
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "GUNPACK5", 8) || fread(h, sizeof *h, 1, f) != 1) return 0;
    if (!h->nv || h->nv > MAX_V || !h->ni || h->ni % 3u || h->ni > 200000u || h->nfist > PC_GUN_FIST_MAX || h->nway > PC_GUN_WAY_MAX) return 0;
    if (h->size < 4u || h->size > 1024u || (h->size & (h->size - 1u)) || !h->mips || h->mips > 11u || !h->pic_bytes || h->pic_bytes > DOTS_AT - PIC_AT) return 0;
    if (fread(g->hand, 48, 1, f) != 1 || fread(g->belt, 48, 1, f) != 1 || fread(g->muzzle, 12, 1, f) != 1 || fread(&spare, 4, 1, f) != 1) return 0;
    if (fread(&g->pins, sizeof g->pins, 1, f) != 1 || !fine(g->pins.drum, 12)) return 0;
    if (!fine(g->hand, 12) || !fine(g->belt, 12) || !fine(g->muzzle, 3)) return 0;
    g->nfist = (int)h->nfist;
    for (uint32_t i = 0; i < h->nfist; i++) {
        uint32_t j;
        if (fread(&j, 4, 1, f) != 1 || fread(g->fist_q[i], 16, 1, f) != 1 || j >= 198u || !fine(g->fist_q[i], 4)) return 0;
        const float* q = g->fist_q[i];
        const float l = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
        if (!(l > 0.9f && l < 1.1f)) return 0;
        g->fist_j[i] = (int)j;
    }
    g->nway = (int)h->nway;
    for (int i = 0; i < g->nway; i++) {
        if (fread(g->way_q[i], 16, 1, f) != 1 || fread(g->way_t[i], 12, 1, f) != 1 || !fine(g->way_q[i], 4) || !fine(g->way_t[i], 3)) return 0;
        const float* q = g->way_q[i]; const float l = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
        if (!(l > 0.9f && l < 1.1f)) return 0;
    }
    s_pack.v = (pack_vertex*)malloc(sizeof(pack_vertex) * h->nv);
    s_pack.idx = (uint8_t*)malloc(2u * (size_t)h->ni);
    uint8_t* pic = (uint8_t*)malloc(h->pic_bytes);
    int ok = s_pack.v && s_pack.idx && pic && fread(s_pack.v, sizeof(pack_vertex), h->nv, f) == h->nv && fread(s_pack.idx, 2, h->ni, f) == h->ni &&
             fread(pic, 1, h->pic_bytes, f) == h->pic_bytes && fine(s_pack.v[0].p, (int)(sizeof(pack_vertex) / 4u * h->nv));
    for (uint32_t i = 0; ok && i < h->ni; i++) if (((uint32_t)s_pack.idx[2 * i] << 8 | s_pack.idx[2 * i + 1]) >= h->nv) ok = 0;
    if (ok) {
        memcpy(vm_base + PIC_AT, pic, h->pic_bytes);
        static const uint8_t dot[3][8] = { { 0xFF, 0xDF, 0x1F, 0x52, 0xAB, 0xAA, 0xAA, 0xAA }, { 0, 0, 0xFF, 0xFF, 0xFD, 0xFF, 0xFF, 0xFF }, { 0, 0, 0, 0, 0xFC, 0xFF, 0xFF, 0xFF } };
        for (int k = 0; k < 3; k++) memcpy(vm_base + DOTS_AT + 128u * (uint32_t)k, dot[k], 8);     /* no bumps, white, black: as the game's own dots */
        for (uint32_t i = 0; i < h->nv; i++) {
            const pack_vertex* v = &s_pack.v[i];
            uint8_t* o = vm_base + ARRAY_AT + 10u * i;
            memset(o, 255, 4);
            put16(o + 4, half(v->uv[0])); put16(o + 6, half(v->uv[1])); put16(o + 8, half(v->t[3]));
        }
    }
    free(pic);
    return ok;
}
void pc_gun_model_install(void)
{
    if (!pc_guns_on() || !vm_base || s_pack.ok) return;
    char p[800];
    FILE* f = fopen(pack_path(p, sizeof p), "rb");
    if (!f) { fprintf(stderr, "[gun-model] no pack at %s: no gun to see\n", p); return; }
    const int ok = read_pack(f);
    fclose(f);
    if (!ok) { fprintf(stderr, "[gun-model] %s is not a gun pack of this version: no gun to see\n", p); return; }
    const uint32_t nv = s_pack.h.nv;
    float* rows = (float*)malloc(64u * (size_t)nv * 2u * SETS);
    if (!rows) return;
    for (int k = 0; k < SETS; k++) for (int w = 0; w < 2; w++) s_set[k].rows[w] = rows + 16u * (size_t)nv * (size_t)(2 * k + w);
    s_pack.look = (pc_gun_look){ LOCAL(ARRAY_AT) + 4u, LOCAL(ARRAY_AT), LOCAL(PIC_AT), s_pack.h.size << 16 | s_pack.h.size, s_pack.h.mips << 16 | 0x8629u };
    __atomic_store_n(&s_pack.ok, 1, __ATOMIC_RELEASE);
    fprintf(stderr, "[gun-model] %s: %u vertices, %u triangles, a picture of %u\n", p, nv, s_pack.h.ni / 3u, s_pack.h.size);
}
const pc_gun_grip* pc_gun_model_grip(void) { return __atomic_load_n(&s_pack.ok, __ATOMIC_ACQUIRE) ? &s_pack.g : NULL; }

/* ---- the rows ---------------------------------------------------------------------------------------------------------------------- */
/* a palette matrix is (the joint's place) x (its inverse bind): what is given in the joint's space goes through the bind to stand in the
 * mesh's space. The bind = the inverse of a 3x4 (rows, the last column the shift) */
static int inverse_of(const float m[12], float o[12])
{
    if (!fine(m, 12)) return 0;
    const float c0 = m[5] * m[10] - m[6] * m[9], c1 = m[6] * m[8] - m[4] * m[10], c2 = m[4] * m[9] - m[5] * m[8];
    const float d = m[0] * c0 + m[1] * c1 + m[2] * c2;
    if (!(fabsf(d) > 1.0e-6f)) return 0;
    const float k = 1.0f / d;
    o[0] = c0 * k; o[1] = (m[2] * m[9] - m[1] * m[10]) * k; o[2] = (m[1] * m[6] - m[2] * m[5]) * k;
    o[4] = c1 * k; o[5] = (m[0] * m[10] - m[2] * m[8]) * k; o[6] = (m[2] * m[4] - m[0] * m[6]) * k;
    o[8] = c2 * k; o[9] = (m[1] * m[8] - m[0] * m[9]) * k; o[10] = (m[0] * m[5] - m[1] * m[4]) * k;
    for (int r = 0; r < 3; r++) o[4 * r + 3] = -(o[4 * r] * m[3] + o[4 * r + 1] * m[7] + o[4 * r + 2] * m[11]);
    return fine(o, 12);
}
static int inverse(const uint8_t* be, float o[12])
{
    float m[12];
    for (int i = 0; i < 12; i++) { uint32_t u; memcpy(&u, be + 4 * i, 4); u = __builtin_bswap32(u); memcpy(&m[i], &u, 4); }
    return inverse_of(m, o);
}
static void then(const float a[12], const float b[12], float o[12]) { pc_gun_mul(a, b, o); }        /* o = a after b */
static void unit3(float* v) { const float l = v[0] * v[0] + v[1] * v[1] + v[2] * v[2]; if (l > 1.0e-12f) { const float k = 1.0f / sqrtf(l); v[0] *= k; v[1] *= k; v[2] *= k; } else { v[0] = 1; v[1] = v[2] = 0; } }
int pc_gun_model_belt(const uint8_t* ib, const pc_gun_grip* g, float out[12])
{
    float m[12];
    for (int i = 0; i < 12; i++) { uint32_t u; memcpy(&u, ib + 48u * PC_GUN_BELT + 4 * i, 4); u = __builtin_bswap32(u); memcpy(&m[i], &u, 4); }
    if (!fine(m, 12)) return 0;
    then(m, g->belt, out);
    return fine(out, 12);
}
void pc_gun_model_rig(const uint8_t* ib)
{
    if (!__atomic_load_n(&s_pack.ok, __ATOMIC_ACQUIRE)) return;
    const uint8_t *hand = ib + 48u * PC_GUN_HAND, *belt = ib + 48u * PC_GUN_BELT;
    uint32_t now = __atomic_load_n(&s_newest, __ATOMIC_ACQUIRE);
    if (now && !memcmp(s_set[now - 1u].ib[0], hand, 48) && !memcmp(s_set[now - 1u].ib[1], belt, 48)) return;
    if (__atomic_exchange_n(&s_lock, 1u, __ATOMIC_ACQUIRE)) return;          /* (another pose makes them) */
    now = __atomic_load_n(&s_newest, __ATOMIC_ACQUIRE);
    const uint32_t k = now % SETS;
    float bh[12], mh[12], hm[12], pelvis[12]; const float* mb = s_pack.g.belt;        /* (the rest pose is the mesh's own space) */
    if (inverse(hand, bh)) then(bh, s_pack.g.hand, mh); else mh[0] = NAN;
    if (fine(mh, 12) && inverse_of(mh, hm) && pc_gun_model_belt(ib, &s_pack.g, pelvis)) {
        static uint64_t uid = 0x47554E0000000000ull;
        memcpy(s_set[k].in, mh, 48); memcpy(s_set[k].back, hm, 48);
        static const uint8_t of[3] = { 40, 41, PC_GUN_HAND };
        for (int j = 0; j < 3; j++) { float r[12]; const int ok_ = inverse(ib + 48u * of[j], r); for (int a = 0; a < 3; a++) s_set[k].arm[j][a] = ok_ ? r[4 * a + 3] : NAN; }
        for (int w = 0; w < 2; w++) {                                        /* 0: in the hand, 1: on the belt */
            float* o = s_set[k].rows[w];
            for (uint32_t i = 0; i < s_pack.h.nv; i++, o += 16) {
                const pack_vertex* v = &s_pack.v[i];
                const int part = (int)(v->part + 0.5f), belted = w == 1 || part == PC_GUN_PART_HOLSTER || part < 0 || part >= PC_GUN_PARTS;
                const float* m = belted ? mb : mh;
                for (int r = 0; r < 3; r++) {
                    o[r] = m[4 * r] * v->p[0] + m[4 * r + 1] * v->p[1] + m[4 * r + 2] * v->p[2] + m[4 * r + 3];
                    o[4 + r] = m[4 * r] * v->n[0] + m[4 * r + 1] * v->n[1] + m[4 * r + 2] * v->n[2];
                    o[8 + r] = m[4 * r] * v->t[0] + m[4 * r + 1] * v->t[1] + m[4 * r + 2] * v->t[2];
                }
                unit3(o + 4); unit3(o + 8);
                o[3] = 1; o[7] = o[11] = 0;
                const uint32_t bone = belted ? PC_GUN_BELT : kGunJoint[part], row3[4] = { 0u, 255u, bone | bone << 16, bone | bone << 16 };
                memcpy(o + 12, row3, 16);
            }
            uid += 1;
            s_set[k].mesh[w] = (pcr_mesh){ PCR_MESH_MAGIC, s_pack.h.nv, s_pack.h.ni, 0u, s_set[k].rows[w], s_pack.idx, uid, uid, 1u << 30, 0u };
        }
        memcpy(s_set[k].ib[0], hand, 48); memcpy(s_set[k].ib[1], belt, 48);
        __atomic_store_n(&s_newest, k + 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&s_lock, 0u, __ATOMIC_RELEASE);
}
int pc_gun_model_rows(const float hand[12], const pc_gun_move* m, float rows[PC_GUN_PARTS][12], float at[12])
{
    const uint32_t now = __atomic_load_n(&s_newest, __ATOMIC_ACQUIRE);
    if (!now) return 0;
    float in[12], mv[PC_GUN_PARTS][12], t[12], own[12];
    then(hand, s_set[now - 1u].in, in);
    const int still = !pc_gun_moves(m);
    if (!still) pc_gun_moved(&s_pack.g.pins, m, mv);
    for (int k = 0; k < PC_GUN_PARTS; k++) {
        if (k == PC_GUN_PART_HOLSTER) continue;
        if (still) { memcpy(rows[k], hand, 48); continue; }
        then(in, mv[k], t); then(t, s_set[now - 1u].back, own);
        if (!fine(own, 12)) return 0;
        memcpy(rows[k], own, 48);
    }
    if (at) { if (still) memcpy(at, in, 48); else then(in, mv[PC_GUN_PART_GUN], at); if (!fine(at, 12)) return 0; }
    return 1;
}
void pc_gun_model_shot(float* pal, uint32_t bones)
{
    if (bones <= kGunJoint[PC_GUN_PART_GUN]) return;
    pc_guns_state st; pc_gun_move m; memset(&m, 0, sizeof m);
    if (pc_guns_read(&st) && st.out) pc_gun_shot(st.shot_count, st.shot_age, &m);
    /* the click of a trigger with nothing behind it */
    static volatile uint32_t dry; static volatile float dry_at;
    const float now = (float)fmod(st.time, 4096.0);
    if (dry != st.dry_count) { if (st.dry_count == dry + 1u) dry_at = now; dry = st.dry_count; }
    const float t = now - dry_at;
    if (st.out && t >= 0.0f && t < 0.3f && t < st.shot_age) { pc_gun_move c; memset(&c, 0, sizeof c); pc_gun_shot(1u, t, &c); m.hammer = c.hammer; m.press = c.press; }
    float rows[PC_GUN_PARTS][12];
    if (!pc_gun_model_rows(pal + 12u * PC_GUN_HAND, &m, rows, 0)) return;
    for (int k = 0; k < PC_GUN_PARTS; k++) if (k != PC_GUN_PART_HOLSTER) memcpy(pal + 12u * kGunJoint[k], rows[k], 48);
}
volatile uint32_t g_pc_gun_bones;
static volatile uint32_t s_times;
void pc_gun_model_his(uint32_t bones) { __atomic_store_n(&g_pc_gun_bones, bones, __ATOMIC_RELEASE); __atomic_fetch_add(&s_times, 1u, __ATOMIC_RELAXED); }
uint32_t pc_gun_model_times(void) { return __atomic_load_n(&s_times, __ATOMIC_RELAXED); }
int pc_gun_model_mine(uint32_t ea)
{
    for (uint32_t i = 0; ea && i < 8u; i++) if (__atomic_load_n(&s_pal[i].ea, __ATOMIC_ACQUIRE) == ea) return 1;
    return 0;
}
int pc_gun_model_belted(const pcr_mesh* m) { for (int k = 0; k < SETS; k++) if (m == &s_set[k].mesh[1]) return 1; return 0; }
static pc_gun_drawn s_drawn; static int s_drawn_new;      /* (the draw thread alone) */
void pc_gun_model_draws(const float* cur, const float* prev, float w, const float move[3], uint32_t bones, int where)
{
    static const uint8_t of[3] = { 40, 41, PC_GUN_HAND };
    const uint32_t now = __atomic_load_n(&s_newest, __ATOMIC_ACQUIRE), whole = kGunJoint[PC_GUN_PART_GUN], drum = kGunJoint[PC_GUN_PART_DRUM];
    if (!now || !cur || bones <= whole || where != PC_GUN_AT_HAND) return;
    if (!prev || !(w >= 0.0f && w < 1.0f)) { prev = cur; w = 1.0f; }
    float m[12], t[12]; pc_gun_drawn d; memset(&d, 0, sizeof d);
    #define DRAWN(j) for (int i = 0; i < 12; i++) m[i] = prev[12u * (j) + i] + (cur[12u * (j) + i] - prev[12u * (j) + i]) * w; for (int i = 0; i < 3; i++) m[4 * i + 3] += move[i]
    DRAWN(whole); then(m, s_set[now - 1u].in, d.at);
    if (!fine(d.at, 12)) return;
    d.gun = 1;
    DRAWN(drum); then(m, s_set[now - 1u].in, t);         /* the drum's own up against the gun's */
    { const float z = t[2] * d.at[2] + t[6] * d.at[6] + t[10] * d.at[10], y = t[2] * d.at[1] + t[6] * d.at[5] + t[10] * d.at[9]; const float a = atan2f(-y, z) * 57.29578f; d.turned = isfinite(a) ? a : 0.0f; }
    d.arm = 1;
    for (int j = 0; j < 3; j++) {
        const float* r = s_set[now - 1u].arm[j]; DRAWN(of[j]);
        for (int a = 0; a < 3; a++) d.joint[j][a] = m[4 * a] * r[0] + m[4 * a + 1] * r[1] + m[4 * a + 2] * r[2] + m[4 * a + 3];
        if (!fine(d.joint[j], 3)) d.arm = 0;
    }
    #undef DRAWN
    s_drawn = d; s_drawn_new = 1;
}
int pc_gun_model_drawn(pc_gun_drawn* o) { if (!s_drawn_new) return 0; *o = s_drawn; s_drawn_new = 0; return 1; }
uint32_t pc_gun_model_dot(int which) { return LOCAL(DOTS_AT) + 128u * (uint32_t)which; }
void pc_gun_model_posed(uint32_t ea, int where)
{
    for (uint32_t i = 0; i < 8u; i++) if (s_pal[i].ea == ea) { __atomic_store_n(&s_pal[i].where, (uint32_t)where, __ATOMIC_RELEASE); return; }
    const uint32_t i = __atomic_fetch_add(&s_pal_at, 1u, __ATOMIC_RELAXED) & 7u;
    __atomic_store_n(&s_pal[i].ea, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_pal[i].where, (uint32_t)where, __ATOMIC_RELEASE);
    __atomic_store_n(&s_pal[i].ea, ea, __ATOMIC_RELEASE);
}
const pcr_mesh* pc_gun_model_mesh(uint32_t ea, int where, pc_gun_look* look)
{
    const uint32_t now = __atomic_load_n(&s_newest, __ATOMIC_ACQUIRE);
    if (!now || !ea) return NULL;
    for (uint32_t i = 0; i < 8u; i++) if (__atomic_load_n(&s_pal[i].ea, __ATOMIC_ACQUIRE) == ea) {
        uint32_t w = __atomic_load_n(&s_pal[i].where, __ATOMIC_ACQUIRE);
        if (where == PC_GUN_AT_HAND || (where && w != PC_GUN_AT_NONE)) w = (uint32_t)where;      /* (from his eyes the hand puts it away, and has it until then) */
        if (w != PC_GUN_AT_HAND && w != PC_GUN_AT_BELT) return NULL;
        *look = s_pack.look;
        return &s_set[now - 1u].mesh[w - 1u];
    }
    return NULL;
}

int pc_gun_model_can(int say)
{
    static volatile int can = 1;
    if (say >= 0) __atomic_store_n(&can, say, __ATOMIC_RELEASE);
    return __atomic_load_n(&can, __ATOMIC_ACQUIRE);
}
