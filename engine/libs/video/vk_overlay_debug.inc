/* vk_overlay_debug.inc -- [debug] the debug tool (F4): what every rewritten system does, in the game. Included by vk_overlay.cpp.
 *
 *   F4          off -> watch (the window is there, the game keeps mouse, keys and pad) -> use (the tool has them) -> off
 *   F4 held     use it until the key is let go
 *   Ctrl+F4     save a report (work\debug-reports: a text and a picture)
 *   F2 > Interface > Advanced has the same as a row
 *
 * Counters and switches: pc_stats.h (read here; a switch is only set through pc_switch_set, on the window's thread, never
 * saved). Frames, freezes, limits: pc_debug.h. Objects: pc_debug_world.h. The game never waits for this window: it reads rings and published copies. */
#include "../../include/ps3emu/pc_debug.h"
#include "../../include/ps3emu/pc_debug_world.h"
#include "../../include/ps3emu/pc_stats.h"
#include "../../include/ps3emu/ps3_stopped.h"
#ifndef _WIN32
#include <dlfcn.h>
#endif

extern "C" int vk_debug_shot(const char* path);         /* vk_debug_sample.inc: a picture of the next frame */
extern "C" void vk_debug_picture(float part[4]);        /* where the game's picture is in the window */

enum { DP_OVERVIEW, DP_FREEZES, DP_WORLD, DP_SWITCHES, DP_N };
static const char* const kDbgPage[DP_N] = { "Overview", "Freezes", "World", "Switches" };
static int    s_dbg_page, s_dbg_page_want = -1;
static double s_dbg_down;                               /* F4 went down (0 = it is up) */
static bool   s_dbg_held;                               /* it is used because the key is held */
static bool   s_dbg_away;                               /* freezes are watched while the window is closed */
static bool   s_dbg_mouse_saved;

/* ---- open, close, whose input ------------------------------------------------------------------------------------------ */
static void dbg_set(int mode)
{
    if (!s_enabled || mode == s_dbg || (mode == DBG_USE && s_open)) return;
    std::lock_guard<std::recursive_mutex> il(s_imgui_lock);
    const int was = s_dbg;
    s_dbg = mode;
    g_pc_debug_on = (mode != DBG_OFF ? 1 : 0) | (s_dbg_away ? 2 : 0);
    if (mode == DBG_OFF) g_pc_debug_time = PC_TIME_NORMAL;                       /* nobody is left with a game that stands */
    SDL_Window* w = (SDL_Window*)s_vk.sdl_window;
    if (mode == DBG_USE) {
        s_open_t = now_s();                             /* feed_pad: what is held now is not the tool's */
        g_pad_overlay_open = 1;                         /* cellPad: the game reads nothing pressed */
        s_dbg_mouse_saved = w && SDL_GetWindowRelativeMouseMode(w);
        if (s_dbg_mouse_saved) SDL_SetWindowRelativeMouseMode(w, false);
        if (s_imgui_ready) { ImGuiIO& io = ImGui::GetIO(); io.ClearInputKeys(); io.ClearInputMouse(); io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange; }
    } else if (was == DBG_USE) {
        if (!s_open) g_pad_overlay_open = 0;
        if (s_imgui_ready) { ImGuiIO& io = ImGui::GetIO(); io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange; io.ClearInputKeys(); io.ClearInputMouse(); }
        if (s_sdl_ready) SDL_CaptureMouse(false);
        if (s_dbg_mouse_saved && w && !s_open) SDL_SetWindowRelativeMouseMode(w, true);
        s_dbg_mouse_saved = false;
    }
    fprintf(stderr, "[debug] tool: %s\n", mode == DBG_OFF ? "closed" : mode == DBG_WATCH ? "open, the game has the input" : "open, it has the input");
    update_active();
}

static volatile int s_dbg_report_ask;
/* 1 = the key was taken. Alt+F4 stays the window's */
static int dbg_key(bool press, bool up, SDL_Keymod mod)
{
    if (mod & SDL_KMOD_ALT) return 0;
    if (press && (mod & SDL_KMOD_CTRL)) { s_dbg_report_ask = 1; return 1; }
    if (press) {
        s_dbg_down = now_s(); s_dbg_held = false;
        if (s_open) { if (!vk_overlay_saves_active()) set_open(0); if (s_open) { s_dbg_down = 0; return 1; } }
        if (s_dbg == DBG_OFF) { dbg_set(DBG_WATCH); s_dbg_down = -s_dbg_down; }           /* below 0: this press opened it */
    } else if (up && s_dbg_down != 0) {
        const bool opened = s_dbg_down < 0;
        s_dbg_down = 0;
        if (s_dbg_held) { s_dbg_held = false; dbg_set(DBG_WATCH); }
        else if (!opened) dbg_set(s_dbg == DBG_WATCH ? DBG_USE : DBG_OFF);
    }
    return 1;
}

/* ---- switches: asked for by the window, set by the thread that pumps it (as the settings' own appliers are) ---------------- */
static uint8_t s_sw_ask[PC_SWITCHES_MAX];               /* 1 = off, 2 = on */
static uint8_t s_sw_before[PC_SWITCHES_MAX];            /* on when "all off" was pressed */
static volatile int s_sw_asked;
static void dbg_switch(int i, bool on)
{
    if (i < 0 || i >= PC_SWITCHES_MAX) return;
    __atomic_store_n(&s_sw_ask[i], (uint8_t)(on ? 2 : 1), __ATOMIC_RELAXED);
    __atomic_store_n(&s_sw_asked, 1, __ATOMIC_RELEASE);
}
static void dbg_all(bool on)
{
    pc_switch_view v;
    for (int i = 0; i < pc_switches_count(); i++) {
        if (!pc_switches_get(i, &v) || !v.live) continue;
        if (!on) { if (v.on) { s_sw_before[i] = 1; dbg_switch(i, false); } }
        else if (s_sw_before[i] || v.was) { s_sw_before[i] = 0; if (!v.on) dbg_switch(i, true); }
    }
}

/* ---- the report ---------------------------------------------------------------------------------------------------------- */
struct DbgReport { char dir[1100]; char head[8192]; };
static volatile int s_dbg_saving;
static char s_dbg_saved[160];                           /* what the window says about the last one */
/* the port's folder: where assets/fonts was found, else beside the program */
static void dbg_dir(char* out, size_t n)
{
    std::string d = port_fonts_dir();
    const size_t at = d.rfind("assets/fonts");
    if (at != std::string::npos && !getenv("PS3_FONTS_DIR")) d = d.substr(0, at) + "work/debug-reports";
    else { const char* b = SDL_GetBasePath(); d = std::string(b ? b : "") + "debug-reports"; }
#ifdef _WIN32                                           /* SDL's path is UTF-8, fopen and the picture's writer take the PC's code page */
    wchar_t w[1024]; char a[1100];
    if (MultiByteToWideChar(CP_UTF8, 0, d.c_str(), -1, w, 1024) > 0 && WideCharToMultiByte(CP_ACP, 0, w, -1, a, sizeof a, NULL, NULL) > 0) d = a;
#endif
    snprintf(out, n, "%s", d.c_str());
}
/* an address of code as "the file+where", for whoever has the program's map */
static void dbg_code_name(const void* code, char* out, size_t cap)
{
    if (!cap) return;
    out[0] = 0;
#ifdef _WIN32
    HMODULE m = NULL; char path[512] = "";
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)code, &m) || !m ||
        !GetModuleFileNameA(m, path, sizeof path - 1)) return;
    const char* f = strrchr(path, '\\');
    snprintf(out, cap, "%s+%llX", f ? f + 1 : path, (unsigned long long)((const char*)code - (const char*)m));
#else
    Dl_info d;
    if (!dladdr(code, &d) || !d.dli_fname) return;
    const char* f = strrchr(d.dli_fname, '/');
    snprintf(out, cap, "%s+%llX", f ? f + 1 : d.dli_fname, (unsigned long long)((const char*)code - (const char*)d.dli_fbase));
#endif
}
/* the overlay starts */
static void dbg_attach(void)
{
    pc_dbg_code_name = dbg_code_name;
    char d[1100];
    dbg_dir(d, sizeof d);
    ps3_stopped_dir(d);                                 /* a game that stands still writes there on its own */
    const char* e = getenv("PS3_PC_DEBUG");             /* 1 = watch for freezes from the start, the window closed */
    if (e && e[0] == '1') { s_dbg_away = true; g_pc_debug_on |= 2; }
}
extern "C" void ps3_stopped_mkdir(const char* dir) { mkdirs_for((std::string(dir) + "/x").c_str()); }
static void dbg_scrub_all(char* text)
{
#ifdef _WIN32
    static const char* const kWho[][2] = { { "USERPROFILE", "<home>" }, { "USERNAME", "<user>" }, { "COMPUTERNAME", "<pc>" } };
#else
    static const char* const kWho[][2] = { { "HOME", "<home>" }, { "USER", "<user>" }, { "HOSTNAME", "<pc>" } };
    { char h[128] = ""; if (gethostname(h, sizeof h - 1) == 0) pc_dbg_scrub(text, h, "<pc>"); }
#endif
    for (const auto& k : kWho) pc_dbg_scrub(text, getenv(k[0]), k[1]);
}
static void dbg_report_thread(DbgReport* r)
{
    static std::vector<char> buf(512 * 1024);
    pc_dbg_text t = { buf.data(), buf.size(), 0 };
    buf[0] = 0;
    char name[64] = "report", base[1200];
    const time_t now = time(NULL);
    struct tm tm;
#ifdef _WIN32
    if (localtime_s(&tm, &now) == 0) strftime(name, sizeof name, "%Y-%m-%d_%H-%M-%S", &tm);
#else
    if (localtime_r(&now, &tm)) strftime(name, sizeof name, "%Y-%m-%d_%H-%M-%S", &tm);
#endif
    pc_dbg_put(&t, "inFAMOUS 2 PC port, debug report %s\n%s\n", name, r->head);
    pc_dbg_report_limits(&t);
    pc_dbg_report_switches(&t);
    pc_dbg_report_freezes(&t);
    pc_dbg_report_stats(&t);
    {   /* one look at the world at the next scene; this thread waits for it, 0.4 s at most */
        static pc_dbg_world w;
        const uint32_t was = pc_dbg_world_get(&w, 0) ? w.serial : 0;
        bool have = false;
        __atomic_or_fetch(&g_pc_debug_world, 2, __ATOMIC_ACQ_REL);
        for (int i = 0; i < 40 && !have; i++) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); have = pc_dbg_world_get(&w, 0) && w.serial != was; }
        __atomic_and_fetch(&g_pc_debug_world, ~2, __ATOMIC_ACQ_REL);
        pc_dbg_report_world(&t, have ? &w : NULL);
    }
    dbg_scrub_all(buf.data());
    snprintf(base, sizeof base, "%s/%s", r->dir, name);
    mkdirs_for((std::string(base) + ".txt").c_str());
    const bool shot = vk_debug_shot((std::string(base) + ".png").c_str()) != 0;
    FILE* f = fopen((std::string(base) + ".txt").c_str(), "wb");
    const size_t n = strlen(buf.data());
    const bool ok = f && fwrite(buf.data(), 1, n, f) == n;
    if (f) fclose(f);
    const char* rel = strstr(r->dir, "work/debug-reports") ? "work\\debug-reports" : "debug-reports";
    char say[160];
    if (ok) snprintf(say, sizeof say, "Report saved: %s\\%s.txt%s", rel, name, shot ? " and .png" : " (no picture)");
    else snprintf(say, sizeof say, "Could not write the report into %s", rel);
    memcpy(s_dbg_saved, say, sizeof say);
    notice_for(say, 8.0);
    fprintf(stderr, "[debug] %s\n", say);
    delete r;
    __atomic_store_n(&s_dbg_saving, 0, __ATOMIC_RELEASE);
}
static void dbg_report_start(void)
{
    if (__atomic_exchange_n(&s_dbg_saving, 1, __ATOMIC_ACQ_REL)) return;
    DbgReport* r = new DbgReport();
    dbg_dir(r->dir, sizeof r->dir);
    pc_dbg_text t = { r->head, sizeof r->head, 0 };
    const ImVec2 px = s_imgui_ready ? ImGui::GetIO().DisplaySize : ImVec2(0, 0);
    pc_dbg_put(&t, "graphics card: %s\nprocessor: %d cores, %d threads; memory: %d MB\npicture: %ux%u drawn, window %.0fx%.0f, screen %d Hz\n",
               s_gpu_name[0] ? s_gpu_name : "not known", ps3_host_cores(), (int)std::thread::hardware_concurrency(), SDL_GetSystemRAM(),
               s_vk.render_width, s_vk.render_height, px.x, px.y, s_refresh_hz);
    if (g_pc_debug_time_now == PC_TIME_QUARTER || g_pc_debug_time_now == PC_TIME_STOP) pc_dbg_put(&t, "The game's time was %s with this tool when the report was made.\n", g_pc_debug_time_now == PC_TIME_STOP ? "stopped" : "at a quarter of its speed");
    if (ps3_stopped_seen()) pc_dbg_put(&t, "The game stood still for 3 seconds or more in this run: see stopped.txt beside this file.\n");
    pc_dbg_put(&t, "\n== Settings that are set\n");
    auto one = [&t](const char* k) {
        const char* v = getenv(k);
        if (v && *v) pc_dbg_put(&t, "  %s=%s\n", k, strpbrk(v, "/\\") ? "<a path>" : v);
    };
    for (int i = 0; i < V_N; i++) one(kVar[i]);
    for (int i = 0; i < LOWEND_N; i++) if (var_index(kLowEnd[i].var) < 0) one(kLowEnd[i].var);
    for (int i = 0; i < s_n_extra; i++) if (var_index(s_extra[i][0]) < 0 && le_index(s_extra[i][0]) < 0) one(s_extra[i][0]);
    try { std::thread(dbg_report_thread, r).detach(); }
    catch (...) { delete r; __atomic_store_n(&s_dbg_saving, 0, __ATOMIC_RELEASE); notice_for("Could not save the report", 4.0); }
}

/* the thread that pumps the window's events, once a pump */
static void dbg_poll(double now)
{
    if (s_dbg_down > 0 && !s_dbg_held && now - s_dbg_down > 0.35 && s_dbg == DBG_WATCH) { s_dbg_held = true; dbg_set(DBG_USE); }
    if (s_dbg_down < 0 && !s_dbg_held && now + s_dbg_down > 0.35 && s_dbg == DBG_WATCH) { s_dbg_held = true; dbg_set(DBG_USE); }
    const int look = s_dbg != DBG_OFF && !s_open && s_dbg_page == DP_WORLD;      /* the main thread copies only while the page is shown */
    if (look != (g_pc_debug_world & 1)) { if (look) __atomic_or_fetch(&g_pc_debug_world, 1, __ATOMIC_ACQ_REL); else __atomic_and_fetch(&g_pc_debug_world, ~1, __ATOMIC_ACQ_REL); }
    if (__builtin_expect(s_sw_asked, 0)) {
        __atomic_store_n(&s_sw_asked, 0, __ATOMIC_RELAXED);
        for (int i = 0; i < pc_switches_count() && i < PC_SWITCHES_MAX; i++) {
            const int a = __atomic_exchange_n(&s_sw_ask[i], (uint8_t)0, __ATOMIC_ACQ_REL);
            pc_switch_view v;
            if (!a || !pc_switches_get(i, &v) || !v.live) continue;
            pc_switch_set(i, a == 2);
            fprintf(stderr, "[debug] %s %s\n", v.env, a == 2 ? "on" : "off");
        }
    }
    if (__builtin_expect(s_dbg_report_ask, 0)) { s_dbg_report_ask = 0; dbg_report_start(); }
}

/* ---- the pages ----------------------------------------------------------------------------------------------------------- */
static void dim(const char* fmt, ...) IM_FMTARGS(1);
static void dim(const char* fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim);
    ImGui::TextWrappedV(fmt, ap);
    ImGui::PopStyleColor();
    va_end(ap);
}
static const ImVec4 kDbgOk(0.45f, 0.90f, 0.45f, 1.0f), kDbgBad(1.0f, 0.42f, 0.36f, 1.0f);

/* one bar: a part of the frame */
static void dbg_bar(const char* label, float ms, float frame, bool known, bool busy)
{
    const VkOvTheme& th = vk_ov_theme();
    ImGui::TableNextRow();
    ImGui::TableNextColumn(); ImGui::TextUnformatted(label);
    ImGui::TableNextColumn();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = S(9), y = p.y + (ImGui::GetTextLineHeight() - h) * 0.5f;
    const float part = known && frame > 0.0f ? ms / frame : 0.0f, k = part < 0.0f ? 0.0f : part > 1.0f ? 1.0f : part;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w, y + h), IM_COL32(255, 255, 255, 18), S(3));
    if (k > 0.004f) dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w * k, y + h), busy ? vk_ov_u32(k > 0.8f ? th.warn : th.accent, 0.9f) : IM_COL32(150, 160, 175, 130), S(3));
    ImGui::Dummy(ImVec2(1, ImGui::GetTextLineHeight()));
    ImGui::TableNextColumn();
    if (known) ImGui::Text("%5.1f ms", ms); else ImGui::TextDisabled("not measured");
}

/* the counters, looked at four times a second: numbers one can read */
struct DbgRow { pc_stat_view v; bool peak; };
static DbgRow s_dbg_row[PC_STATS_MAX];
static int    s_dbg_rows, s_dbg_pick = -1;
static double s_dbg_rows_t;
static void dbg_rows(double now)
{
    if (now - s_dbg_rows_t < 0.25 && s_dbg_rows == pc_stats_count()) return;
    s_dbg_rows_t = now;
    s_dbg_rows = pc_stats_count();
    static float h[PC_STATS_WINDOW];
    for (int i = 0; i < s_dbg_rows; i++) {
        DbgRow& r = s_dbg_row[i];
        r.peak = false;
        if (!pc_stats_get(i, &r.v) || r.v.kind == PC_STAT_LEVEL || !(r.v.worst > 1.5 * r.v.avg) || r.v.worst - r.v.avg < (r.v.kind == PC_STAT_US ? 500.0 : 8.0)) continue;
        const int n = pc_stats_history(i, h, PC_STATS_WINDOW);      /* its worst frame was one of the last 30 */
        for (int k = n > 30 ? n - 30 : 0; k < n; k++) if (h[k] >= (float)r.v.worst) r.peak = true;
    }
}
static void dbg_num(double v, int kind)
{
    if (kind == PC_STAT_US) ImGui::Text("%.2f ms", v / 1000.0);
    else if (v >= 1.0e6) ImGui::Text("%.2f M", v / 1.0e6);
    else if (v >= 1.0e4) ImGui::Text("%.1f k", v / 1.0e3);
    else if (v > 0.0 && v < 10.0 && v != floor(v)) ImGui::Text("%.1f", v);
    else ImGui::Text("%.0f", v);
}
static void dbg_overview(double now)
{
    static pc_dbg_frame f[PC_DBG_WINDOW];
    static pc_dbg_limit l;
    static double t_l;
    static int nf;
    if (now - t_l > 0.25) { t_l = now; nf = pc_dbg_frames(f, PC_DBG_WINDOW); pc_dbg_limits(f, nf, &l); }
    const VkOvTheme& th = vk_ov_theme();
    ImGui::TextDisabled("What limits the frame rate now");
    ImGui::PushFont(vk_ov_theme_bold(), 21.0f);
    ImGui::TextColored(l.what == PC_LIM_CAP || l.what == PC_LIM_SCREEN ? kDbgOk : l.what == PC_LIM_UNKNOWN ? th.text_dim : th.warn, "%s", pc_dbg_limit_name(l.what));
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (l.ms > 0.0f) ImGui::TextDisabled("%.0f fps, %.1f ms a frame", 1000.0f / l.ms, l.ms);
    dim("%s", pc_dbg_limit_help(l.what));
    if (ImGui::BeginTable("##parts", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings)) {
        ImGui::TableSetupColumn("##a", ImGuiTableColumnFlags_WidthFixed, S(170));
        ImGui::TableSetupColumn("##b", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##c", ImGuiTableColumnFlags_WidthFixed, S(86));
        dbg_bar("Main thread (game)", l.main_ms, l.ms, nf >= 8, true);
        dbg_bar("Draw thread", l.draw_ms, l.ms, nf >= 8, true);
        dbg_bar("Graphics card", l.gpu_ms, l.ms, l.gpu_ms > 0.0f, true);
        dbg_bar("Waiting: graphics card", l.gpu_wait_ms, l.ms, nf >= 8, false);
        dbg_bar("Waiting: frame cap", l.cap_ms, l.ms, nf >= 8, false);
        dbg_bar("Waiting: screen", l.screen_ms, l.ms, nf >= 8, false);
        ImGui::EndTable();
    }
    vk_ov_heading("Work in a frame");
    dbg_rows(now);
    if (!s_dbg_rows) { dim("No system reports its work in this build yet."); return; }
    const float low = s_dbg_pick >= 0 ? S(96) : 0.0f;
    ImGui::BeginChild("##rows", ImVec2(0, ImGui::GetContentRegionAvail().y - low), 0, 0);
    static uint8_t done[PC_STATS_MAX];
    memset(done, 0, sizeof done);
    for (int i = 0; i < s_dbg_rows; i++) {
        if (done[i]) continue;
        const char* g = s_dbg_row[i].v.group;
        int n = 0, peaks = 0, top = -1;
        for (int j = i; j < s_dbg_rows; j++) if (!strcmp(s_dbg_row[j].v.group, g)) { done[j] = 1; n++; if (s_dbg_row[j].peak) { peaks++; if (top < 0) top = j; } }
        char head[200];
        snprintf(head, sizeof head, "%s  (%d)###g%s", g, n, g);
        if (peaks) ImGui::PushStyleColor(ImGuiCol_Text, th.warn);
        const bool open = ImGui::TreeNodeEx(head, ImGuiTreeNodeFlags_SpanAvailWidth);
        if (peaks) { ImGui::PopStyleColor(); if (!open) { ImGui::SameLine(); ImGui::TextDisabled("now at its worst: %s", s_dbg_row[top].v.name); } }
        if (!open) continue;
        if (ImGui::BeginTable("##t", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_NoSavedSettings)) {
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("now", ImGuiTableColumnFlags_WidthFixed, S(74));
            ImGui::TableSetupColumn("average", ImGuiTableColumnFlags_WidthFixed, S(74));
            ImGui::TableSetupColumn("worst", ImGuiTableColumnFlags_WidthFixed, S(74));
            ImGui::TableHeadersRow();
            for (int j = i; j < s_dbg_rows; j++) {
                const DbgRow& r = s_dbg_row[j];
                if (strcmp(r.v.group, g)) continue;
                ImGui::PushID(j);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (r.peak) ImGui::PushStyleColor(ImGuiCol_Text, th.warn);
                if (ImGui::Selectable(r.v.name, s_dbg_pick == j, ImGuiSelectableFlags_SpanAllColumns)) s_dbg_pick = s_dbg_pick == j ? -1 : j;
                ImGui::SetItemTooltip("%s", r.v.what);
                ImGui::TableNextColumn(); dbg_num(r.v.last, r.v.kind);
                ImGui::TableNextColumn(); dbg_num(r.v.avg, r.v.kind);
                ImGui::TableNextColumn(); dbg_num(r.v.worst, r.v.kind);
                if (r.peak) ImGui::PopStyleColor();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::TreePop();
    }
    ImGui::EndChild();
    if (s_dbg_pick >= 0 && s_dbg_pick < s_dbg_rows) {
        const DbgRow& r = s_dbg_row[s_dbg_pick];
        static float h[PC_STATS_WINDOW];
        const int n = pc_stats_history(s_dbg_pick, h, PC_STATS_WINDOW);
        ImGui::Text("%s: %s", r.v.group, r.v.name);
        ImGui::SameLine();
        ImGui::TextDisabled("%s", r.v.what);
        ImGui::PlotLines("##pick", h, n, 0, NULL, 0.0f, r.v.worst > 0.0 ? (float)r.v.worst * 1.1f : 1.0f, ImVec2(-1.0f, S(54)));
    }
}

static void dbg_freezes(double now)
{
    static pc_dbg_freeze z[PC_DBG_FREEZES];
    static int n;
    static double t;
    if (now - t > 0.25) { t = now; n = pc_dbg_freezes(z, PC_DBG_FREEZES); }
    dim("Frames that took over 50 ms and much longer than the others, newest first, and what was going on in them.");
    bool away = s_dbg_away;
    if (ImGui::Checkbox("Keep watching while this window is closed", &away)) { s_dbg_away = away; g_pc_debug_on = 1 | (away ? 2 : 0); }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) { pc_dbg_freezes_clear(); n = 0; }
    ImGui::Spacing();
    if (!n) { ImGui::TextColored(kDbgOk, "No freeze so far."); return; }
    ImGui::BeginChild("##z");
    for (int i = 0; i < n; i++) {
        char when[16] = "", line[256];
        const time_t c = (time_t)z[i].clock;
        struct tm tm;
#ifdef _WIN32
        if (localtime_s(&tm, &c) == 0) strftime(when, sizeof when, "%H:%M:%S", &tm);
#else
        if (localtime_r(&c, &tm)) strftime(when, sizeof when, "%H:%M:%S", &tm);
#endif
        ImGui::PushFont(vk_ov_theme_bold(), 0.0f);
        ImGui::TextColored(z[i].f.ms >= 150.0f ? kDbgBad : vk_ov_theme().warn, "%.0f ms", z[i].f.ms);
        ImGui::PopFont();
        ImGui::SameLine(S(84));
        ImGui::Text("%s", when);
        ImGui::SameLine();
        ImGui::TextDisabled("usually %.1f ms", z[i].usual_ms);
        ImGui::Indent(S(84));
        for (int k = 0; pc_dbg_freeze_line(&z[i], k, line, sizeof line); k++) ImGui::TextWrapped("%s", line);
        ImGui::Unindent(S(84));
        ImGui::Spacing();
    }
    ImGui::EndChild();
}

static void dbg_switches(void)
{
    const int n = pc_switches_count();
    const VkOvTheme& th = vk_ov_theme();
    dim("Parts of the PC version, on or off, to compare by eye. Nothing here is saved: the next start has them all back.");
    int live = 0, on = 0;
    pc_switch_view v, w;
    for (int i = 0; i < n; i++) if (pc_switches_get(i, &v) && v.live) { live++; on += v.on != 0; }
    if (!n) { dim("No system has a switch here in this build yet."); return; }
    ImGui::BeginDisabled(!live);
    if (ImGui::Button("All of them off")) dbg_all(false);
    ImGui::SameLine();
    if (ImGui::Button("All of them on")) dbg_all(true);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("%d of %d on", on, live);
    ImGui::BeginChild("##sw");
    static uint8_t done[PC_SWITCHES_MAX];
    memset(done, 0, sizeof done);
    for (int i = 0; i < n; i++) {
        if (done[i] || !pc_switches_get(i, &v)) continue;
        vk_ov_heading(v.group[0] ? v.group : "Other");
        for (int j = i; j < n; j++) {
            if (done[j] || !pc_switches_get(j, &w) || strcmp(w.group, v.group)) continue;
            done[j] = 1;
            ImGui::PushID(j);
            bool b = w.on != 0;
            ImGui::BeginDisabled(!w.live);
            if (ImGui::Checkbox("##b", &b)) dbg_switch(j, b);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            if (w.on != w.was) ImGui::PushStyleColor(ImGuiCol_Text, th.warn);
            ImGui::TextUnformatted(w.what);
            if (w.on != w.was) ImGui::PopStyleColor();
            ImGui::SetItemTooltip(w.live ? "%s" : "%s\nIt is read once, when the game starts: set %s=%s before the start.", w.env, w.env, w.on ? "0" : "1");
            if (!w.live) { ImGui::SameLine(); ImGui::TextDisabled("at the next start"); }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

/* ---- the world ---------------------------------------------------------------------------------------------------------------- */
static pc_dbg_world s_world;
static int  s_world_have, s_world_filter, s_world_mid = -1;
static bool s_world_boxes = true, s_world_names = true;
static uint32_t s_world_keep;                           /* the card stays with this object */
static ImU32 tier_col(int t, int a)
{
    static const ImU32 k[4] = { IM_COL32(255, 108, 86, 0), IM_COL32(244, 206, 84, 0), IM_COL32(112, 218, 122, 0), IM_COL32(120, 166, 255, 0) };
    return (k[t & 3] & 0x00FFFFFFu) | (ImU32)a << IM_COL32_A_SHIFT;
}
static const char* plain_name(const pc_dbg_thing* t) { return !t->name[0] ? "?" : t->name[0] == 'C' && t->name[1] ? t->name + 1 : t->name; }
/* boxes over the picture, behind every window */
static void dbg_world_boxes(void)
{
    const ImVec2 px = ImGui::GetIO().DisplaySize;
    float part[4];
    vk_debug_picture(part);
    const float x0 = part[0] * px.x, y0 = part[1] * px.y, w = (part[2] - part[0]) * px.x, h = (part[3] - part[1]) * px.y;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    dl->PushClipRect(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), true);
    int names = 0;
    for (int i = 0; i < s_world.n; i++) if (pc_dbg_shown(&s_world.t[i], s_world_filter)) names++;
    names = names < 40 ? names : 40;                    /* the nearest have their names, or nothing could be read */
    ImFont* font = ImGui::GetFont();
    const float size = S(12);
    for (int i = s_world.n - 1, left = 0; i >= 0; i--) {        /* the nearest last: on top */
        const pc_dbg_thing& t = s_world.t[i];
        float r[4], z;
        if (!pc_dbg_shown(&t, s_world_filter) || !pc_dbg_box(&s_world.cam, t.at, t.half, t.below, t.above, r, &z)) continue;
        const bool mid = i == s_world_mid;
        const int a = mid ? 255 : z < 3000.0f ? 210 : z < 8000.0f ? 150 : 100;
        const ImVec2 p(x0 + r[0] * w, y0 + r[1] * h), q(x0 + r[2] * w, y0 + r[3] * h);
        dl->AddRect(p, q, tier_col(t.tier, a), S(2), 0, S(mid ? 2.5f : 1.25f));
        left = 0; for (int k = 0; k < i && left <= names; k++) left += pc_dbg_shown(&s_world.t[k], s_world_filter);
        if (!s_world_names || (!mid && left >= names)) continue;
        char s[64]; snprintf(s, sizeof s, "%s %.0f m", plain_name(&t), t.dist / 100.0f);
        const ImVec2 e = font->CalcTextSizeA(size, FLT_MAX, 0.0f, s);
        const ImVec2 at((p.x + q.x - e.x) * 0.5f, p.y - e.y - S(1));
        dl->AddRectFilled(ImVec2(at.x - S(3), at.y), ImVec2(at.x + e.x + S(3), at.y + e.y), IM_COL32(10, 12, 16, a * 2 / 3), S(2));
        dl->AddText(font, size, at, tier_col(t.tier, a), s);
    }
    dl->PopClipRect();
}
static void card_row(const char* what, const char* fmt, ...) IM_FMTARGS(2);
static void card_row(const char* what, const char* fmt, ...)
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn(); ImGui::TextDisabled("%s", what);
    ImGui::TableNextColumn();
    va_list ap; va_start(ap, fmt); ImGui::TextWrappedV(fmt, ap); va_end(ap);
}
static void dbg_card(const pc_dbg_thing& t)
{
    char s[240];
    ImGui::PushFont(vk_ov_theme_bold(), 17.0f);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tier_col(t.tier, 255)), "%s", plain_name(&t));
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextDisabled("%s, %.1f m away", pc_dbg_kind_name(t.kind, 0), t.dist / 100.0f);
    if (!ImGui::BeginTable("##card", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings)) return;
    ImGui::TableSetupColumn("##a", ImGuiTableColumnFlags_WidthFixed, S(96));
    ImGui::TableSetupColumn("##b", ImGuiTableColumnFlags_WidthStretch);
    card_row("Updated", "%s", pc_dbg_tier_name(t.tier));
    pc_dbg_why_text(&t, s, sizeof s);
    card_row("Why", "%s", s);
    card_row("Last update", t.every > 1 ? "%.0f ms ago, every %u frames" : "%.0f ms ago, every frame", t.since * 1000.0f, t.every);
    pc_dbg_drawn_text(&t, s, sizeof s);
    card_row("Smoothed", "%s", s);
    card_row("Physics", "%s", pc_dbg_body_text(t.body));
    card_row("Speed", "%.1f m/s", t.speed / 100.0f);
    if (t.lead) card_row("Together with", "%08X", t.lead);
    card_row("Address", "%08X   class %s (%d), table %08X", t.key, t.name[0] ? t.name : "not known", t.cls, t.vtable);
    ImGui::EndTable();
}
static void dbg_world(void)
{
    const VkOvTheme& th = vk_ov_theme();
    const pc_dbg_world& w = s_world;
    dim("How often each object of the world is updated. Boxes are a rough size.");
    if (!s_world_have) { dim("Nothing to show: no scene is drawn now."); return; }
    if (!w.clock) { ImGui::TextColored(th.warn, "The world clock is off: everything is updated in every frame."); return; }
    if (ImGui::BeginTable("##tiers", 5, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings)) {
        static const char* const kHead[4] = { "every frame", "30 a second", "15 a second", "out of view" };
        ImGui::TableSetupColumn("##k", ImGuiTableColumnFlags_WidthStretch);
        for (const char* k : kHead) ImGui::TableSetupColumn(k, ImGuiTableColumnFlags_WidthFixed, S(88));
        ImGui::TableNextRow(); ImGui::TableNextColumn();
        for (int t = 0; t < 4; t++) { ImGui::TableNextColumn(); ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tier_col(t, 255)), "%s", kHead[t]); }
        for (int k = 0; k < PCW_KINDS; k++) {
            ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::TextUnformatted(pc_dbg_kind_name(k, 1));
            for (int t = 0; t < 4; t++) { ImGui::TableNextColumn(); if (w.tiers[k][t]) ImGui::Text("%u", w.tiers[k][t]); else ImGui::TextDisabled("0"); }
        }
        ImGui::EndTable();
    }
    vk_ov_heading("Why some are updated in every frame");
    int lines = 0;
    for (int k = 0; k < PCW_KINDS; k++) {
        uint32_t n, all = 0;
        for (int t = 0; t < 4; t++) all += w.tiers[k][t];
        for (int i = 0, y; i < 3 && (y = pc_dbg_top_why(&w, k, i, &n)) >= 0; i++, lines++) {
            const bool odd = y == 4 && n >= 10 && n * 3 > all;     /* events keep a third of them awake: something raises too many */
            if (odd) ImGui::PushStyleColor(ImGuiCol_Text, th.warn);
            ImGui::Text("%u %s: %s", n, n == 1 ? pc_dbg_kind_name(k, 0) : k == PCW_PERSON ? "people" : k == PCW_CAR ? "cars" : "things", pc_dbg_why_short(y));
            if (odd) ImGui::PopStyleColor();
        }
    }
    if (!lines) ImGui::TextDisabled("none is");
    int top = -1;
    for (int i = 0; i < PCW_BYS; i++) if (w.by[i] && (top < 0 || w.by[i] > w.by[top])) top = i;
    if (top >= 0) {
        char by[128];
        pc_dbg_by_text(top == 0 ? PCW_BY_CALL : top == 1 ? PCW_BY_HEALTH : top - 2, NULL, by, sizeof by);
        ImGui::TextDisabled("What happened most: %s (%u of them)", by, w.by[top]);
    }
    vk_ov_heading("On the picture");
    ImGui::Checkbox("Boxes", &s_world_boxes);
    ImGui::SameLine(); ImGui::BeginDisabled(!s_world_boxes); ImGui::Checkbox("Names", &s_world_names); ImGui::EndDisabled();
    ImGui::SameLine(0, S(16));
    static const char* const kShow[PCW_SHOW_N] = { "All", "People", "Things", "Every frame" };
    for (int i = 0; i < PCW_SHOW_N; i++) { if (i) ImGui::SameLine(); if (ImGui::RadioButton(kShow[i], s_world_filter == i)) s_world_filter = i; }
    int at = s_world_mid;
    if (s_world_keep) { at = -1; for (int i = 0; i < w.n; i++) if (w.t[i].key == s_world_keep) at = i; }
    vk_ov_heading(s_world_keep ? "The one that is kept" : "In the middle of the screen");
    if (at >= 0) dbg_card(w.t[at]); else dim(s_world_keep ? "It is gone, or no longer among the nearest." : "Nothing the world clock knows. Cole himself is not on it.");
    if (at >= 0 || s_world_keep) if (ImGui::Button(s_world_keep ? "Let it go" : "Keep this one here")) s_world_keep = s_world_keep || at < 0 ? 0 : w.t[at].key;
    ImGui::TextDisabled("%d objects. This page costs the game %.2f ms a frame while it is open.", w.total, w.cost_us / 1000.0f);
}

static void dbg_draw(double now)
{
    if (s_dbg_page == DP_WORLD) {
        s_world_have = pc_dbg_world_for_picture(&s_world);
        s_world_mid = s_world_have ? pc_dbg_middle(&s_world, s_world_filter) : -1;
        if (s_world_have && s_world.clock && s_world_boxes) dbg_world_boxes();
    }
    const ImGuiIO& io = ImGui::GetIO();
    const bool use = s_dbg == DBG_USE;
    const float pad = S(10), w = S(500) < io.DisplaySize.x * 0.6f ? S(500) : io.DisplaySize.x * 0.6f;
    const bool left = s_hud && (s_hud_corner & 1);      /* not over the F1 HUD */
    ImGui::SetNextWindowPos(ImVec2(left ? pad : io.DisplaySize.x - pad, pad), ImGuiCond_Always, ImVec2(left ? 0.0f : 1.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(w, io.DisplaySize.y - 2.0f * pad), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(use ? 0.94f : 0.72f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(14), S(10)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(8), S(5)));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(9), S(4)));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(S(5), S(2)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);                    /* an empty box is seen */
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.16f));
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                          ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    if (!use) fl |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("##debugtool", NULL, fl)) {
        ImGui::PushFont(NULL, 15.0f);
        ImGui::PushFont(vk_ov_theme_bold(), 18.0f);
        ImGui::TextUnformatted("Debug tool");
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", s_dbg_held ? "let F4 go: back to the game" : use ? "F4: close   Esc: back to the game" : "F4: use the mouse here   hold F4: for a moment");
        const float foot = 2.0f * ImGui::GetFrameHeightWithSpacing() + S(4);
        if (ImGui::BeginTabBar("##pages", ImGuiTabBarFlags_NoTooltip)) {
            for (int p = 0; p < DP_N; p++) {
                if (ImGui::BeginTabItem(kDbgPage[p], NULL, s_dbg_page_want == p ? ImGuiTabItemFlags_SetSelected : 0)) {
                    if (s_dbg_page_want < 0 || s_dbg_page_want == p) { s_dbg_page = p; s_dbg_page_want = -1; }
                    ImGui::BeginChild("##page", ImVec2(0, ImGui::GetContentRegionAvail().y - foot));
                    switch (p) {
                    case DP_OVERVIEW: dbg_overview(now); break;
                    case DP_FREEZES:  dbg_freezes(now); break;
                    case DP_WORLD:    dbg_world(); break;
                    default:          dbg_switches(); break;
                    }
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
        ImGui::Separator();
        ImGui::AlignTextToFramePadding();
        const int time_now = g_pc_debug_time_now;
        if (time_now == PC_TIME_NORMAL || time_now == PC_TIME_NOT_KNOWN) ImGui::TextDisabled("Game time"); else ImGui::TextColored(vk_ov_theme().warn, "Game time");
        ImGui::SameLine();
        if (time_now == PC_TIME_NOT_KNOWN) ImGui::TextDisabled("cannot be changed now");
        else {
            static const struct { const char* name; int what; } kTime[] = { { "Normal", PC_TIME_NORMAL }, { "1/4 speed", PC_TIME_QUARTER }, { "Stop", PC_TIME_STOP } };
            for (const auto& k : kTime) { if (ImGui::RadioButton(k.name, g_pc_debug_time == k.what)) g_pc_debug_time = k.what; ImGui::SameLine(); }
            ImGui::BeginDisabled(g_pc_debug_time != PC_TIME_STOP);
            if (ImGui::Button("One frame") && g_pc_debug_time_steps < 10) __atomic_add_fetch(&g_pc_debug_time_steps, 1, __ATOMIC_ACQ_REL);
            ImGui::EndDisabled();
        }
        ImGui::BeginDisabled(s_dbg_saving != 0);
        if (ImGui::Button("Save a report (Ctrl+F4)")) s_dbg_report_ask = 1;
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", s_dbg_saving ? "Saving..." : s_dbg_saved);
        ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(5);
}

/* the controller while the tool has the input: L1/R1 the pages, Circle back to the game */
static void dbg_pad(uint16_t pressed)
{
    if (pressed & PAD_L1) s_dbg_page_want = (s_dbg_page + DP_N - 1) % DP_N;
    if (pressed & PAD_R1) s_dbg_page_want = (s_dbg_page + 1) % DP_N;
    if (pressed & PAD_CIRCLE) dbg_set(DBG_WATCH);
}
/* the timed script (tests): "debug=watch", "debug=use:switches", "debug=off", "debug=report"; the game's time: "debug=stop", "debug=step",
 * "debug=slow", "debug=play" (the tool open) */
static void dbg_script(const char* w)
{
    if (!SDL_strcasecmp(w, "report")) { s_dbg_report_ask = 1; return; }
    if (!SDL_strcasecmp(w, "stop")) { g_pc_debug_time = PC_TIME_STOP; return; }
    if (!SDL_strcasecmp(w, "slow")) { g_pc_debug_time = PC_TIME_QUARTER; return; }
    if (!SDL_strcasecmp(w, "play")) { g_pc_debug_time = PC_TIME_NORMAL; return; }
    if (!SDL_strcasecmp(w, "step")) { __atomic_add_fetch(&g_pc_debug_time_steps, 1, __ATOMIC_ACQ_REL); return; }
    const char* c = strchr(w, ':');
    if (c) for (int p = 0; p < DP_N; p++) if (!SDL_strcasecmp(c + 1, kDbgPage[p])) s_dbg_page_want = p;
    dbg_set(!SDL_strncasecmp(w, "use", 3) ? DBG_USE : !SDL_strncasecmp(w, "watch", 5) ? DBG_WATCH : DBG_OFF);
}
