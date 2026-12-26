/* pc_gun_model.c -- (guns) the guns' packs and their meshes. Not with PS3_PC_GUNS=0.
 *
 * A gun's pack (tools/gun_pack.py, from the port's own model; nothing of the game in it) is read once at boot, by its weapon's name:
 *   PS3_PC_GUNS_PACK=<file> (Short Fuse's), else <PS3_PC_GUNS_DIR>/<name>.gunpack, else the folder "guns" beside the program, else the shipped
 *   assets/guns beside it or up to four folders above.
 * Each gun's UVs, colours and picture lie in a corner of the guest's own address space nobody uses (the end of its stack area, which no
 * thread's stack reaches), so the renderer's normal ways to a vertex array and a picture take them. Its places, normals and tangents
 * are owned-mesh rows (ps3_pcr.h pcr_mesh), bound to ONE joint each: in the hand each part has one of its own (pc_gun_parts.h), on the belt
 * all is the pelvis' (the holster: always), on his back the chest's. They
 * are made when the pose first sees his rig, and again only for a rig with other bind matrices (another outfit). */
#include "pc_gun_model.h"
#include "pc_guns.h"
#include "pc_guns_core.h"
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
#define PIC_AT(g)   (CORNER + 0x200000u * (uint32_t)(g))               /* a gun each; the last ends at 0xDFA00000 */
#define ARRAY_AT(g) (PIC_AT(g) + 0x100000u)     /* 10 bytes a vertex: colour (4 bytes), UV and side (3 half floats), as Cole's plain pieces have them */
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
} s_pack[PC_GUN_COUNT];
/* [set]: rows made from one rig's bind matrices; the draw thread may still read the last set while the next is made */
enum { SETS = 4 };
typedef struct { uint8_t ib[2][48]; float* rows[2]; pcr_mesh mesh[2]; float in[12], back[12], arm[3][3]; } gun_set;     /* in: gun space -> the mesh's, in the hand */
static gun_set s_set[PC_GUN_COUNT][SETS];
static volatile uint32_t s_newest[PC_GUN_COUNT];          /* 1 + which; 0 = none yet */
static volatile uint32_t s_lock;
static struct { volatile uint32_t ea; volatile uint32_t where; /* PC_GUN_AT_* | gun << 8 */ } s_pal[8];   /* Cole's palettes (the game has two, and a new pair a character) */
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

static inline int gun_ok(int g) { return g > 0 && g < PC_GUN_COUNT; }
static const char* pack_path(int gun, char* out, size_t n, int own)      /* own 0: not the player's own one */
{
    const char* e = getenv("PS3_PC_GUNS_PACK"); struct stat st;
    if (e && *e && gun == PC_GUN_SHORT_FUSE) { snprintf(out, n, "%s", e); return out; }
    e = getenv("PS3_PC_GUNS_DIR");
    if (e && *e) { snprintf(out, n, "%s/%s.gunpack", e, kPcgWeaponName[gun]); return out; }
#ifdef _WIN32
    char x[600]; const DWORD k = GetModuleFileNameA(NULL, x, sizeof x);
    char* c = k && k < sizeof x ? strrchr(x, '\\') : NULL;
#else
    char x[600]; const ssize_t k = readlink("/proc/self/exe", x, sizeof x - 1);
    char* c = NULL; if (k > 0) { x[k] = 0; c = strrchr(x, '/'); }
#endif
    if (c) *c = 0; else strcpy(x, ".");
    snprintf(out, n, "%s/guns/%s.gunpack", x, kPcgWeaponName[gun]);   /* a player's own */
    char up[16] = "";
    for (int i = 0; i < 5 && (stat(out, &st) || (!own && !i)); i++, strcat(up, "../")) snprintf(out, n, "%s/%sassets/guns/%s.gunpack", x, up, kPcgWeaponName[gun]);   /* the shipped one: as the weapon files are found (pc_guns.c) */
    return out;
}
static int read_pack(int gun, FILE* f)
{
    char magic[8]; float spare; pack_head* h = &s_pack[gun].h; pc_gun_grip* g = &s_pack[gun].g; pack_vertex* vs; uint8_t* idx;
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "GUNPACK6", 8) || fread(h, sizeof *h, 1, f) != 1) return 0;
    if (!h->nv || h->nv > MAX_V || !h->ni || h->ni % 3u || h->ni > 200000u || h->nfist > PC_GUN_FIST_MAX || h->nway > PC_GUN_WAY_MAX) return 0;
    if (h->size < 4u || h->size > 1024u || (h->size & (h->size - 1u)) || !h->mips || h->mips > 11u || !h->pic_bytes || h->pic_bytes > DOTS_AT - CORNER) return 0;
    if (fread(g->hand, 48, 1, f) != 1 || fread(g->belt, 48, 1, f) != 1 || fread(g->muzzle, 12, 1, f) != 1 || fread(&spare, 4, 1, f) != 1) return 0;
    float more[16];                                      /* fore, butt, eye, knob; two hands, the joint it hangs on, how A and B move */
    if (fread(g->pins.drum, 48, 1, f) != 1 || !fine(g->pins.drum, 12) || fread(more, sizeof more, 1, f) != 1 || !fine(more, 16)) return 0;
    memcpy(g->fore, more, 12); memcpy(g->butt, more + 3, 12); memcpy(g->eye, more + 6, 12); memcpy(g->knob, more + 9, 12);
    g->two = more[12] == 1.0f; g->hang = (int)more[13]; g->pins.how_a = (int)more[14]; g->pins.how_b = (int)more[15];
    if (!(more[14] >= 0.0f && more[14] < 16.0f && more[15] >= 0.0f && more[15] < 16.0f) || ((g->pins.how_a | g->pins.how_b) & ~11)) return 0;      /* (an axis there is not) */
    if (g->hang != PC_GUN_BELT && g->hang != PC_GUN_BACK) return 0;
    if (g->hang == PC_GUN_BACK) g->hang = PC_GUN_BAG;    /* (his pack has a joint of its own and goes its own way when he doubles up in a blow: with the chest's a gun hung in the air over it) */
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
    vs = s_pack[gun].v = (pack_vertex*)malloc(sizeof(pack_vertex) * h->nv);
    idx = s_pack[gun].idx = (uint8_t*)malloc(2u * (size_t)h->ni);
    uint8_t* pic = (uint8_t*)malloc(h->pic_bytes);
    int ok = vs && idx && pic && fread(vs, sizeof(pack_vertex), h->nv, f) == h->nv && fread(idx, 2, h->ni, f) == h->ni &&
             fread(pic, 1, h->pic_bytes, f) == h->pic_bytes && fine(vs[0].p, (int)(sizeof(pack_vertex) / 4u * h->nv));
    for (uint32_t i = 0; ok && i < h->ni; i++) if (((uint32_t)idx[2 * i] << 8 | idx[2 * i + 1]) >= h->nv) ok = 0;
    if (ok) {
        memcpy(vm_base + PIC_AT(gun), pic, h->pic_bytes);
        static const uint8_t dot[3][8] = { { 0xFF, 0xDF, 0x1F, 0x52, 0xAB, 0xAA, 0xAA, 0xAA }, { 0, 0, 0xFF, 0xFF, 0xFD, 0xFF, 0xFF, 0xFF }, { 0, 0, 0, 0, 0xFC, 0xFF, 0xFF, 0xFF } };
        for (int k = 0; k < 3; k++) memcpy(vm_base + DOTS_AT + 128u * (uint32_t)k, dot[k], 8);     /* no bumps, white, black: as the game's own dots */
        for (uint32_t i = 0; i < h->nv; i++) {
            const pack_vertex* v = &vs[i];
            uint8_t* o = vm_base + ARRAY_AT(gun) + 10u * i;
            memset(o, 255, 4);
            put16(o + 4, half(v->uv[0])); put16(o + 6, half(v->uv[1])); put16(o + 8, half(v->t[3]));
        }
    }
    free(pic);
    return ok;
}
static void install(int gun)
{
    char p[800];
    int ok = 0;
    for (int own = 1; own >= 0 && !ok; own--) {          /* a player's own one of an older version: then the shipped one */
        FILE* f = fopen(pack_path(gun, p, sizeof p, own), "rb");
        if (!f) { fprintf(stderr, "[gun-model] no pack at %s: no gun to see\n", p); return; }
        ok = read_pack(gun, f);
        fclose(f);
        if (!ok) fprintf(stderr, "[gun-model] %s is not a gun pack of this version: not used\n", p);
    }
    if (!ok) return;
    const uint32_t nv = s_pack[gun].h.nv;
    float* rows = (float*)malloc(64u * (size_t)nv * 2u * SETS);
    if (!rows) return;
    for (int k = 0; k < SETS; k++) for (int w = 0; w < 2; w++) s_set[gun][k].rows[w] = rows + 16u * (size_t)nv * (size_t)(2 * k + w);
    const pack_head* h = &s_pack[gun].h;
    s_pack[gun].look = (pc_gun_look){ LOCAL(ARRAY_AT(gun)) + 4u, LOCAL(ARRAY_AT(gun)), LOCAL(PIC_AT(gun)), h->size << 16 | h->size, h->mips << 16 | 0x8629u };
    __atomic_store_n(&s_pack[gun].ok, 1, __ATOMIC_RELEASE);
    fprintf(stderr, "[gun-model] %s: %u vertices, %u triangles, a picture of %u\n", p, nv, h->ni / 3u, h->size);
}
void pc_gun_model_install(void)
{
    if (!pc_guns_on() || !vm_base) return;
    for (int g = 1; g < PC_GUN_COUNT; g++) if (!s_pack[g].ok) install(g);
}
const pc_gun_grip* pc_gun_model_grip(int gun) { return gun_ok(gun) && __atomic_load_n(&s_pack[gun].ok, __ATOMIC_ACQUIRE) ? &s_pack[gun].g : NULL; }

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
    for (int i = 0; i < 12; i++) { uint32_t u; memcpy(&u, ib + 48u * (uint32_t)g->hang + 4 * i, 4); u = __builtin_bswap32(u); memcpy(&m[i], &u, 4); }
    if (!fine(m, 12)) return 0;
    then(m, g->belt, out);
    return fine(out, 12);
}
void pc_gun_model_rig(int gun, const uint8_t* ib)
{
    const pc_gun_grip* g = pc_gun_model_grip(gun);
    if (!g) return;
    const uint32_t nv = s_pack[gun].h.nv, hang = (uint32_t)g->hang; gun_set* const S = s_set[gun];
    const uint8_t *hand = ib + 48u * PC_GUN_HAND, *belt = ib + 48u * hang;
    uint32_t now = __atomic_load_n(&s_newest[gun], __ATOMIC_ACQUIRE);
    if (now && !memcmp(S[now - 1u].ib[0], hand, 48) && !memcmp(S[now - 1u].ib[1], belt, 48)) return;
    if (__atomic_exchange_n(&s_lock, 1u, __ATOMIC_ACQUIRE)) return;          /* (another pose makes them) */
    now = __atomic_load_n(&s_newest[gun], __ATOMIC_ACQUIRE);
    const uint32_t k = now % SETS;
    float bh[12], mh[12], hm[12], pelvis[12]; const float* mb = g->belt;        /* (the rest pose is the mesh's own space) */
    if (inverse(hand, bh)) then(bh, g->hand, mh); else mh[0] = NAN;
    if (fine(mh, 12) && inverse_of(mh, hm) && pc_gun_model_belt(ib, g, pelvis)) {
        static uint64_t uid = 0x47554E0000000000ull;
        memcpy(S[k].in, mh, 48); memcpy(S[k].back, hm, 48);
        static const uint8_t of[3] = { 40, 41, PC_GUN_HAND };
        for (int j = 0; j < 3; j++) { float r[12]; const int ok_ = inverse(ib + 48u * of[j], r); for (int a = 0; a < 3; a++) S[k].arm[j][a] = ok_ ? r[4 * a + 3] : NAN; }
        for (int w = 0; w < 2; w++) {                                        /* 0: in the hand, 1: on the belt */
            float* o = S[k].rows[w];
            for (uint32_t i = 0; i < nv; i++, o += 16) {
                const pack_vertex* v = &s_pack[gun].v[i];
                const int part = (int)(v->part + 0.5f), belted = w == 1 || part == PC_GUN_PART_HOLSTER || part < 0 || part >= PC_GUN_PARTS;
                const float* m = belted ? mb : mh;
                for (int r = 0; r < 3; r++) {
                    o[r] = m[4 * r] * v->p[0] + m[4 * r + 1] * v->p[1] + m[4 * r + 2] * v->p[2] + m[4 * r + 3];
                    o[4 + r] = m[4 * r] * v->n[0] + m[4 * r + 1] * v->n[1] + m[4 * r + 2] * v->n[2];
                    o[8 + r] = m[4 * r] * v->t[0] + m[4 * r + 1] * v->t[1] + m[4 * r + 2] * v->t[2];
                }
                unit3(o + 4); unit3(o + 8);
                o[3] = 1; o[7] = o[11] = 0;
                const uint32_t bone = belted ? hang : kGunJoint[part], row3[4] = { 0u, 255u, bone | bone << 16, bone | bone << 16 };
                memcpy(o + 12, row3, 16);
            }
            uid += 1;
            S[k].mesh[w] = (pcr_mesh){ PCR_MESH_MAGIC, nv, s_pack[gun].h.ni, 0u, S[k].rows[w], s_pack[gun].idx, uid, uid, 1u << 30, 0u };
        }
        memcpy(S[k].ib[0], hand, 48); memcpy(S[k].ib[1], belt, 48);
        __atomic_store_n(&s_newest[gun], k + 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&s_lock, 0u, __ATOMIC_RELEASE);
}
int pc_gun_model_rows(int gun, const float hand[12], const pc_gun_move* m, float rows[PC_GUN_PARTS][12], float at[12])
{
    const uint32_t now = gun_ok(gun) ? __atomic_load_n(&s_newest[gun], __ATOMIC_ACQUIRE) : 0u;
    if (!now) return 0;
    float in[12], mv[PC_GUN_PARTS][12], t[12], own[12];
    const gun_set* const S = &s_set[gun][now - 1u];
    then(hand, S->in, in);
    const int still = !pc_gun_moves(m);
    if (!still) pc_gun_moved(&s_pack[gun].g.pins, m, mv);
    for (int k = 0; k < PC_GUN_PARTS; k++) {
        if (k == PC_GUN_PART_HOLSTER) continue;
        if (still) { memcpy(rows[k], hand, 48); continue; }
        then(in, mv[k], t); then(t, S->back, own);
        if (!fine(own, 12)) return 0;
        memcpy(rows[k], own, 48);
    }
    if (at) { if (still) memcpy(at, in, 48); else then(in, mv[PC_GUN_PART_GUN], at); if (!fine(at, 12)) return 0; }
    return 1;
}
void pc_gun_model_shot(uint32_t ea, float* pal, uint32_t bones)
{
    const int gun = pc_gun_model_which(ea);
    if (!gun || bones <= kGunJoint[PC_GUN_PART_GUN]) return;
    pc_guns_state st; pc_gun_move m; memset(&m, 0, sizeof m);
    if (pc_guns_read(&st) && st.out && st.weapon == gun) { pc_gun_idle(gun, st.time, &m); pc_gun_shot(gun, st.shot_count, st.shot_age, &m); }
    /* the click of a trigger with nothing behind it */
    static volatile uint32_t dry; static volatile float dry_at;
    const float now = (float)fmod(st.time, 4096.0);
    if (dry != st.dry_count) { if (st.dry_count == dry + 1u) dry_at = now; dry = st.dry_count; }
    const float t = now - dry_at;
    if (st.out && t >= 0.0f && t < 0.3f && t < st.shot_age) { pc_gun_move c; memset(&c, 0, sizeof c); pc_gun_shot(gun, 1u, t, &c); m.press = c.press; if (gun == PC_GUN_SHORT_FUSE) m.hammer = c.hammer; }
    float rows[PC_GUN_PARTS][12];
    if (!pc_gun_model_rows(gun, pal + 12u * PC_GUN_HAND, &m, rows, 0)) return;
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
int pc_gun_model_which(uint32_t ea)
{
    for (uint32_t i = 0; ea && i < 8u; i++) if (__atomic_load_n(&s_pal[i].ea, __ATOMIC_ACQUIRE) == ea) { const uint32_t w = __atomic_load_n(&s_pal[i].where, __ATOMIC_ACQUIRE); return w & 255u ? (int)(w >> 8) : 0; }
    return 0;
}
int pc_gun_model_belted(const pcr_mesh* m) { for (int g = 1; g < PC_GUN_COUNT; g++) for (int k = 0; k < SETS; k++) if (m == &s_set[g][k].mesh[1]) return 1; return 0; }
static pc_gun_drawn s_drawn; static int s_drawn_new;      /* (the draw thread alone) */
void pc_gun_model_draws(const float* cur, const float* prev, float w, const float move[3], uint32_t bones, const pcr_mesh* mesh)
{
    static const uint8_t of[3] = { 40, 41, PC_GUN_HAND };
    const gun_set* S = NULL; int gun = 0;
    for (int g = 1; g < PC_GUN_COUNT && !S; g++) for (int k = 0; k < SETS; k++) if (mesh == &s_set[g][k].mesh[0]) { S = &s_set[g][k]; gun = g; break; }     /* (in his hand) */
    const uint32_t whole = kGunJoint[PC_GUN_PART_GUN], drum = kGunJoint[PC_GUN_PART_DRUM];
    if (!S || !cur || bones <= whole) return;
    if (!prev || !(w >= 0.0f && w < 1.0f)) { prev = cur; w = 1.0f; }
    float m[12], t[12]; pc_gun_drawn d; memset(&d, 0, sizeof d);
    #define DRAWN(j) for (int i = 0; i < 12; i++) m[i] = prev[12u * (j) + i] + (cur[12u * (j) + i] - prev[12u * (j) + i]) * w; for (int i = 0; i < 3; i++) m[4 * i + 3] += move[i]
    DRAWN(whole); then(m, S->in, d.at);
    if (!fine(d.at, 12)) return;
    d.gun = gun;
    DRAWN(drum); then(m, S->in, t);         /* the drum's own up against the gun's */
    { const float z = t[2] * d.at[2] + t[6] * d.at[6] + t[10] * d.at[10], y = t[2] * d.at[1] + t[6] * d.at[5] + t[10] * d.at[9]; const float a = atan2f(-y, z) * 57.29578f; d.turned = isfinite(a) ? a : 0.0f; }
    d.arm = 1;
    for (int j = 0; j < 3; j++) {
        const float* r = S->arm[j]; DRAWN(of[j]);
        for (int a = 0; a < 3; a++) d.joint[j][a] = m[4 * a] * r[0] + m[4 * a + 1] * r[1] + m[4 * a + 2] * r[2] + m[4 * a + 3];
        if (!fine(d.joint[j], 3)) d.arm = 0;
    }
    #undef DRAWN
    s_drawn = d; s_drawn_new = 1;
}
int pc_gun_model_drawn(pc_gun_drawn* o) { if (!s_drawn_new) return 0; *o = s_drawn; s_drawn_new = 0; return 1; }
uint32_t pc_gun_model_dot(int which) { return LOCAL(DOTS_AT) + 128u * (uint32_t)which; }
void pc_gun_model_posed(uint32_t ea, int gun, int where_)
{
    const uint32_t where = where_ == PC_GUN_AT_NONE || !gun_ok(gun) ? 0u : (uint32_t)where_ | (uint32_t)gun << 8;
    for (uint32_t i = 0; i < 8u; i++) if (s_pal[i].ea == ea) { __atomic_store_n(&s_pal[i].where, where, __ATOMIC_RELEASE); return; }
    const uint32_t i = __atomic_fetch_add(&s_pal_at, 1u, __ATOMIC_RELAXED) & 7u;
    __atomic_store_n(&s_pal[i].ea, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_pal[i].where, where, __ATOMIC_RELEASE);
    __atomic_store_n(&s_pal[i].ea, ea, __ATOMIC_RELEASE);
}
const pcr_mesh* pc_gun_model_mesh(uint32_t ea, int where, pc_gun_look* look)
{
    if (!ea) return NULL;
    const int his = where >> 8; where &= 255;
    for (uint32_t i = 0; i < 8u; i++) if (__atomic_load_n(&s_pal[i].ea, __ATOMIC_ACQUIRE) == ea) {
        uint32_t w = __atomic_load_n(&s_pal[i].where, __ATOMIC_ACQUIRE); const int gun = where == PC_GUN_AT_HAND && gun_ok(his) ? his : (int)(w >> 8);
        const uint32_t now = gun_ok(gun) ? __atomic_load_n(&s_newest[gun], __ATOMIC_ACQUIRE) : 0u;
        if (!now) return NULL;
        w &= 255u;
        if (where == PC_GUN_AT_HAND || (where && w != PC_GUN_AT_NONE)) w = (uint32_t)where;      /* (from his eyes the hand puts it away, and has it until then) */
        if (w != PC_GUN_AT_HAND && w != PC_GUN_AT_BELT) return NULL;
        *look = s_pack[gun].look;
        return &s_set[gun][now - 1u].mesh[w - 1u];
    }
    return NULL;
}

int pc_gun_model_can(int say)
{
    static volatile int can = 1;
    if (say >= 0) __atomic_store_n(&can, say, __ATOMIC_RELEASE);
    return __atomic_load_n(&can, __ATOMIC_ACQUIRE);
}
