/*
 * ps3recomp - (preload, shader harvest stage 2) the game's own shader programs, found in its shader file.
 * Included once by rsx_draw_engine.c (it uses the engine's program hashes).
 *
 * inFAMOUS 2 keeps every vertex and fragment program it draws with in one file, /all_shaders.xpps of the install1
 * archive (a PACK container, 1.2 MB; work/maps/frame-time.md 6.4: 432 of 432 programs of a city route were in it,
 * 16-byte aligned -- the fragment programs as the RSX reads them, their inline constants not yet patched, the vertex
 * programs with each 32-bit word in the file's big-endian order). The runtime hands the inflated file over
 * (ps3_fs_game_shaders, ppu_fs.cpp); this indexes it by what the shader recipes name a program with
 * (eng_xlate, shaders.xrc):
 *   - a fragment program by rsx_fp_structural_hash over rsx_fp_program_size bytes (the pipeline key's fp->structural:
 *     the inline constants are not in it, so the file's copy and the patched copy a draw sees hash alike);
 *   - a vertex program by the engine's hash over its instructions as g.rsx.vp holds them (host-order words: the
 *     file's words byte-swapped), rsx_vp_program_size_instrs long (the key's vp->hash).
 * The container's tables are not read: every 16-byte step of the file is tried as the start of a program of either
 * kind (both size walks stop at the first end flag, so a step inside a program finds that program's tail, which no
 * recipe names; ~0.2 s on one background thread, once a session). Nothing of the file is kept past the harvest and
 * nothing of it is written anywhere.
 */
typedef struct { u64 h; u32 off, n; } eng_hv_ent;          /* n: bytes (FP) / instructions (VP); 0 = empty */
struct rsx_eng_harvest {
    u8* file; u32 size;                                     /* the fragment programs' bytes */
    u8* sw;                                                 /* every 32-bit word byte-swapped: the vertex programs' */
    eng_hv_ent* fp; eng_hv_ent* vp;
    u32 cap, nfp, nvp;
};

static eng_hv_ent* eng_hv_slot(eng_hv_ent* tab, u32 cap, u64 h, u32 n)
{
    for (u32 i = (u32)(h ^ (h >> 29)) & (cap - 1u);; i = (i + 1u) & (cap - 1u))
        if (!tab[i].n || (tab[i].h == h && tab[i].n == n)) return &tab[i];
}
static u64 eng_hv_vp_hash(const u8* uc, u32 instrs)
{
    return eng_fastkey_on() ? eng_khash(uc, instrs * 16u, 1469598103934665603ull)
                            : eng_fnv1a(uc, instrs * 16u, 1469598103934665603ull);   /* eng_vp_current's */
}

void rsx_eng_harvest_close(rsx_eng_harvest* hv)
{
    if (!hv) return;
    free(hv->file); free(hv->sw); free(hv->fp); free(hv->vp);
    free(hv);
}

/* `file` is copied. NULL: not a PACK file, or no memory. */
rsx_eng_harvest* rsx_eng_harvest_open(const u8* file, u32 size, u32* out_nfp, u32* out_nvp)
{
    if (out_nfp) *out_nfp = 0;
    if (out_nvp) *out_nvp = 0;
    if (!file || size < 48u || memcmp(file, "PACK", 4) != 0) return NULL;
    rsx_eng_harvest* hv = (rsx_eng_harvest*)calloc(1, sizeof *hv);
    if (!hv) return NULL;
    const u32 steps = size / 16u;
    u32 cap = 1024u;
    while (cap < steps * 2u) cap *= 2u;
    hv->size = size & ~15u;
    hv->cap = cap;
    hv->file = (u8*)malloc(hv->size + 16u);
    hv->sw = (u8*)malloc(hv->size + 16u);
    hv->fp = (eng_hv_ent*)calloc(cap, sizeof *hv->fp);
    hv->vp = (eng_hv_ent*)calloc(cap, sizeof *hv->vp);
    if (!hv->file || !hv->sw || !hv->fp || !hv->vp) { rsx_eng_harvest_close(hv); return NULL; }
    memcpy(hv->file, file, hv->size);
    for (u32 i = 0; i + 4u <= hv->size; i += 4u) {
        hv->sw[i] = file[i + 3u]; hv->sw[i + 1u] = file[i + 2u]; hv->sw[i + 2u] = file[i + 1u]; hv->sw[i + 3u] = file[i];
    }
    for (u32 o = 0; o + 16u <= hv->size; o += 16u) {
        const u32 left = hv->size - o;
        const u32 fsz = rsx_fp_program_size(hv->file + o, left < ENG_FP_MAX_BYTES ? left : ENG_FP_MAX_BYTES);
        if (fsz && fsz <= left) {
            const u64 h = rsx_fp_structural_hash(hv->file + o, fsz, 1469598103934665603ull);
            eng_hv_ent* e = h ? eng_hv_slot(hv->fp, cap, h, fsz) : NULL;
            if (e && !e->n) { e->h = h; e->off = o; e->n = fsz; hv->nfp++; }
        }
        const u32 vmax = RSX_DSP_VP_INSTR * 16u;
        const u32 vin = rsx_vp_program_size_instrs(hv->sw + o, left < vmax ? left : vmax);
        if (vin && vin * 16u <= left) {
            const u64 h = eng_hv_vp_hash(hv->sw + o, vin);
            eng_hv_ent* e = eng_hv_slot(hv->vp, cap, h, vin);
            if (!e->n) { e->h = h; e->off = o; e->n = vin; hv->nvp++; }
        }
    }
    if (out_nfp) *out_nfp = hv->nfp;
    if (out_nvp) *out_nvp = hv->nvp;
    return hv;
}

/* The program a recipe names: its bytes as the draw path's decompilers take them, or NULL. */
static const u8* eng_hv_fp(const rsx_eng_harvest* hv, u64 structural, u32 size)
{
    const eng_hv_ent* e = (hv && structural && size) ? eng_hv_slot(hv->fp, hv->cap, structural, size) : NULL;
    return e && e->n ? hv->file + e->off : NULL;
}
static const u8* eng_hv_vp(const rsx_eng_harvest* hv, u64 hash, u32 instrs)
{
    const eng_hv_ent* e = (hv && instrs) ? eng_hv_slot(hv->vp, hv->cap, hash, instrs) : NULL;
    return e && e->n ? hv->sw + e->off : NULL;
}
