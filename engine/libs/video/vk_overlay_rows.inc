/*
 * vk_overlay_rows.inc -- the F2 menu's rows for the game's own menu (include/ps3emu/ps3_menu_rows.h).
 * Included by vk_overlay.cpp after vk_overlay_menu.inc. While somebody asks for them (ps3_mrows_want, each
 * frame the game's menu is up) a copy is built in rows_tick, on the thread that presents: when asked for
 * first, after each change, and twice a second (a controller plugged in, the HUD switched with F1).
 */
#include "../../include/ps3emu/ps3_menu_rows.h"
#include <atomic>

struct NmRow { std::string id, label; int kind = 0, restart = 0, cur = 0; std::vector<std::string> opts; };
struct NmGroup { std::string key, name; std::vector<NmRow> rows; };
struct NmSet { std::string group, row; int opt; unsigned seq; };
static std::mutex s_nm_lock;                     /* guards the next four */
static std::vector<NmGroup> s_nm;
static std::vector<NmSet> s_nm_sets;
static unsigned s_nm_gen, s_nm_seq, s_nm_applied;
static std::atomic<double> s_nm_want{ -10.0 };
static bool s_nm_warm;                           /* render thread: ui_load has run for this visit */
static double s_nm_built;

/* The groups the game's menu shows. Trophies and "Updates and About" are pages to read: the F2 menu's. */
static bool nm_group_shown(const MGroup& g) { return g.page != TAB_TROPHIES && g.page != TAB_UPDATE; }

/* A slider's step as a text: the row's own writer when it has one, else its number with the unit of the text it
 * shows now ("70%"), a sign when it goes both ways, and "Off" at 0 for the rows that say so. */
static std::string nm_step_text(const MRow& r, float v)
{
    if (r.fmt) return r.fmt(v);
    const bool off0 = r.vtext == "Off" || r.bipolar || r.id == "sharpen";
    if (off0 && fabsf(v) < 0.5f * r.step) return "Off";
    if (r.bipolar) return sfmt("%+g", v);
    const bool pct = r.vtext == "Off" || (!r.vtext.empty() && r.vtext.back() == '%');
    return sfmt(pct ? "%g%%" : "%g", v);
}
struct NmSteps { float step; int n; };
static NmSteps nm_steps(const MRow& r)
{
    const float span = r.mx - r.mn;
    float st = r.step > 0.0f ? r.step : span / 20.0f;
    while (span / st + 1.0f > (float)PS3_MROW_MAX_OPTS - 0.99f) st *= 2.0f;
    const int whole = (int)floorf(span / st + 0.001f);
    return { st, whole + 1 + (r.mn + st * (float)whole < r.mx - st * 0.01f ? 1 : 0) };   /* the end is always one of them */
}
static float nm_step_val(const MRow& r, const NmSteps& s, int i)
{
    const float v = r.mn + s.step * (float)i;
    return i >= s.n - 1 || v > r.mx ? r.mx : v;
}

static bool nm_from(const MRow& r, NmRow& o)
{
    if (r.disabled) return false;
    o.id = r.id; o.label = r.label;
    o.restart = r.when == WH_RESTART || r.when == WH_PENDING;
    switch (r.kind) {
    case RK_HEAD: o.kind = PS3_MROW_HEAD; o.restart = 0; return true;
    case RK_TOGGLE:
        o.kind = PS3_MROW_CHOICE; o.opts = { "Off", "On" }; o.cur = r.on ? 1 : 0;
        return (bool)r.set;
    case RK_CHOICE:
        if (!r.set || r.opts.empty() || r.opts.size() >= PS3_MROW_MAX_OPTS) return false;
        o.kind = PS3_MROW_CHOICE; o.opts = r.opts; o.cur = r.cur;
        if (r.cur < 0) {   /* a value not in the list: shown, not pickable (nm_apply knows no such number) */
            o.opts.push_back(r.vtext.empty() ? std::string("Custom") : r.vtext);
            o.cur = (int)o.opts.size() - 1;
        }
        return true;
    case RK_SLIDER: {
        if (!r.setf || !(r.mx > r.mn)) return false;
        const NmSteps s = nm_steps(r);
        o.kind = PS3_MROW_CHOICE;
        float best = 1.0e30f;
        for (int i = 0; i < s.n; i++) {
            const float v = nm_step_val(r, s, i), d = fabsf(v - r.v);
            o.opts.push_back(nm_step_text(r, v));
            if (d < best) { best = d; o.cur = i; }
        }
        if (!r.vtext.empty()) o.opts[(size_t)o.cur] = r.vtext;   /* what is in use, exactly */
        return true; }
    case RK_ACTION:
        if (!r.press) return false;
        o.kind = PS3_MROW_BUTTON; o.restart = 0;
        if (!r.vtext.empty()) o.label += " (" + r.vtext + ")";
        return true;
    default: return false;   /* RK_INFO: a line to read */
    }
}

static int nm_tab(const std::string& key)
{
    for (int t = 0; t < tab_count(); t++) if (key == grp(t).key) return t;
    return -1;
}
static void nm_apply(const NmSet& c)
{
    if (c.group.empty()) { set_open(1); return; }   /* ps3_mrows_set("", "", -1) */
    const int t = nm_tab(c.group);
    if (t < 0) return;
    Rows R;
    group_rows(t, R);
    for (const MRow& r : R) {
        if (r.id != c.row || r.disabled) continue;
        std::string to = "(nothing)";
        if (r.kind == RK_TOGGLE && r.set) { to = c.opt ? "on" : "off"; r.set(c.opt ? 1 : 0); }
        else if (r.kind == RK_CHOICE && r.set && c.opt >= 0 && c.opt < (int)r.opts.size()) { to = r.opts[(size_t)c.opt]; r.set(c.opt); }
        else if (r.kind == RK_SLIDER && r.setf) {
            const NmSteps s = nm_steps(r);
            if (c.opt >= 0 && c.opt < s.n) { const float v = nm_step_val(r, s, c.opt); to = sfmt("%g", v); r.setf(v); }
        } else if (r.kind == RK_ACTION && r.press) {
            to = "pressed";
            r.press();
        }
        /* more to it than that (a page of its own, a question, two mods that clash): the F2 menu, there */
        if (s_sub_want >= 0 || s_quit_ask == 1 || s_restart_ask == 1 || s_upd_ask == 1 || s_cf_ask == 1) { s_tab_want = t; set_open(1); s_colfocus = false; }
        fprintf(stderr, "[overlay] game menu: %s/%s (%s) -> %s\n", c.group.c_str(), r.id.c_str(), r.label.c_str(), to.c_str());
        return;
    }
    fprintf(stderr, "[overlay] game menu: %s/%s is not there now\n", c.group.c_str(), c.row.c_str());
}

/* vk_overlay_poll, every frame, on the thread that presents */
static void rows_tick(double now)
{
    if (s_dirty && !g_vk_overlay_active && now - s_dirty_t > 1.0) settings_save();   /* vk_overlay_draw saves only while it draws */
    std::vector<NmSet> sets;
    { std::lock_guard<std::mutex> g(s_nm_lock); sets.swap(s_nm_sets); }
    const bool want = now - s_nm_want.load(std::memory_order_relaxed) < 1.0;
    if (sets.empty() && (!want || s_open)) { s_nm_warm = false; return; }             /* nobody asks, or the F2 menu is over it */
    if (s_nm_warm && sets.empty() && !s_ui_stale && now - s_nm_built < 0.5) return;
    std::lock_guard<std::recursive_mutex> il(s_imgui_lock);
    if (!s_nm_warm || s_ui_stale) { ui_load(); s_ui_stale = false; s_nm_warm = true; }
    s_rows_only = true;
    for (const NmSet& c : sets) nm_apply(c);
    if (s_ui_stale) { ui_load(); s_ui_stale = false; }
    std::vector<NmGroup> out;
    for (int t = 0; t < tab_count(); t++) {
        if (!nm_group_shown(grp(t))) continue;
        Rows R;
        group_rows(t, R);
        NmGroup g;
        g.key = grp(t).key; g.name = grp(t).name;
        for (const MRow& r : R) { NmRow o; if (nm_from(r, o)) g.rows.push_back(std::move(o)); }
        if (!g.rows.empty()) out.push_back(std::move(g));
    }
    s_rows_only = false;
    s_nm_built = now;
    std::lock_guard<std::mutex> g(s_nm_lock);
    s_nm.swap(out);
    if (!sets.empty()) s_nm_applied = sets.back().seq;
    if (!++s_nm_gen) s_nm_gen = 1;
}

extern "C" void ps3_mrows_want(void) { s_nm_want.store(now_s(), std::memory_order_relaxed); }
extern "C" unsigned ps3_mrows_gen(void) { std::lock_guard<std::mutex> g(s_nm_lock); return s_enabled ? s_nm_gen : 0; }
extern "C" unsigned ps3_mrows_set(const char* group, const char* row, int opt)
{
    std::lock_guard<std::mutex> g(s_nm_lock);
    /* several steps of one row before the next frame: the last one counts */
    if (!s_nm_sets.empty() && s_nm_sets.back().group == group && s_nm_sets.back().row == row && opt >= 0) s_nm_sets.pop_back();
    s_nm_sets.push_back({ group, row, opt, ++s_nm_seq });
    return s_nm_seq;
}
static char* nm_dup(const std::string& s)
{
    char* p = (char*)malloc(s.size() + 1);
    if (p) memcpy(p, s.c_str(), s.size() + 1);
    return p;
}
extern "C" void ps3_mrows_free(ps3_mmenu* m)
{
    if (!m) return;
    for (int i = 0; i < m->n; i++) {
        for (int k = 0; k < m->groups[i].n; k++) {
            ps3_mrow& r = m->groups[i].rows[k];
            for (int o = 0; r.opts && o < r.n_opts; o++) free(r.opts[o]);
            free(r.opts);
        }
        free(m->groups[i].rows);
    }
    free(m->groups);
    free(m);
}
extern "C" ps3_mmenu* ps3_mrows_copy(void)
{
    std::lock_guard<std::mutex> g(s_nm_lock);
    if (!s_enabled || !s_nm_gen) return NULL;
    ps3_mmenu* m = (ps3_mmenu*)calloc(1, sizeof *m);
    if (!m) return NULL;
    m->gen = s_nm_gen; m->applied = s_nm_applied;
    m->groups = (ps3_mgroup*)calloc(s_nm.size() + 1, sizeof *m->groups);
    if (!m->groups) { free(m); return NULL; }
    for (const NmGroup& a : s_nm) {
        ps3_mgroup& b = m->groups[m->n++];
        snprintf(b.key, sizeof b.key, "%s", a.key.c_str());
        snprintf(b.name, sizeof b.name, "%s", a.name.c_str());
        b.rows = (ps3_mrow*)calloc(a.rows.size() + 1, sizeof *b.rows);
        for (const NmRow& r : a.rows) {
            if (!b.rows) break;
            ps3_mrow& q = b.rows[b.n++];
            snprintf(q.id, sizeof q.id, "%s", r.id.c_str());
            snprintf(q.label, sizeof q.label, "%s", r.label.c_str());
            q.kind = r.kind; q.restart = r.restart; q.cur = r.cur;
            if (!r.opts.empty()) q.opts = (char**)calloc(r.opts.size(), sizeof *q.opts);
            for (const std::string& o : r.opts) {
                char* t = q.opts ? nm_dup(o) : NULL;
                if (!t) { ps3_mrows_free(m); return NULL; }
                q.opts[q.n_opts++] = t;
            }
        }
    }
    return m;
}
