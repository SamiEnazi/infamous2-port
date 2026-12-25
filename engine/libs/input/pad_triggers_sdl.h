/* pad_triggers_sdl.h -- [triggers] the DualSense's trigger motors through SDL (GitHub #36): a part of cellPad.c, included there. What
 * is felt and the bytes for it: pad_triggers.h. What Cole does: libs/game/inf2_triggers.c.
 *
 * All of it runs on the controller thread, inside pad_sdl_service. SDL_SendGamepadEffect only queues: SDL's own thread writes to the
 * pad. PS3_TRIGGER_EFFECTS=0 (the default): nothing is ever sent, and other pads never get anything at all.
 *
 * Only a real DualSense (or DualSense Edge) that SDL talks to itself (its HIDAPI driver, by cable or Bluetooth). Through Steam Input the
 * pad is Steam's, whatever it says it is, and Steam sets the triggers there: left alone. */
#define PAD_TRG_FAKE PAD_MAX_HOST_PORTS      /* PS3_TRIGGER_EFFECTS_LOG and no DualSense so far: a pad that only writes down what it is told */
static struct {
    uint8_t ds;                              /* 1 = a DualSense we may talk to */
    uint8_t new_rumble;                      /* its firmware takes the newer rumble */
    ptg_pad pad;
} s_trg[PAD_MAX_HOST_PORTS + 1];
static volatile uint32_t s_trg_bind[PAD_MAX_HOST_PORTS];      /* pad_poll_sdl: PTG_DRAIN .. on the left trigger, << 8 on the right one */
static int pad_trg_focused(void);
static int s_trg_seen;                       /* a real one has been here: no made-up one any more */

static uint32_t pad_trg_binds(const uint32_t bind[PIM_N_CONTROLS])
{
    static const struct { uint8_t ctl, act; } k[4] = { { PIM_L2, PTG_DRAIN }, { PIM_R2, PTG_KINETIC }, { PIM_R1, PTG_FIRE }, { PIM_L1, PTG_AIM } };
    uint32_t m = 0;
    for (int i = 0; i < 4; i++) {
        if (bind[k[i].ctl] >> PIM_PAD_TRIGGER_LEFT & 1u)  m |= k[i].act;
        if (bind[k[i].ctl] >> PIM_PAD_TRIGGER_RIGHT & 1u) m |= (uint32_t)k[i].act << 8;
    }
    return m;
}

/* a controller was opened on this port */
static void pad_trg_opened(int p, SDL_Gamepad* gc, SDL_GUID guid)
{
    memset(&s_trg[p], 0, sizeof s_trg[p]);
    const unsigned vid = SDL_GetGamepadVendor(gc), pid = SDL_GetGamepadProduct(gc);
    if (vid != 0x054C || (pid != 0x0CE6 && pid != 0x0DF2)) return;
    if (guid.data[14] != 'h' || SDL_GetGamepadSteamHandle(gc) != 0) {
        fprintf(stderr, "[triggers] port %d: a DualSense, but %s: its triggers are left alone\n", p,
                SDL_GetGamepadSteamHandle(gc) ? "through Steam Input" : "not through SDL's own driver");
        return;
    }
    const unsigned fw = SDL_GetGamepadFirmwareVersion(gc);
    s_trg[p].ds = 1; s_trg_seen = 1;
    s_trg[p].new_rumble = pid == 0x0DF2 || fw == 0 || fw >= 0x0224;      /* as SDL's driver decides it */
    fprintf(stderr, "[triggers] port %d: a DualSense%s, firmware %04X: trigger effects %s\n", p, pid == 0x0DF2 ? " Edge" : "", fw,
            g_ptg.level ? "on" : "off (PS3_TRIGGER_EFFECTS)");
}

static const char* pad_trg_text(const ptg_effect* e, char* b, size_t n)
{
    switch (e->mode) {
    case PTG_WEIGHT: snprintf(b, n, "weight %u from %u", e->strength, e->from); break;
    case PTG_CLICK:  snprintf(b, n, "click %u at %u-%u", e->strength, e->from, e->to); break;
    case PTG_PULSE:  snprintf(b, n, "pulse %u from %u, %u Hz", e->strength, e->from, e->hz); break;
    default:         snprintf(b, n, "nothing"); break;
    }
    return b;
}
static void pad_trg_send(int p, SDL_Gamepad* gc, const ptg_effect want[2], uint32_t now, const char* why, const ptg_game* g)
{
    uint8_t r[PTG_REPORT];
    ptg_report(r, want, gc ? s_rumble[p].lo : 0u, gc ? s_rumble[p].hi : 0u, s_trg[p].new_rumble);
    const int went = !gc || SDL_SendGamepadEffect(gc, r, (int)sizeof r);
    ptg_sent(&s_trg[p].pad, want, now, went);
    if (!went)
        fprintf(stderr, "[triggers] port %d: the controller does not take it (%s)%s\n", p, SDL_GetError(), s_trg[p].pad.dead ? ": left alone from now on" : "");
    if (!g_ptg.log) return;
    char a[48], b[48], h[3 * PTG_BYTES * 2 + 8];
    int k = 0;
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < PTG_BYTES; j++) k += snprintf(h + k, sizeof h - (size_t)k, "%02x%s", r[(i ? 10 : 21) + j], j < PTG_BYTES - 1 ? " " : i ? "" : " | ");
    fprintf(stderr, "[triggers] %u ms %s: left %s, right %s <- %s; drain %d source %d charge %d kinetic %d gun %d; bits %02x, %s\n", now,
            gc ? "sent" : "would send", pad_trg_text(&want[0], a, sizeof a), pad_trg_text(&want[1], b, sizeof b), why,
            g->drain, g->source, g->charge, g->kinetic, g->gun, r[0], h);
}

/* one pass of the controller thread, every millisecond: a test of two words when it is off */
static void pad_trg_service(void)
{
    const int level = g_ptg.level;
    static int busy;                         /* some pad has something from us */
    if (!level && !busy) return;
    const uint32_t now = (uint32_t)pad_now_ms();
    ptg_game g;
    const int plays = ptg_get(&g, (uint32_t)GetTickCount64());
    /* why he should feel nothing now, whatever he does; NULL = he may */
    const char* no = g_ptg.quit ? "the game ends" : !level ? "switched off" : g_pad_overlay_open ? "a menu of ours is open"
                   : cellPad_host_input_mode() == 2 ? "keyboard only" : !plays ? "no play (pause, menu, film, load)" : NULL;
    if (!no && !pad_trg_focused() && g_ptg.log < 2) no = "another window";
    int held = 0;
    for (int p = 0; p <= PAD_TRG_FAKE; p++) {
        SDL_Gamepad* gc = p < PAD_TRG_FAKE ? s_sdl_controllers[p] : NULL;
        if (p < PAD_TRG_FAKE && (!gc || !s_trg[p].ds)) continue;
        if (p == PAD_TRG_FAKE && (s_trg_seen || !g_ptg.log) && !ptg_pad_held(&s_trg[p].pad)) break;
        const char* n = !gc && s_trg_seen ? "a real one is here" : no;
        /* the keyboard, or another pad, was used last: this one may lie on the table */
        if (!n && gc && g_ps3_pad_icons.source != s_sdl_type[p]) n = "another device is in use";
        uint32_t on_it;
        if (gc) on_it = s_trg_bind[p];
        else { uint32_t b[PIM_N_CONTROLS]; pim_pad_resolve(pad_map(), PIM_FAM_PLAYSTATION, b); on_it = pad_trg_binds(b); }
        ptg_effect want[2];
        memset(want, 0, sizeof want);
        if (!n) for (int t = 0; t < 2; t++) want[t] = ptg_feel(on_it >> (8 * t) & 0xFFu, &g, level);
        ptg_pad* d = &s_trg[p].pad;
        if ((level || ptg_pad_held(d)) && ptg_due(d, want, now)) pad_trg_send(p, gc, want, now, n ? n : "play", &g);
        held |= ptg_pad_held(d);
    }
    busy = held;
    __atomic_store_n(&g_ptg.live, held, __ATOMIC_RELEASE);
}

/* the port's controller is about to be closed, or is gone: SDL sends what waits before it closes */
static void pad_trg_closing(int p, int gone)
{
    static const ptg_effect none[2];
    static const ptg_game nobody;
    s_rumble[p].lo = s_rumble[p].hi = 0;     /* (its motors have just been stopped: not to be said again) */
    if (!gone && s_trg[p].ds && ptg_pad_held(&s_trg[p].pad)) pad_trg_send(p, s_sdl_controllers[p], none, (uint32_t)pad_now_ms(), "the controller is closed", &nobody);
    memset(&s_trg[p], 0, sizeof s_trg[p]);
    s_trg_bind[p] = 0;
    int held = 0;
    for (int q = 0; q <= PAD_TRG_FAKE; q++) held |= ptg_pad_held(&s_trg[q].pad);
    __atomic_store_n(&g_ptg.live, held, __ATOMIC_RELEASE);
}
