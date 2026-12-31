/* rsx_hits_fx.inc -- (pc_hits.h) chips and dust off a wall, drops and rings on water, where Cole's bolts hit. Part of rsx_guns_fx.inc, whose pass draws
 * them (kinds 10 .. 12). Their colour is the wall's own: a few points round the place are copied out of the lit picture when the bolt sets off (it
 * is not there yet: no flash on it), into a cell of a small picture that the shader reads. Their time is the effects' clock: a pause holds them. */
#include "../game/pc_hits.h"
enum { HX_CHIP = 10, HX_DUST = 11, HX_RIPPLE = 12, HX_DROP = 13, HX_CRATER = 14, HX_SPARK = 15, HX_ZAPS = 16, HX_SPOTS = 48, HX_CRATERS = 32, HX_RIPPLES = 24, HX_PICTURE = 16, HX_N = 1400, HX_CELLS = 15, HX_RING = 15 };                      /* cell 15: the wall at the reticle, as it was before the gun lit it */
/* What a thing is made of. The game knows it (it has a list of eleven materials) but nothing we found says it of a place that was hit; so it is told by what was hit (a car and a
 * fence are of metal, there are classes for plants and for ice) and by the colour it has on the picture, with the colour of the light taken out: a guess, a good one for wood, bricks, earth and plants, and stone for all the rest */
enum { MT_STONE, MT_BRICK, MT_WOOD, MT_METAL, MT_EARTH, MT_PLANT, MT_ICE, MT_GLASS, MT_COUNT };
static const char* const k_mt_name[MT_COUNT] = { "stone", "brick", "wood", "metal", "earth", "plant", "ice", "glass" };
static const struct {
    float chips, size, quick;                   /* how many (x the hit's size), how large (cm x), how fast */
    float sx[2], sy, sz;                        /* a piece's length (from, to), width and thickness against its size */
    float drag, fall, back;                     /* 1/s; cm/s2; how much of its speed a bounce leaves */
    float dust, dust_size, sparks;              /* how many (x the hit's size) */
    float tint[3], dust_tint[3]; int crater;    /* against the wall's own colour */
} k_mt[MT_COUNT] = {
    [MT_STONE] = { 46, 1.00f, 1.00f, { 1.0f, 1.0f }, 1.00f, 1.00f, 0.0f, 980, 0.32f, 3.0f, 1.0f, 10, { 1.00f, 1.00f, 1.00f }, { 1.00f, 1.00f, 1.00f }, 1 },
    [MT_BRICK] = { 54, 1.05f, 0.95f, { 1.1f, 1.6f }, 0.85f, 0.70f, 0.0f, 980, 0.28f, 5.0f, 1.2f,  7, { 1.12f, 0.88f, 0.78f }, { 1.12f, 0.90f, 0.80f }, 1 },
    [MT_WOOD]  = { 50, 0.62f, 1.15f, { 3.0f, 8.5f }, 0.55f, 0.32f, 0.5f, 900, 0.38f, 1.5f, 0.7f,  8, { 1.35f, 1.12f, 0.80f }, { 1.20f, 1.02f, 0.78f }, 0 },
    [MT_METAL] = { 12, 0.55f, 1.25f, { 1.0f, 2.0f }, 0.80f, 0.14f, 0.2f, 980, 0.45f, 0.5f, 0.6f, 60, { 1.15f, 1.15f, 1.20f }, { 0.90f, 0.90f, 0.95f }, 0 },
    [MT_EARTH] = { 60, 0.95f, 0.85f, { 1.0f, 1.3f }, 0.95f, 0.90f, 0.0f, 980, 0.10f, 5.0f, 1.3f,  5, { 0.80f, 0.66f, 0.52f }, { 0.92f, 0.78f, 0.62f }, 0 },
    [MT_PLANT] = { 34, 0.85f, 0.75f, { 1.6f, 2.6f }, 0.95f, 0.07f, 3.2f, 420, 0.05f, 0.4f, 0.6f,  5, { 0.95f, 1.15f, 0.80f }, { 0.90f, 1.00f, 0.80f }, 0 },
    [MT_ICE]   = { 48, 0.95f, 1.05f, { 1.1f, 2.4f }, 0.75f, 0.45f, 0.0f, 980, 0.36f, 3.5f, 1.0f,  6, { 1.25f, 1.45f, 1.65f }, { 1.45f, 1.60f, 1.75f }, 0 },
    [MT_GLASS] = { 64, 0.70f, 1.10f, { 1.0f, 2.2f }, 0.80f, 0.06f, 0.1f, 980, 0.24f, 0.3f, 0.6f, 16, { 1.35f, 1.55f, 1.65f }, { 1.10f, 1.15f, 1.20f }, 0 } };
typedef struct { float p[3], v[3], ax[3], ang, turn, size, life, shade, sh[6]; const pc_hit* h; int32_t born; uint8_t kind, cell, wet, rest, mt; float sx; } hx_piece;
static struct {
    hx_piece q[HX_N]; int n;
    pc_hit wait[PC_HITS]; int32_t due[PC_HITS]; uint8_t cell[PC_HITS]; int nw;
    uint32_t got, rnd, cells, made; int32_t now; float grab[HX_CELLS + 1][2]; u32 want, want_pic;       /* want: cells to copy in this picture */
    int has[HX_CELLS + 1];
    const u32* look; int8_t mt[HX_CELLS + 1]; int32_t asked[HX_CELLS + 1]; float hue[HX_CELLS + 1][3]; uint8_t late[HX_CELLS + 1];           /* the cells as the CPU sees them; what each is of: -1 = nobody knows, -2 = it is on its way */
    struct { float at[3], n[3]; int cls, busy; } of[HX_CELLS]; float raw[HX_CELLS + 1][3];                                   /* the place each cell is of */
    struct { float at[3], n[3], hue[3]; int32_t hit; int cls; int8_t mt, calm; } spot[HX_SPOTS]; u32 n_spot; int32_t shot;      /* places whose colour was seen in peace; when something was hit last */
    struct { float at[3], n[3], big; int32_t born; uint32_t seed; int mt, wet; } zap[HX_ZAPS]; int n_zap;          /* current over what a bolt hit */
    struct { float at[3], big, seed; int32_t born; } rip[HX_RIPPLES]; int n_rip;                /* rings on water */
    struct { float at[3], n[3], r, seed; int32_t born; } cra[HX_CRATERS]; int n_cra;       /* craters in stone: only drawn, the wall is whole */
    pc_hit kept[64]; u32 n_kept; int32_t ring_at; u32 ring_shots; int8_t ring_mt;     /* ring_mt: what the wall at the reticle was of when it was last looked at */
} s_hx;
static float hx_r(void) { s_hx.rnd = s_hx.rnd * 1664525u + 1013904223u; return (float)(s_hx.rnd >> 8) * (1.0f / 16777216.0f); }
static float hx_s(void) { return hx_r() * 2.0f - 1.0f; }
/* the floor under a piece: the nearest of the six places that is not above it already (a bag, a kerb beside it) */
static float hx_floor(const hx_piece* q)
{
    float best = 1.0e18f, z = q->h->floor, low = 1.0e18f; int got = 0;
    for (int i = 0; i < 6; i++) {
        const float* s = q->h->spot[i]; const float dx = s[0] - q->p[0], dy = s[1] - q->p[1], d = dx * dx + dy * dy;
        if (s[2] < low) low = s[2];
        if (s[2] <= q->p[2] + 14.0f && d < best) { best = d; z = s[2]; got = 1; }
    }
    return got ? z : low;
}
/* a point of the world -> where it is on the picture (0 .. 1, y down) */
static int hx_seen(const pc_gfx_view* c, const float at[3], float o[2])
{
    float x = 0, y = 0, z = 0; for (int k = 0; k < 3; k++) { const float d = at[k] - c->eye[k]; x += d * c->right[k]; y += d * c->up[k]; z += d * c->ahead[k]; }
    if (!(z > 20.0f)) return 0;
    x /= z * c->tan[0]; y /= z * c->tan[1]; o[0] = x * 0.5f + 0.5f; o[1] = 0.5f - y * 0.5f;
    return fabsf(x) < 0.97f && fabsf(y) < 0.97f;
}
static hx_piece* hx_new(const pc_hit* h, int kind, int cell)
{
    if (s_hx.n >= HX_N) return NULL;
    hx_piece* q = &s_hx.q[s_hx.n++];
    memset(q, 0, sizeof *q);
    q->kind = (uint8_t)kind; q->cell = (uint8_t)cell; q->born = s_hx.now; q->h = h; q->wet = (uint8_t)h->wet;
    for (int k = 0; k < 3; k++) { q->p[k] = h->at[k] + h->n[k] * 2.0f + hx_s() * 5.0f * h->big; q->ax[k] = hx_s(); }
    const float l = sqrtf(q->ax[0] * q->ax[0] + q->ax[1] * q->ax[1] + q->ax[2] * q->ax[2]) + 1e-3f; for (int k = 0; k < 3; k++) q->ax[k] /= l;
    return q;
}
/* (g_pc_gfx_wet) did a bolt just meet water there? */
static int hx_wet(const float at[3])
{
    const uint32_t have = __atomic_load_n(&g_pc_hit_n, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < PC_HITS / 2u && i < have; i++) {
        const pc_hit* h = &g_pc_hit[(have - 1u - i) % PC_HITS]; const float x = h->at[0] - at[0], y = h->at[1] - at[1], z = h->at[2] - at[2];
        if (h->kind == PC_HIT_WATER && x * x + y * y + z * z < 60.0f * 60.0f) return 1;
    }
    return 0;
}
#define HX_LIFE 5.5f                /* s a ring goes on */
static float hx_reach(float t, float b) { return 60.0f + 190.0f * t + 60.0f * b; }
#define HX_CRATER_LIFE 30.0f        /* s a crater stays; it fades over the last 5 */
static void hx_crater(const pc_hit* h)
{
    const float R = h->big >= 1.4f ? 31.0f * h->big : 11.0f * h->big;          /* a blast's; a bolt's is a small one */
    for (int i = 0; i < s_hx.n_cra; i++) {                                     /* the same place again: it gets wider, not one more */
        float d = 0; for (int k = 0; k < 3; k++) d += (s_hx.cra[i].at[k] - h->at[k]) * (s_hx.cra[i].at[k] - h->at[k]);
        if (d > 0.36f * s_hx.cra[i].r * s_hx.cra[i].r) continue;
        s_hx.cra[i].r = R > s_hx.cra[i].r ? R : s_hx.cra[i].r * 1.06f < 95.0f && s_hx.cra[i].r < 2.0f * R ? s_hx.cra[i].r * 1.06f : s_hx.cra[i].r;
        s_hx.cra[i].born = s_hx.now; return;
    }
    if (s_hx.n_cra == HX_CRATERS) memmove(&s_hx.cra[0], &s_hx.cra[1], sizeof s_hx.cra[0] * (size_t)--s_hx.n_cra);
    memcpy(s_hx.cra[s_hx.n_cra].at, h->at, 12); memcpy(s_hx.cra[s_hx.n_cra].n, h->n, 12);
    s_hx.cra[s_hx.n_cra].r = R; s_hx.cra[s_hx.n_cra].seed = 1.0f + hx_r() * 50.0f; s_hx.cra[s_hx.n_cra++].born = s_hx.now;
}
/* the cell's copy is asked for: a mark in it, which the GPU's own points take away */
static u32 hx_look_at(int cell, int x, int y) { return ((u32)(cell >> 2) * 16u + (u32)y) * RSX_BE_GFX_LOOK_W + (u32)(cell & 3) * 16u + (u32)x; }
static void hx_ask(int cell)
{
    s_hx.asked[cell] = s_hx.now;
    if (s_hx.look) for (int k = 0; k < 4; k++) ((volatile u32*)s_hx.look)[hx_look_at(cell, 5 + 6 * (k & 1), 5 + 6 * (k >> 1))] = RSX_BE_GFX_LOOK_NONE;
    s_hx.mt[cell] = -2;
}
/* the mean colour of a cell's middle (8 x 8 of its points); of the whole picture (cell 16): of what is lit, for that is what shows the light's own colour */
static void hx_mean(int cell, float o[3])
{
    const int all = cell == 16; float sum = 1.0e-6f; o[0] = o[1] = o[2] = 0;
    for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
        const u32 c = ((const volatile u32*)s_hx.look)[all ? hx_look_at(16, 2 * x, 2 * y) : hx_look_at(cell, 4 + x, 4 + y)];
        const float r = (float)(c & 255u) / 255.0f, g_ = (float)(c >> 8 & 255u) / 255.0f, b = (float)(c >> 16 & 255u) / 255.0f, l = 0.3f * r + 0.6f * g_ + 0.1f * b, w = all ? l * l + 1.0e-4f : 1.0f;
        o[0] += w * r; o[1] += w * g_; o[2] += w * b; sum += w;
    }
    for (int k = 0; k < 3; k++) o[k] /= sum;
}
/* the colour (0 .. 1) without the light's -> what it is; -1 = too dark to tell */
static int hx_colour(const float wall[3], const float all[3], float o[3])
{
    const float l = 0.3f * all[0] + 0.6f * all[1] + 0.1f * all[2]; float top = 0, low = 1.0e9f;
    for (int k = 0; k < 3; k++) { const float w = l > 0.01f ? 0.4f + 0.6f * all[k] / l : 1.0f; o[k] = wall[k] / (w > 0.3f ? w : 0.3f); if (o[k] > top) top = o[k]; if (o[k] < low) low = o[k]; }
    if (!(top > 0.015f)) return -1;
    const float sat = (top - low) / top, d = top - low;
    if (sat < 0.20f) return MT_STONE;
    if (o[1] >= o[0] * 1.04f && o[1] > o[2] * 1.18f) return MT_PLANT;
    if (o[0] < o[1] || o[1] < o[2] * 0.97f) return MT_STONE;                   /* blue, violet: paint */
    const float hue = 60.0f * (o[1] - o[2]) / d;                               /* 0 red .. 60 yellow */
    if (hue < 15.0f) return sat > 0.28f ? MT_BRICK : MT_STONE;
    if (hue > 48.0f || (top > 0.62f && sat < 0.38f)) return MT_STONE;          /* light, a little yellow: plaster */
    return MT_WOOD;
}
/* red-brown: brick or its paint, where a house's front has it */
static int hx_ruddy(const float q[3])
{
    const float low = q[2] < q[1] ? q[2] : q[1];
    return q[0] > low && q[0] >= q[1] && q[0] - low > 0.28f * q[0] && 60.0f * (q[1] - q[2]) < 24.0f * (q[0] - low);
}
/* A bolt's own light is on the wall it comes to, and the dust of the one before hangs there: one and the same place would be stone now
 * and wood then. So a place that is hit again within three seconds stays what it was, and what is seen in such light (blue, or much
 * brighter than the wall beside it, within two seconds of a shot) is what the nearest place of the same wall is that was seen in peace.
 * That light only ever adds: a darker look at a place is a better one, and takes the older one's place. */
static void hx_settle(int c)
{
    if (c >= (int)HX_CELLS) return;
    const float *at = s_hx.of[c].at, *n = s_hx.of[c].n; float hue[3]; memcpy(hue, s_hx.hue[c], 12); memcpy(s_hx.raw[c], hue, 12); const int32_t now = s_hx.now;
    const int seen = s_hx.mt[c] >= 0, busy = s_hx.of[c].busy, wall = s_hx.of[c].cls == 6 && fabsf(n[2]) < 0.5f;      /* a house's front is one thing; the ground is not, nor are two boxes side by side */
    const u32 have = s_hx.n_spot < HX_SPOTS ? s_hx.n_spot : HX_SPOTS; int same = -1, best = -1; float ds = 120.0f * 120.0f, db = wall ? 2500.0f * 2500.0f : 200.0f * 200.0f;
    for (u32 i = 0; i < have; i++) {
        const float d[3] = { at[0] - s_hx.spot[i].at[0], at[1] - s_hx.spot[i].at[1], at[2] - s_hx.spot[i].at[2] }, *m = s_hx.spot[i].n;
        const float dd = d[0] * d[0] + d[1] * d[1] + d[2] * d[2], off = d[0] * m[0] + d[1] * m[1] + d[2] * m[2];
        if (s_hx.spot[i].cls != s_hx.of[c].cls || n[0] * m[0] + n[1] * m[1] + n[2] * m[2] < 0.95f || off > 10.0f || off < -10.0f) continue;      /* (a window's frame stands 20 cm out, and is stone) */
        if (dd < ds && now - s_hx.spot[i].hit < 4320) { ds = dd; same = (int)i; }
        const int little = s_hx.spot[i].mt != MT_STONE && s_hx.spot[i].mt != MT_BRICK && !hx_ruddy(s_hx.spot[i].hue);      /* a door, a post, a creeper: not the whole front */
        if (dd < db && s_hx.spot[i].calm && fabsf(d[2]) < 400.0f && (!little || dd < 200.0f * 200.0f)) {      /* (a front may have another foot) */ db = dd; best = (int)i; }
    }
    if (seen && best >= 0 && (hue[0] < s_hx.spot[best].hue[0] * 0.75f || hue[1] < s_hx.spot[best].hue[1] * 0.75f)) best = -1;      /* darker than that: not the same with light on it */
    const int warm = hue[0] > hue[2] * 1.35f;                                   /* no blue light makes this */
    int more = best >= 0;                                                       /* the wall beside it, and light on top: at least as much of each colour, and of blue the most */
    if (more) { const float *b = s_hx.spot[best].hue, dr = hue[0] - b[0], dg = hue[1] - b[1], db_ = hue[2] - b[2]; more = hue[2] > b[2] * 1.5f || (hue[2] > b[2] * 1.2f && dr > -0.05f * b[0] && dg > -0.05f * b[1] && db_ >= dr); }
    const int lit = busy && !warm && (hue[2] > hue[0] * 1.06f || more), calm = seen && !lit && (!busy || warm || best >= 0);
    int use = same;
    if (same >= 0) {
        s_hx.spot[same].hit = now;
        if (!s_hx.spot[same].calm) {                                            /* it was seen in bad light: a better look, or a better neighbour */
            if (calm || (seen && hue[2] < s_hx.spot[same].hue[2] * 0.8f)) { memcpy(s_hx.spot[same].hue, hue, 12); s_hx.spot[same].mt = s_hx.mt[c]; s_hx.spot[same].calm = (int8_t)calm; }
            else if (best >= 0) use = best;
        }
    } else {
        if (!seen || lit) use = best;
        if (use >= 0) { s_hx.mt[c] = s_hx.spot[use].mt; memcpy(hue, s_hx.spot[use].hue, 12); memcpy(s_hx.hue[c], hue, 12); }
        if (seen || use >= 0) {                                                 /* a borrowed answer is kept for this place as well */
            const u32 i = s_hx.n_spot++ % HX_SPOTS;
            memcpy(s_hx.spot[i].at, at, 12); memcpy(s_hx.spot[i].n, n, 12); memcpy(s_hx.spot[i].hue, hue, 12); s_hx.spot[i].cls = s_hx.of[c].cls; s_hx.spot[i].mt = s_hx.mt[c]; s_hx.spot[i].hit = now; s_hx.spot[i].calm = (int8_t)(use < 0 && calm);
        }
        return;
    }
    if (use >= 0) { s_hx.mt[c] = s_hx.spot[use].mt; memcpy(s_hx.hue[c], s_hx.spot[use].hue, 12); }
}
/* what has arrived */
static void hx_look(void)
{
    for (int c = 0; c <= HX_CELLS; c++) {
        if (s_hx.mt[c] != -2) continue;
        int there = 1; for (int k = 0; k < 4; k++) if (((const volatile u32*)s_hx.look)[hx_look_at(c, 5 + 6 * (k & 1), 5 + 6 * (k >> 1))] == RSX_BE_GFX_LOOK_NONE) there = 0;
        if (!there) { if (s_hx.now - s_hx.asked[c] > 720 || s_hx.now < s_hx.asked[c]) { s_hx.mt[c] = -1; s_hx.late[c] = 1; hx_settle(c); } continue; }
        s_hx.late[c] = 0;
        float w[3], a[3]; hx_mean(c, w); hx_mean(16, a);
        s_hx.mt[c] = (int8_t)hx_colour(w, a, s_hx.hue[c]);
        hx_settle(c);
    }
}
static int hx_made_of(const pc_hit* h, int cell)
{
    const int c = h->cls, thing = h->kind == PC_HIT_THING; int m = s_hx.has[cell] ? s_hx.mt[cell] : -1; if (m == -2 && cell == HX_RING) m = s_hx.ring_mt;
    switch (c) {                                                               /* the game's own classes (docs/GAME_MAP.md) */
    case 13: case 62: case 67: case 68: case 69: case 72: case 77: case 78: case 79: case 164: case 165: case 166: case 168: case 169: case 327: return MT_METAL;       /* turrets, platforms, cars, a helicopter, fences, guns, traffic lights, trains, power boxes */
    case 64: case 65: case 81: return MT_ICE;
    case 66: return MT_PLANT;
    case 167: case 171: return MT_GLASS;                                       /* a television, a lamp */
    }
    if (m < 0) return thing ? c == 61 || c == 76 ? MT_WOOD : MT_METAL : MT_STONE;
    if (thing && (m == MT_STONE || m == MT_BRICK)) return MT_METAL;            /* grey, or painted: bins, lamps, signs */
    if (!thing) {                                                              /* the city itself; by pictures of places that were hit */
        const float *q = s_hx.hue[cell], top = q[0] > q[1] ? q[0] : q[1], low = q[2] < q[1] ? q[2] : q[1], sat = top > 0.0f ? (top - low) / top : 0.0f, hue = q[0] > low ? 60.0f * (q[1] - q[2]) / (q[0] - low) : 0.0f;
        if (h->n[2] > 0.70f) return m == MT_WOOD || (m == MT_STONE && q[0] >= q[1] && q[1] >= q[2] && sat > 0.12f && hue > 15.0f) ? MT_EARTH : m;      /* brown, and one walks on it; pavement is grey or blue */
        if (m == MT_WOOD && hx_ruddy(q) && fabsf(h->n[2]) < 0.5f) return MT_BRICK;                                                   /* red-brown and upright: a house's front */
    }
    return m;
}
/* sparks: glowing drops of what the current melted. hot: they are yellow and long-lived, as off metal; else short and in the current's own colour */
static void hx_sparks(const pc_hit* h, int cell, int n, int mt)
{
    hx_piece* q;
    for (int i = 0; i < n && (q = hx_new(h, HX_SPARK, cell)); i++) {
        const float r = hx_r(), s = 160.0f + 620.0f * r * r;
        for (int k = 0; k < 3; k++) { q->p[k] = h->at[k] + h->n[k] * 1.5f + hx_s() * 1.5f; q->v[k] = (h->n[k] * (0.25f + 0.75f * hx_r()) + hx_s() * 0.75f) * s; }
        q->v[2] += 120.0f * hx_r(); q->mt = (uint8_t)mt; q->life = (mt == MT_METAL ? 0.35f + 0.95f * hx_r() : 0.18f + 0.50f * hx_r()); q->size = 0.32f + 0.42f * hx_r(); q->shade = 0.7f + 0.6f * hx_r(); q->turn = hx_r();
    }
}
static void hx_shock(const pc_hit* h, int mt)
{
    for (int i = 0; i < s_hx.n_zap; i++) {                                      /* the same place again: it goes on */
        float d = 0; for (int k = 0; k < 3; k++) d += (s_hx.zap[i].at[k] - h->at[k]) * (s_hx.zap[i].at[k] - h->at[k]);
        if (d < 25.0f * 25.0f) { s_hx.zap[i].born = s_hx.now; return; }
    }
    if (s_hx.n_zap == HX_ZAPS) memmove(&s_hx.zap[0], &s_hx.zap[1], sizeof s_hx.zap[0] * (size_t)--s_hx.n_zap);
    const int i = s_hx.n_zap++;
    memcpy(s_hx.zap[i].at, h->at, 12); memcpy(s_hx.zap[i].n, h->n, 12); s_hx.zap[i].big = h->big; s_hx.zap[i].born = s_hx.now; s_hx.zap[i].seed = h->id * 2654435761u; s_hx.zap[i].mt = mt; s_hx.zap[i].wet = h->kind == PC_HIT_WATER;
}
static float hx_shock_life(int i) { return s_hx.zap[i].wet ? 0.9f : s_hx.zap[i].mt == MT_METAL ? 1.0f : 0.5f; }
static void hx_burst(const pc_hit* h, int cell)
{
    const float b = h->big; hx_piece* q;
    const int mt = h->kind == PC_HIT_WATER ? MT_STONE : hx_made_of(h, cell);
    if (h->shock) hx_shock(h, mt);
    {   static int say = -1; if (say < 0) { const char* e = getenv("PS3_PC_FX_HIT_LOG"); say = e && *e == '1'; }
        if (say && h->kind != PC_HIT_WATER) fprintf(stderr, "[hits] %u: of %s (cell %d: %s; colour %.2f %.2f %.2f; seen %.2f %.2f %.2f)\n", h->id - 1u, k_mt_name[mt], cell, !s_hx.has[cell] ? "not on the picture" : s_hx.mt[cell] == -1 && s_hx.late[cell] ? "its colour never came" : s_hx.mt[cell] < 0 ? "too dark, or too late" : k_mt_name[s_hx.mt[cell]], s_hx.hue[cell][0], s_hx.hue[cell][1], s_hx.hue[cell][2], s_hx.raw[cell][0], s_hx.raw[cell][1], s_hx.raw[cell][2]); }
    float back[3], l = 0; for (int k = 0; k < 3; k++) { back[k] = h->from[k] - h->at[k]; l += back[k] * back[k]; }
    l = sqrtf(l) + 1.0f; for (int k = 0; k < 3; k++) back[k] /= l;
    if (h->kind == PC_HIT_WATER) {
        for (int i = 0, n = (int)(70.0f * b); i < n && (q = hx_new(h, HX_DROP, cell)); i++) {       /* a crown and a jet in its middle */
            const float a = hx_r() * 6.2831853f, jet = i % 4 == 0, out = jet ? 40.0f * hx_r() : 90.0f + 170.0f * hx_r();
            q->v[0] = cosf(a) * out; q->v[1] = sinf(a) * out; q->v[2] = (jet ? 330.0f + 330.0f * hx_r() : 170.0f + 260.0f * hx_r()) * sqrtf(b);
            q->size = 1.8f + 4.2f * hx_r() * hx_r(); q->life = 2.5f; q->shade = 0.9f + 0.3f * hx_r();
        }
        /* a place that is hit again and again is one ring that goes on */
        for (int i = 0; i < s_hx.n_rip; i++) { const float x = s_hx.rip[i].at[0] - h->at[0], y = s_hx.rip[i].at[1] - h->at[1]; if (s_hx.now - s_hx.rip[i].born < 400 && x * x + y * y < 60.0f * 60.0f) return; }
        if (s_hx.n_rip == HX_RIPPLES) memmove(&s_hx.rip[0], &s_hx.rip[1], sizeof s_hx.rip[0] * (size_t)--s_hx.n_rip);
        memcpy(s_hx.rip[s_hx.n_rip].at, h->at, 12); s_hx.rip[s_hx.n_rip].big = b; s_hx.rip[s_hx.n_rip].seed = hx_r() * 50.0f; s_hx.rip[s_hx.n_rip++].born = s_hx.now;
        return;
    }
    const int world = h->kind == PC_HIT_STONE; const float few = world ? 1.0f : 0.7f;
    if (world && k_mt[mt].crater) hx_crater(h);
    hx_sparks(h, cell, (int)(k_mt[mt].sparks * b * (h->shock ? 1.0f : 0.6f)), mt);
    for (int i = 0, n = (int)(k_mt[mt].chips * few * b); i < n && (q = hx_new(h, HX_CHIP, cell)); i++) {
        const float s = (110.0f + 330.0f * hx_r()) * (0.7f + 0.3f * b) * k_mt[mt].quick;
        for (int k = 0; k < 3; k++) q->v[k] = (h->n[k] * (0.55f + 0.6f * hx_r()) + back[k] * 0.25f + hx_s() * 0.65f) * s;
        q->v[2] += 70.0f * hx_r();
        const float r = hx_r(); q->size = (1.3f + 5.2f * r * r * r) * k_mt[mt].size * (world ? 1.0f : 0.8f) * (0.8f + 0.25f * b); q->mt = (uint8_t)mt; q->sx = k_mt[mt].sx[0] + (k_mt[mt].sx[1] - k_mt[mt].sx[0]) * hx_r();
        q->life = 2.2f + 2.0f * hx_r(); q->ang = hx_r() * 6.28f; q->turn = hx_s() * 22.0f; q->shade = 0.8f + 0.5f * hx_r();
        for (int k = 0; k < 6; k++) q->sh[k] = 0.5f + 0.7f * hx_r();
    }
    for (int i = 0, n = (int)(k_mt[mt].dust * few * (0.5f + 0.5f * b) + 0.5f); i < n && (q = hx_new(h, HX_DUST, cell)); i++) {
        for (int k = 0; k < 3; k++) q->v[k] = h->n[k] * (30.0f + 100.0f * hx_r()) + hx_s() * 38.0f;
        q->mt = (uint8_t)mt; q->size = (9.0f + 9.0f * hx_r()) * b * k_mt[mt].dust_size; q->life = 0.7f + 0.8f * hx_r(); q->shade = 1.15f; q->ang = hx_r() * 60.0f;
    }
}
/* the clock goes on: 1 = there is something to draw or to copy */
static int hx_step(const pc_gfx_view* c)
{
    const uint32_t have = __atomic_load_n(&g_pc_hit_n, __ATOMIC_ACQUIRE);
    const int32_t now = pc_fx_now(); const int32_t dt = now - s_hx.now;
    if (!pc_fx_impact_on()) { s_hx.got = have; s_hx.n = s_hx.nw = s_hx.n_rip = s_hx.n_cra = s_hx.n_zap = 0; s_hx.want = 0; s_hx.now = now; g_pc_gfx_wet = NULL; return 0; }
    /* (this comes twice in a picture where the game clears its depth twice: what was asked for and not copied yet still is) */
    s_hx.want &= (1u << HX_PICTURE) - 1u; for (int c_ = 0; c_ <= HX_CELLS; c_++) if (now < s_hx.asked[c_] || now - s_hx.asked[c_] > 72) s_hx.want &= ~(1u << c_);
    s_hx.now = now; g_pc_gfx_wet = hx_wet;
    if (dt < 0 || dt > 2880) s_hx.n_spot = 0;
    if (dt < 0 || dt > 2880) s_hx.n = s_hx.nw = s_hx.n_rip = s_hx.n_cra = s_hx.n_zap = 0;                                /* another world, a load */
    if (have - s_hx.got > PC_HITS / 2u) s_hx.got = have - PC_HITS / 2u;
    for (; s_hx.got != have && s_hx.nw < (int)PC_HITS; s_hx.got++) {
        const pc_hit* h = &g_pc_hit[s_hx.got % PC_HITS]; const int i = s_hx.nw++; const u32 cell = s_hx.cells++ % HX_CELLS;
        s_hx.wait[i] = *h; s_hx.due[i] = now + (int32_t)(h->delay * 1440.0f); s_hx.cell[i] = (uint8_t)cell; s_hx.rnd ^= h->id * 2654435761u;
        if (h->lit) { s_hx.has[cell] = 0; if (s_hx.has[HX_RING] && now - s_hx.ring_at < 4320) s_hx.cell[i] = HX_RING; }
        else if ((s_hx.has[cell] = hx_seen(c, h->at, s_hx.grab[cell])) != 0) { s_hx.want |= 1u << cell; hx_ask((int)cell); memcpy(s_hx.of[cell].at, h->at, 12); memcpy(s_hx.of[cell].n, h->n, 12); s_hx.of[cell].cls = h->cls; s_hx.of[cell].busy = now >= s_hx.shot && now - s_hx.shot < 2880; }
        s_hx.shot = now;
    }
    {   /* while he aims a gun and has not fired for a moment: what the reticle is on, eight times a second */
        pc_guns_state g_; static int32_t fired, last;
        if (pc_guns_on() && pc_guns_read(&g_) && g_.out && g_.aiming && g_.reticle_hit) {
            if (g_.shot_count != s_hx.ring_shots) { s_hx.ring_shots = g_.shot_count; fired = now; }
            if ((now - fired > 500 || now < fired || !s_hx.has[HX_RING]) && (now - last >= 180 || now < last) && hx_seen(c, g_.reticle, s_hx.grab[HX_RING])) { last = s_hx.ring_at = now; s_hx.has[HX_RING] = 1; s_hx.want |= 1u << HX_RING; { const int8_t m = s_hx.mt[HX_RING]; hx_ask(HX_RING); if (m >= 0) s_hx.ring_mt = m; } }
        }
    }
    if (s_hx.look) hx_look();
    int k = 0;
    for (int i = 0; i < s_hx.nw; i++) {
        if (now - s_hx.due[i] >= (s_hx.has[s_hx.cell[i]] && s_hx.cell[i] != HX_RING && s_hx.mt[s_hx.cell[i]] == -2 ? 100 : 0)) {       /* (its colour is still on its way from the GPU: 70 ms at most) */
            pc_hit* o = &s_hx.kept[s_hx.n_kept++ & 63u]; *o = s_hx.wait[i]; hx_burst(o, s_hx.cell[i]); s_hx.shot = now; s_hx.made++; }
        else { s_hx.wait[k] = s_hx.wait[i]; s_hx.due[k] = s_hx.due[i]; s_hx.cell[k++] = s_hx.cell[i]; }
    }
    s_hx.nw = k;
    float t = dt > 0 && dt <= 2880 ? (float)dt / 1440.0f : 0.0f; if (t > 0.1f) t = 0.1f;
    k = 0;
    for (int i = 0; i < s_hx.n; i++) {
        hx_piece* q = &s_hx.q[i]; const float age = (float)(now - q->born) / 1440.0f;
        if (age >= q->life) continue;
        if (!q->rest) {
            if (q->kind == HX_DUST) { const float f = 1.0f - 3.0f * t; for (int a = 0; a < 3; a++) q->v[a] *= f > 0.0f ? f : 0.0f; q->v[2] += 12.0f * t; }
            else if (q->kind == HX_CHIP) { const float f = 1.0f - k_mt[q->mt].drag * t; for (int a = 0; a < 3; a++) q->v[a] *= f > 0.0f ? f : 0.0f; q->v[2] -= k_mt[q->mt].fall * t; if (q->mt == MT_PLANT) { q->v[0] += 260.0f * t * sinf(q->ang * 0.7f); q->v[1] += 260.0f * t * cosf(q->ang * 0.9f); } }
            else if (q->kind == HX_SPARK) { const float f = 1.0f - 1.3f * t; for (int a = 0; a < 3; a++) q->v[a] *= f; q->v[2] -= 900.0f * t; }
            else q->v[2] -= 980.0f * t;
            for (int a = 0; a < 3; a++) q->p[a] += q->v[a] * t;
            q->ang += q->turn * t;
            const float fl = q->kind != HX_DUST ? hx_floor(q) : 0.0f;
            if (q->kind != HX_DUST && q->p[2] < fl + q->size * 0.4f && q->v[2] < 0.0f) {
                if (q->wet) { if (age > 0.05f) continue; }         /* into the water */
                else { q->p[2] = fl + q->size * 0.4f; q->v[2] *= q->kind == HX_CHIP ? -k_mt[q->mt].back : q->kind == HX_SPARK ? -0.42f : -0.32f; q->v[0] *= 0.55f; q->v[1] *= 0.55f; q->turn *= 0.5f; if (q->v[2] < 35.0f) { q->rest = 1; } }
            }
        }
        if (k != i) s_hx.q[k] = *q;
        k++;
    }
    s_hx.n = k; k = 0;
    for (int i = 0; i < s_hx.n_zap; i++) if ((float)(now - s_hx.zap[i].born) < hx_shock_life(i) * 1440.0f) s_hx.zap[k++] = s_hx.zap[i];
    s_hx.n_zap = k; k = 0;
    for (int i = 0; i < s_hx.n_rip; i++) if ((float)(now - s_hx.rip[i].born) < HX_LIFE * 1440.0f) s_hx.rip[k++] = s_hx.rip[i];
    if ((s_hx.n_rip = k) != 0) s_hx.want |= 1u << HX_PICTURE;                      /* what is seen in the water: the rings bend it */
    k = 0;
    for (int i = 0; i < s_hx.n_cra; i++) if ((float)(now - s_hx.cra[i].born) < HX_CRATER_LIFE * 1440.0f) s_hx.cra[k++] = s_hx.cra[i];
    s_hx.n_cra = k; k = 0;
    for (int i = 0; i < s_hx.n_cra && !k; i++) { float o[2]; k = hx_seen(c, s_hx.cra[i].at, o); }
    if (k) s_hx.want |= 1u << HX_PICTURE;                                          /* the stone in it has the wall's own colour and light */
    s_hx.want_pic = s_hx.want >> HX_PICTURE & 1u;                                  /* (`want` is gone when it is copied) */
    return k || s_hx.n_zap || s_hx.n_rip || s_hx.n || s_hx.nw || s_hx.want;
}
static pc_gfx_vert* hx_vert(pc_gfx_vert* v, const float p[3], float u, float w, float shade, float a, int kind, float cell, float r)
{
    v->x = p[0]; v->y = p[1]; v->z = p[2]; v->u = u; v->v = w; v->r = v->g = v->b = shade; v->a = a; v->kind = (float)kind; v->p = cell; v->q = r;
    return v + 1;
}
/* into the scene's list, behind all that is there: the rings (a draw of their own: `calm`), then the pieces */
static void hx_rings(const pc_gfx_view* c, pc_gfx_scene* s)
{
    if (s_hx.want_pic) for (int i = 0; i < s_hx.n_cra; i++) {                      /* flat on the wall: u, v in cm, v up; the colour's place holds the way to the eye, in the wall's own axes */
        if (s->nv + 4 > PC_GFX_VERTS || s->ni + 6 > PC_GFX_IDX) return;
        const float* n = s_hx.cra[i].n; const float R = s_hx.cra[i].r * 1.6f, age = (float)(s_hx.now - s_hx.cra[i].born) / 1440.0f, fade = age > HX_CRATER_LIFE - 5.0f ? (HX_CRATER_LIFE - age) / 5.0f : 1.0f;
        float Y[3] = { -n[0] * n[2], -n[1] * n[2], 1.0f - n[2] * n[2] }, l = sqrtf(Y[0] * Y[0] + Y[1] * Y[1] + Y[2] * Y[2]);
        if (l < 0.2f) { Y[0] = 1.0f - n[0] * n[0]; Y[1] = -n[0] * n[1]; Y[2] = -n[0] * n[2]; l = sqrtf(Y[0] * Y[0] + Y[1] * Y[1] + Y[2] * Y[2]); }
        for (int k = 0; k < 3; k++) Y[k] /= l;
        const float X[3] = { Y[1] * n[2] - Y[2] * n[1], Y[2] * n[0] - Y[0] * n[2], Y[0] * n[1] - Y[1] * n[0] };
        const uint16_t b = (uint16_t)s->nv; pc_gfx_vert* v = &s->v[s->nv]; uint16_t* ix = &s->ix[s->ni]; int seen = 0;
        for (int k = 0; k < 4; k++) {
            const float u = k & 1 ? R : -R, w = k & 2 ? R : -R; float p[3] = { 0, 0, 0 }, e[3] = { 0, 0, 0 };
            for (int q = 0; q < 3; q++) { const float d = s_hx.cra[i].at[q] + X[q] * u + Y[q] * w + n[q] * 0.5f - c->eye[q]; p[0] += d * c->right[q]; p[1] += d * c->up[q]; p[2] += d * c->ahead[q]; e[0] -= d * X[q]; e[1] -= d * Y[q]; e[2] -= d * n[q]; }
            if (p[2] > 5.0f && p[2] < 6000.0f && e[2] > 1.0f) seen = 1;
            v = hx_vert(v, p, u, w, 0.0f, fade, HX_CRATER, s_hx.cra[i].r, s_hx.cra[i].seed); v[-1].r = e[0]; v[-1].g = e[1]; v[-1].b = e[2];
        }
        if (!seen) continue;
        ix[0] = b; ix[1] = (uint16_t)(b + 1); ix[2] = (uint16_t)(b + 2); ix[3] = (uint16_t)(b + 2); ix[4] = (uint16_t)(b + 1); ix[5] = (uint16_t)(b + 3);
        s->nv += 4; s->ni += 6;
    }
    for (int i = 0; i < s_hx.n_rip; i++) {                                         /* flat on the water, u to the right, v away from us */
        if (s->nv + 4 > PC_GFX_VERTS || s->ni + 6 > PC_GFX_IDX) return;
        const float age = (float)(s_hx.now - s_hx.rip[i].born) / 1440.0f, R = hx_reach(age, s_hx.rip[i].big); float X[2] = { c->right[0], c->right[1] }, l = sqrtf(X[0] * X[0] + X[1] * X[1]);
        if (!(l > 0.01f)) continue;
        X[0] /= l; X[1] /= l; const float Y[2] = { -X[1], X[0] }; const uint16_t b = (uint16_t)s->nv; pc_gfx_vert* v = &s->v[s->nv]; uint16_t* ix = &s->ix[s->ni]; int seen = 0;
        for (int k = 0; k < 4; k++) {
            const float u = k & 1 ? R : -R, w = k & 2 ? R : -R, d[3] = { s_hx.rip[i].at[0] + X[0] * u + Y[0] * w - c->eye[0], s_hx.rip[i].at[1] + X[1] * u + Y[1] * w - c->eye[1], s_hx.rip[i].at[2] + 1.0f - c->eye[2] };
            float p[3] = { 0, 0, 0 }; for (int q = 0; q < 3; q++) { p[0] += d[q] * c->right[q]; p[1] += d[q] * c->up[q]; p[2] += d[q] * c->ahead[q]; }
            if (p[2] > 5.0f && p[2] < 12000.0f) seen = 1;
            v = hx_vert(v, p, u, w, age, 1.0f, HX_RIPPLE, R, s_hx.rip[i].seed); v[-1].g = s_hx.rip[i].big;
        }
        if (!seen) continue;
        ix[0] = b; ix[1] = (uint16_t)(b + 1); ix[2] = (uint16_t)(b + 2); ix[3] = (uint16_t)(b + 2); ix[4] = (uint16_t)(b + 1); ix[5] = (uint16_t)(b + 3);
        s->nv += 4; s->ni += 6;
    }
    for (int i = 0; i < s_hx.n; i++) {                                             /* a drop: drawn out along its way */
        const hx_piece* q = &s_hx.q[i]; if (q->kind != HX_DROP) continue;
        if (s->nv + 4 > PC_GFX_VERTS || s->ni + 6 > PC_GFX_IDX) return;
        float e[3] = { 0, 0, 0 }, f[2] = { 0, 0 }; for (int k = 0; k < 3; k++) { const float d = q->p[k] - c->eye[k]; e[0] += d * c->right[k]; e[1] += d * c->up[k]; e[2] += d * c->ahead[k]; f[0] += q->v[k] * c->right[k]; f[1] += q->v[k] * c->up[k]; }
        if (e[2] < 15.0f || e[2] > 7000.0f) continue;
        const float px = c->px * 0.5f / (c->tan[1] * e[2]), cell = s_hx.has[q->cell] ? (float)q->cell : -1.0f; float r = q->size * 0.5f, a = 0.85f; if (r * px < 0.6f) { a *= r * px / 0.6f; r = 0.6f / px; }
        const float l = sqrtf(f[0] * f[0] + f[1] * f[1]) + 1e-3f, lg = (r + l * 0.010f) / l, X[2] = { -f[1] / l * r, f[0] / l * r }, Y[2] = { f[0] * lg, f[1] * lg };
        const uint16_t b = (uint16_t)s->nv; pc_gfx_vert* v = &s->v[s->nv]; uint16_t* ix = &s->ix[s->ni];
        for (int k = 0; k < 4; k++) { const float u = k & 1 ? 1.0f : -1.0f, w = k & 2 ? 1.0f : -1.0f, p[3] = { e[0] + X[0] * u + Y[0] * w, e[1] + X[1] * u + Y[1] * w, e[2] }; v = hx_vert(v, p, u, w, q->shade, a, HX_DROP, cell, 0.0f); }
        ix[0] = b; ix[1] = (uint16_t)(b + 1); ix[2] = (uint16_t)(b + 2); ix[3] = (uint16_t)(b + 2); ix[4] = (uint16_t)(b + 1); ix[5] = (uint16_t)(b + 3);
        s->nv += 4; s->ni += 6;
    }
}
/* the current and its sparks: light, so before the pieces they fly among */
static void hx_live(const pc_gfx_view* c, pc_gfx_scene* s)
{
    for (int i = 0; i < s_hx.n_zap; i++) {
        const float age = (float)(s_hx.now - s_hx.zap[i].born) / 1440.0f, x = age / hx_shock_life(i), b = s_hx.zap[i].big; const int wide = s_hx.zap[i].wet || s_hx.zap[i].mt == MT_METAL;
        if (x >= 1.0f) continue;
        /* it dies in fits: longer and longer pauses between the strikes */
        const uint32_t fit = (uint32_t)(age * 16.0f); const float die = (float)((s_hx.zap[i].seed + fit * 40503u) * 2654435761u >> 24) * (1.0f / 255.0f);
        if (x > 0.15f && die < x * 0.8f) continue;
        const int n = (int)((wide ? 7.0f : 5.0f) * (0.6f + 0.4f * b) * (1.0f - 0.6f * x) + 0.5f);
        pc_guns_fx_arcs(c, s, s_hx.zap[i].at, s_hx.zap[i].n, s_hx.zap[i].seed, n, 1 + (int)(2.0f * (1.0f - x)), (wide ? 95.0f : 48.0f) * (0.7f + 0.3f * b), 1.5f * (1.0f - 0.7f * x), (double)s_hx.now * (1.0 / 1440.0));
    }
    for (int i = 0; i < s_hx.n; i++) {
        const hx_piece* q = &s_hx.q[i]; if (q->kind != HX_SPARK) continue;
        if (s->nv + 4 > PC_GFX_VERTS || s->ni + 6 > PC_GFX_IDX) return;
        const float age = (float)(s_hx.now - q->born) / 1440.0f, x = age / q->life, tail = age < 0.030f ? age : 0.030f; float e[3] = { 0, 0, 0 }, f[3] = { 0, 0, 0 };
        for (int k = 0; k < 3; k++) { const float d = q->p[k] - c->eye[k]; e[0] += d * c->right[k]; e[1] += d * c->up[k]; e[2] += d * c->ahead[k]; f[0] -= q->v[k] * tail * c->right[k]; f[1] -= q->v[k] * tail * c->up[k]; f[2] -= q->v[k] * tail * c->ahead[k]; }
        if (e[2] < 15.0f || e[2] > 6000.0f || e[2] + f[2] < 10.0f) continue;
        /* white, yellow, orange, a dark red: as a drop of iron cools; the current's own start blue */
        const float hot = 1.0f - x, own = q->mt == MT_METAL ? 0.12f : 0.45f, w0 = x < own ? 1.0f - x / own : 0.0f; float col[3] = { 1.9f * hot + 0.25f, 1.55f * hot * hot + 0.10f * hot, 1.0f * hot * hot * hot };
        const float blue[3] = { 0.8f, 1.15f, 2.1f }; for (int k = 0; k < 3; k++) col[k] = (col[k] * (1.0f - w0) + blue[k] * w0) * q->shade * (0.85f + 0.3f * sinf(age * 90.0f + q->turn * 60.0f)) * (x > 0.8f ? (1.0f - x) * 5.0f : 1.0f);
        const float px = c->px * 0.5f / (c->tan[1] * e[2]); float r = q->size * 1.3f, a = 1.0f; if (r * px < 1.3f) { a = r * px / 1.3f; if (a < 0.45f) a = 0.45f; r = 1.3f / px; }
        float l = sqrtf(f[0] * f[0] + f[1] * f[1]); if (l < r) { f[0] = 0; f[1] = r; l = r; }
        const float X[2] = { -f[1] / l * r, f[0] / l * r }; const uint16_t b = (uint16_t)s->nv; pc_gfx_vert* v = &s->v[s->nv]; uint16_t* ix = &s->ix[s->ni];
        for (int k = 0; k < 4; k++) {
            const float u = k & 1 ? 1.0f : -1.0f, w = k & 2 ? 1.0f : 0.0f, dim = k & 2 ? 0.08f : 1.0f, p[3] = { e[0] + X[0] * u * (k & 2 ? 0.5f : 1.0f) + f[0] * w, e[1] + X[1] * u * (k & 2 ? 0.5f : 1.0f) + f[1] * w, e[2] + f[2] * w };
            v = hx_vert(v, p, 0.0f, u, 0.0f, 0.3f * a * dim, PC_GFX_BOLT, 0.35f, 0.0f); for (int o = 0; o < 3; o++) (&v[-1].r)[o] = col[o] * a * dim;
        }
        ix[0] = b; ix[1] = (uint16_t)(b + 1); ix[2] = (uint16_t)(b + 2); ix[3] = (uint16_t)(b + 2); ix[4] = (uint16_t)(b + 1); ix[5] = (uint16_t)(b + 3);
        s->nv += 4; s->ni += 6;
    }
}
static void hx_build(const pc_gfx_view* c, pc_gfx_scene* s)
{
    static const float T[6][3] = { { 1.0f, 0.15f, 0.1f }, { -1.0f, 0.1f, -0.15f }, { 0.1f, 0.85f, 0.1f }, { -0.15f, -0.85f, 0.1f }, { 0.2f, 0.1f, 0.6f }, { -0.1f, -0.15f, -0.6f } };
    static const uint8_t F[8][3] = { { 0, 2, 4 }, { 2, 1, 4 }, { 1, 3, 4 }, { 3, 0, 4 }, { 2, 0, 5 }, { 1, 2, 5 }, { 3, 1, 5 }, { 0, 3, 5 } };
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < s_hx.n; i++) {
        const hx_piece* q = &s_hx.q[i];
        if (q->kind == HX_DROP || q->kind == HX_SPARK || (q->kind == HX_DUST) != (pass == 0)) continue;
        if (s->nv + 24 > PC_GFX_VERTS || s->ni + 24 > PC_GFX_IDX) return;
        float d[3], e[3] = { 0, 0, 0 }; for (int k = 0; k < 3; k++) { d[k] = q->p[k] - c->eye[k]; e[0] += d[k] * c->right[k]; e[1] += d[k] * c->up[k]; e[2] += d[k] * c->ahead[k]; }
        if (e[2] < 15.0f || e[2] > 7000.0f || fabsf(e[0]) > e[2] * c->tan[0] * 1.1f + 40.0f || fabsf(e[1]) > e[2] * c->tan[1] * 1.1f + 40.0f) continue;
        const float age = (float)(s_hx.now - q->born) / 1440.0f, x = age / q->life, px = c->px * 0.5f / (c->tan[1] * e[2]);
        const float cell = s_hx.has[q->cell] ? (float)q->cell : -1.0f; const uint16_t b = (uint16_t)s->nv; pc_gfx_vert* v = &s->v[s->nv]; uint16_t* ix = &s->ix[s->ni];
        if (q->kind == HX_CHIP) {
            float sz = q->size * (x > 0.75f ? (1.0f - x) * 4.0f : 1.0f), a = 1.0f; if (sz * px < 0.7f) { a = sz * px / 0.7f; sz = 0.7f / px; }
            if (a < 0.08f) continue;
            float w[6][3]; const float co = cosf(q->ang), si = sinf(q->ang);
            for (int k = 0; k < 6; k++) {
                const float t[3] = { T[k][0] * q->sx, T[k][1] * k_mt[q->mt].sy, T[k][2] * k_mt[q->mt].sz }; const float* ax = q->ax; const float m = sz * q->sh[k], dt = (ax[0] * t[0] + ax[1] * t[1] + ax[2] * t[2]) * (1.0f - co);
                const float r[3] = { t[0] * co + (ax[1] * t[2] - ax[2] * t[1]) * si + ax[0] * dt, t[1] * co + (ax[2] * t[0] - ax[0] * t[2]) * si + ax[1] * dt, t[2] * co + (ax[0] * t[1] - ax[1] * t[0]) * si + ax[2] * dt };
                for (int o = 0; o < 3; o++) { const float* y = o == 0 ? c->right : o == 1 ? c->up : c->ahead; w[k][o] = e[o] + m * (r[0] * y[0] + r[1] * y[1] + r[2] * y[2]); }
                if (w[k][2] < 5.0f) w[k][2] = 5.0f;
            }
            int nv = 0;
            for (int f = 0; f < 8; f++) {                                          /* the faces turned to us; a face looks up: brighter */
                const float *A = w[F[f][0]], *B = w[F[f][1]], *C = w[F[f][2]]; float n[3], mid[3]; const float u[3] = { B[0] - A[0], B[1] - A[1], B[2] - A[2] }, z[3] = { C[0] - A[0], C[1] - A[1], C[2] - A[2] };
                n[0] = u[1] * z[2] - u[2] * z[1]; n[1] = u[2] * z[0] - u[0] * z[2]; n[2] = u[0] * z[1] - u[1] * z[0];
                float o = 0; for (int k = 0; k < 3; k++) { mid[k] = (w[0][k] + w[1][k] + w[2][k] + w[3][k] + w[4][k] + w[5][k]) * (1.0f / 6.0f); o += n[k] * (A[k] - mid[k]); }
                if (o < 0.0f) for (int k = 0; k < 3; k++) n[k] = -n[k];
                if (n[0] * A[0] + n[1] * A[1] + n[2] * A[2] >= 0.0f) continue;
                const float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-6f, up = (n[0] * c->right[2] + n[1] * c->up[2] + n[2] * c->ahead[2]) / l, sh = q->shade * (0.85f + 0.4f * up) * (0.7f + 0.35f * q->sh[f % 6]);
                for (int k = 0; k < 3; k++) { ix[nv] = (uint16_t)(b + nv); v = hx_vert(v, w[F[f][k]], (q->sh[0] - 0.9f), (q->sh[1] - 0.9f), sh, a, HX_CHIP, cell, sz); for (int o = 0; o < 3; o++) (&v[-1].r)[o] = sh * k_mt[q->mt].tint[o]; nv++; }
            }
            s->nv += nv; s->ni += nv;
            continue;
        }
        const float r = q->size * (1.0f + 3.2f * sqrtf(x)), a = 0.42f * (1.0f - x) * (1.0f - x) * (x < 0.08f ? x / 0.08f : 1.0f), X[3] = { r, 0, 0 }, Y[3] = { 0, r, 0 };
        if (r > e[2] * 0.7f) continue;
        for (int k = 0; k < 4; k++) { const float u = k & 1 ? 1.0f : -1.0f, w = k & 2 ? 1.0f : -1.0f; const float p[3] = { e[0] + X[0] * u + Y[0] * w, e[1] + X[1] * u + Y[1] * w, e[2] }; v = hx_vert(v, p, u, w, q->shade, a, q->kind, cell, q->kind == HX_DUST ? q->ang : r); for (int o = 0; o < 3; o++) (&v[-1].r)[o] = q->shade * k_mt[q->mt].dust_tint[o]; }
        ix[0] = b; ix[1] = (uint16_t)(b + 1); ix[2] = (uint16_t)(b + 2); ix[3] = (uint16_t)(b + 2); ix[4] = (uint16_t)(b + 1); ix[5] = (uint16_t)(b + 3);
        s->nv += 4; s->ni += 6;
    }
}
