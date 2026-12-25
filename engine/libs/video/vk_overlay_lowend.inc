/* ---- (lowend) small graphics cards: the automatic choice and the presets ----
 * Included by vk_overlay.cpp after its page helpers (section, hint, extra_set,
 * apply_setting). The settings are kLowEnd's (top of vk_overlay.cpp).
 *
 * Automatic (vk_overlay_lowend_auto, from the Vulkan backend once it knows the
 * GPU, before anything reads these settings): a card with at most
 * LOWEND_VRAM_MB of its own memory (the 4 GB class: GTX 1650, RTX 3050 laptop,
 * RX 6500) or integrated graphics starts with the low-end values -- only for
 * the settings the player has not chosen (no variable set when the game
 * started, no line in the settings file; the launcher's PS3_OVERLAY_DEFAULTS
 * are not a choice). Nothing is written to the file. Windowed runs only (a
 * headless run is a test). PS3RECOMP_LOWEND=0: never, =1: as if the card were
 * small (tests). What the set saves was measured on an RTX 2070 Super (the
 * kLowEnd comment): ~20% of the GPU frame and ~0.25 GB; a 4 GB card itself
 * was not available.
 * [lod] Integrated graphics only (not a small card, not PS3RECOMP_LOWEND=1
 * alone): Detail distance starts at Low too, by the same rule (the player's
 * own choice, a variable or a line in the file, is kept). It is not part of
 * the presets' buttons.
 *
 * lowend_preset sets all of them at once, as the player's choice (live where
 * the module takes it, saved): the timed script's preset=low|standard. */

#define LOWEND_VRAM_MB 4608u                  /* 4.5 GB: a 4 GB card reports 4096 (some 3840..4095) */

static int s_le_auto = -1;                    /* -1 not decided, 0 standard, 1 low-end */
static unsigned s_le_mb;
static int s_le_changed;   /* (s_le_integrated: vk_overlay.cpp, the menu's anti-aliasing row asks for it too) */

static const char* le_std(int i) { return s_le_def[i][0] ? s_le_def[i] : kLowEnd[i].std_; }
/* the value in effect: the variable, else what the module uses without it */
static const char* le_now(int i)
{
    const char* e = getenv(kLowEnd[i].var);
    return (e && *e) ? e : kLowEnd[i].unset;
}
static bool le_same(int i, const char* a, const char* b)   /* "" = unset */
{
    return !strcmp(*a ? a : kLowEnd[i].unset, *b ? b : kLowEnd[i].unset);
}
static bool le_players(int i)
{
    if (overlay_off()) return getenv(kLowEnd[i].var) != NULL;   /* no preload: the environment is all there is */
    return s_le_src[i] == LE_ENV || s_le_src[i] == LE_FILE;
}
/* A [light] value straight into its module too: seeded before this ran, it
 * would not read the environment again. */
static void le_lightfx_store(const char* var, const char* v)
{
    for (int id = 0; id < PS3_LFX_COUNT; id++)
        if (!strcmp(var, ps3_lightfx_name(id))) { ps3_lightfx_seed(); ps3_lightfx_store(id, ps3_lightfx_parse(id, v)); }
}

/* [preset] Auto: the level for this machine. No benchmark: memory, GPU type, cores, the screen. */
static int s_auto_level = -1;
static int auto_level(void)
{
    if (s_auto_level < 0) {
        const SDL_DisplayMode* dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
        s_auto_level = pc_auto_level(s_le_mb, s_le_integrated, ps3_host_cores(), dm ? dm->h : 0);
    }
    return s_auto_level;
}
/* is `row` in PS3_QUALITY_HAND (a comma list)? */
static bool auto_hand(const char* row)
{
    const char* h = getenv("PS3_QUALITY_HAND");
    const size_t n = strlen(row);
    for (const char* p = h; p && n && *p; ) {
        const char* c = strchr(p, ',');
        const size_t len = c ? (size_t)(c - p) : strlen(p);
        if (len == n && !strncmp(p, row, n)) return true;
        p = c ? c + 1 : NULL;
    }
    return false;
}
static int auto_apply_at_start(const char* gpu)
{
    const int l = auto_level();
    static const char* const kName[4] = { "Low", "Medium", "High", "Ultra" };
    char list[900];
    int k = 0, n = 0;
    list[0] = 0;
    for (int i = 0; i < AUTO_N; i++) {
        const char* var = kAuto[i].var;
        const char* v = kAuto[i].v[l];
        if (!v) continue;
        /* a variable set for this run, or a row the player changed by hand, wins */
        if (s_au_src[i] == LE_ENV || (s_au_src[i] == LE_FILE && auto_hand(kAuto[i].row))) continue;
        ps3_setting_apply(var, v);
        le_lightfx_store(var, v);
        if (!strcmp(var, "PS3RECOMP_RENDER_SCALE")) vk_postfx_set_render_scale((float)atof(v));
        const int x = var_index(var);
        if (x >= 0) snprintf(s_start[x], sizeof s_start[x], "%s", v);
        if (k < (int)sizeof list - 80) k += snprintf(list + k, sizeof list - (size_t)k, " %s=%s", var, v);
        n++;
    }
    pc_ls_preset(l);
    fprintf(stderr, "[preset] Auto: %s, %u MB%s, %d cores -> %s (%d setting(s):%s)\n", gpu ? gpu : "GPU", s_le_mb,
            s_le_integrated ? " (integrated)" : "", ps3_host_cores(), kName[l], n, list);
    return n;
}

extern "C" int vk_overlay_lowend_auto(unsigned vram_mb, int integrated, const char* gpu)
{
    const char* f = getenv("PS3RECOMP_LOWEND");
    int low;
    if (f && f[0] == '0' && !f[1]) low = 0;
    else if (f && f[0] == '1' && !f[1]) low = 1;
    else low = integrated || (vram_mb && vram_mb <= LOWEND_VRAM_MB);
    s_le_mb = vram_mb; s_le_integrated = integrated; s_le_auto = low;
    rsx_hdtex_set_vram(vram_mb, integrated);   /* (hdtex) the pack's size limit for this card */
    { const char* q = getenv(kVar[V_QUALITY]);                                        /* [preset] */
      if (q && !SDL_strcasecmp(q, "auto")) { auto_apply_at_start(gpu); return 0; }
      /* the level picked in an earlier game: its rows are in the settings file, the lights' and shadows' knobs are not */
      static const char* const kLevel[PC_LS_LEVELS] = { "low", "medium", "high", "ultra" };
      int level = low ? PC_LS_LOW : -1;
      for (int l = 0; l < PC_LS_LEVELS; l++) if (q && !SDL_strcasecmp(q, kLevel[l])) level = l;
      if (level >= 0) pc_ls_preset(level); }
    if (!low) {
        fprintf(stderr, "[lowend] %s, %u MB of video memory: the standard settings%s\n", gpu ? gpu : "GPU", vram_mb,
                f && f[0] == '0' && !f[1] ? " (PS3RECOMP_LOWEND=0)" : "");
        return 0;
    }
    char list[640];
    int k = 0, n = 0;
    list[0] = 0;
    for (int i = 0; i < LOWEND_N; i++) {
        const char* var = kLowEnd[i].var;
        const char* lo = kLowEnd[i].low;
        if (le_players(i)) {
            if (k < (int)sizeof list - 80) k += snprintf(list + k, sizeof list - (size_t)k, " %s=%s (yours, kept)", var, le_now(i));
            continue;
        }
        char was[24];
        snprintf(was, sizeof was, "%s", le_now(i));
        if (le_same(i, was, lo)) continue;
        ps3_setting_apply(var, lo);
        le_lightfx_store(var, lo);
        if (!strcmp(var, "PS3RECOMP_RENDER_SCALE")) vk_postfx_set_render_scale((float)atof(lo));
        const int v = var_index(var);        /* the value in effect at start: no "restart needed" mark */
        if (v >= 0) snprintf(s_start[v], sizeof s_start[v], "%s", lo);
        if (k < (int)sizeof list - 80) k += snprintf(list + k, sizeof list - (size_t)k, " %s=%s (was %s)", var, lo, was);
        n++;
    }
    if (integrated) {                        /* [lod] fewer detailed models: the draws an integrated GPU has no time for */
        const int v = V_DETAIL;
        const bool players = overlay_off() ? getenv(kVar[v]) != NULL : (s_env_set[v] || s_saved[v][0] != 0);
        const char* now = getenv(kVar[v]);
        if (players) {
            if (k < (int)sizeof list - 80) k += snprintf(list + k, sizeof list - (size_t)k, " %s=%s (yours, kept)", kVar[v], now ? now : "");
        } else if (!(now && !strcmp(now, "low"))) {
            ps3_setting_apply(kVar[v], "low");
            snprintf(s_start[v], sizeof s_start[v], "low");
            if (k < (int)sizeof list - 80) k += snprintf(list + k, sizeof list - (size_t)k, " %s=low (was %s)", kVar[v], now && *now ? now : "normal");
            n++;
        }
    }
    s_le_changed = n;
    fprintf(stderr, "[lowend] %s, %u MB of video memory%s%s: low-end defaults for %d setting(s):%s\n",
            gpu ? gpu : "GPU", vram_mb, integrated ? " (integrated)" : "",
            f && f[0] == '1' && !f[1] ? " (PS3RECOMP_LOWEND=1)" : "", n, list[0] ? list : " none");
    return n;
}

extern "C" int vk_overlay_lowend_state(void) { return s_le_auto; }   /* (specs) the [specs] line */

/* At attach: say so once. */
static void lowend_attach(void)
{
    if (s_le_auto != 1 || s_le_changed <= 0) return;
    /* what it means for the picture, and where to change it (GitHub #73: "the game uses 1920x1080", the
     * resolution row not found) */
    char b[200], what[40];
    if (vk_postfx_render_scale() <= 1.01f) snprintf(what, sizeof what, "lighter settings, 720p picture");
    else snprintf(what, sizeof what, "lighter settings");
    if (s_le_integrated) snprintf(b, sizeof b, "Integrated graphics: %s (F2 > Quality to change)", what);
    else snprintf(b, sizeof b, "%.1f GB graphics card: %s (F2 > Quality to change)", (double)s_le_mb / 1024.0, what);
    notice_for(b, 10.0);
}

/* The old Low-end PC / Standard buttons' sets (the timed script's preset=low|standard); the menu's
 * Quality preset row (vk_overlay_menu.inc [preset]) took the buttons' place. */
static void lowend_preset(bool low)
{
    for (int i = 0; i < LOWEND_N; i++) {
        const char* var = kLowEnd[i].var;
        const char* v = low ? kLowEnd[i].low : le_std(i);
        const int k = var_index(var);
        if (k >= 0) apply_setting(k, v);     /* the internal resolution: saved, used at the next start */
        else { ps3_setting_apply(var, v); extra_set(var, v); }
    }
    s_ui_stale = true;
    const char* rs = getenv("PS3RECOMP_RENDER_SCALE");
    const bool restart = fabs((rs ? atof(rs) : 1.0) - (double)vk_postfx_render_scale()) > 0.01;
    char b[160];
    snprintf(b, sizeof b, "%s settings on%s", low ? "Low-end PC" : "Standard",
             restart ? " (the internal resolution changes at the next start)" : "");
    notice_for(b, 5.0);
}

extern "C" int rsx_vk_vram_now(unsigned* use_mb, unsigned* budget_mb, unsigned* card_mb);
