/* vk_overlay_quick.inc -- [saves] F5 saves and F8 loads while he plays (libs/game/inf2_quicksave.c; also two buttons in F2 >
 * Interface > Saves, for a controller), and the play time on the screen for whoever runs against the clock. Included by
 * vk_overlay.cpp. */
#include "../../include/ps3emu/pc_saves.h"

static int    s_quick_was;                               /* the quick saves made when F5 was pressed */
static double s_quick_until;                             /* waiting for one until then */
static void quick_say(int save, int r)
{
    switch (r) {
    case PC_QS_OK:      if (!save) notice_for("Loading the quick save...", 3.0); break;      /* a save says so when it is on the disk */
    case PC_QS_BUSY:    notice_for("The game is still saving or loading.", 3.0); break;
    case PC_QS_NONE:    notice_for("There is no quick save yet. F5 makes one.", 4.0); break;
    case PC_QS_OFF:     break;
    default:            notice_for(save ? "The game can't save right now." : "The game can't load right now.", 3.0); break;
    }
}
static double s_quick_at;                                /* the play time at the last quick save or quick load */
static void quick_go(int save)
{
    if (save) s_quick_was = ps3_savedata_quick_count();
    const int r = save ? pc_quicksave() : pc_quickload(NULL);
    if (save && r == PC_QS_OK) s_quick_until = now_s() + 12.0;
    if (!save && r == PC_QS_OK) s_quick_at = pc_playtime();
    quick_say(save, r);
}
static bool quick_on(void) { char b[8]; const char* e = ps3_setting_read("PS3_QUICK_SAVE", b, sizeof b); return !(e && *e == '0'); }
static bool quick_key(SDL_Keycode k, bool press)
{
    if ((k != SDLK_F5 && k != SDLK_F8) || !quick_on()) return false;
    if (!press || s_open) return true;                   /* over a menu or the save list the key does nothing */
    static double again;                                 /* far back: only when he presses it twice (F7 and F9 are right beside it) */
    const double back = pc_playtime() - s_quick_at;
    if (k == SDLK_F8 && back > 300.0 && now_s() > again && pc_quicksave_there()) {
        again = now_s() + 5.0;
        char b[160];
        snprintf(b, sizeof b, "Press F8 again to go back more than %d minutes.", (int)(back / 60.0));
        notice_for(b, 5.0);
        return true;
    }
    again = 0.0;
    quick_go(k == SDLK_F5);
    return true;
}

/* The play time (PS3_PLAY_TIMER=1): of the whole playthrough, as the save list has it. It stands still in menus and while loading. */
static int s_timer = -1;
static int timer_apply(const char* v) { s_timer = v && *v == '1'; return 1; }
static int read_later(const char*) { return 1; }          /* read at every autosave (libs/system/savedata_pc.h) */
static struct TimerSetting { TimerSetting() { ps3_setting_register("PS3_PLAY_TIMER", timer_apply); ps3_setting_register("PS3_SAVE_HISTORY", read_later); } } s_timer_setting;
static bool timer_wanted(void)
{
    if (s_timer < 0) { const char* e = getenv("PS3_PLAY_TIMER"); s_timer = e && *e == '1'; }
    return s_timer != 0;
}
static bool timer_drawn(void) { return timer_wanted() && pc_playtime() > 0.0; }
static void draw_timer(void)
{
    double t = 0.0;
    int part = 0;
    ps3_savedata_played(&t, &part);
    const int ds = (int)(t * 10.0) % 10, s = (int)t;
    char b[40];
    snprintf(b, sizeof b, "%d:%02d:%02d.%d", s / 3600, s / 60 % 60, s % 60, ds);
    ImFont* const f = vk_ov_theme_bold() ? vk_ov_theme_bold() : ImGui::GetFont();
    const float fs = S(22.0f);
    float w = 0.0f;                                      /* every digit as wide as a 0: the number does not shake */
    const float zero = f->CalcTextSizeA(fs, FLT_MAX, 0.0f, "0").x;
    for (const char* c = b; *c; c++) { const char one[2] = { *c, 0 }; w += *c >= '0' && *c <= '9' ? zero : f->CalcTextSizeA(fs, FLT_MAX, 0.0f, one).x; }
    float x = (ImGui::GetIO().DisplaySize.x - w) * 0.5f;
    const float y = S(12.0f);
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    dl->AddRectFilled(ImVec2(x - S(10), y - S(3)), ImVec2(x + w + S(10), y + fs + S(3)), IM_COL32(0, 0, 0, 110), S(6));
    for (const char* c = b; *c; c++) {
        const char one[2] = { *c, 0 };
        const float cw = f->CalcTextSizeA(fs, FLT_MAX, 0.0f, one).x, a = *c >= '0' && *c <= '9' ? zero : cw;
        dl->AddText(f, fs, ImVec2(x + (a - cw) * 0.5f, y), IM_COL32(255, 255, 255, 235), one);
        x += a;
    }
}
static void quick_poll(double now)                       /* the window's thread, all the time */
{
    static bool was;
    if (s_quick_until > 0.0) {
        if (ps3_savedata_quick_count() != s_quick_was) { s_quick_until = 0.0; s_quick_at = pc_playtime(); notice_for("Quick save made. F8 goes back to it.", 3.0); }
        else if (now > s_quick_until) { s_quick_until = 0.0; notice_for("The game did not make the quick save.", 4.0); }
    }
    const bool is = timer_drawn();
    if (is != was) { was = is; update_active(); }
}
