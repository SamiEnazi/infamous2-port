/* [bench] the benchmark's side of the menu (part of vk_overlay.cpp; the tour itself: libs/game/pc_bench.c, ps3emu/pc_bench.h).
 *
 *   F2 > Quality > Benchmark   start, the last five runs next to each other, what changed, "Copy as text"
 *   while it runs              the station's name and a bar at the top; Circle, Esc or F2 stops it
 *   PS3_BENCH=1                starts by itself after three quiet seconds of play (for scripts); 2 = and quits when it is saved
 *   PS3_BENCH_STEP=0           the camera follows the game's own time instead of 1/60 s a frame (the frames then differ from PC to PC)
 *   PS3_BENCH_DIR              another folder than <port folder>/work/benchmarks
 *   PS3_BENCH_TOUR=<file>      this tour file instead of tour.ini there
 *   PS3_BENCH_SHOTS=<path>     pictures with the camera standing still; the tour may then have up to 24 stations
 *   PS3_BENCH_FLIP=PS3_PC_CITY  with SHOTS: a second picture of each still moment (number + 50) with that live switch the other way round
 *   PS3_BENCH_PARK=<n>         with SHOTS: up to n parked cars in view at every station (inf2_pop.c)
 *   PS3_BENCH_DAY=<time>[,..]  the time of day for the run (several: one a station), put back after it (cheats.cpp)
 *   PS3_BENCH_SKY=<n>[,..]     the level's n-th sky for the run (day, dusk, night: the log names them), put back after it (cheats.cpp)
 *   PS3_BENCH_EMPTY=1          no new people or traffic (cheats.cpp, inf2_pop.c)
 *   PS3_FPSLAB=<fps>           not the tour but the frame-rate lab (ps3emu/pc_fpslab.h): fpslab-<fps>.tsv in the same folder, then quits
 *
 * A result is bench-<date>-<time>.json (tools/bench_compare.py reads it) and the same as .txt. In it: the port, the graphics
 * card, the processor, the picture, the settings. Never a name, a path or the PC's name. Files are read and written by a thread
 * of their own. */

static std::mutex s_bench_lock;               /* the runs and the busy mark (the file thread writes them) */
static pcb_run s_bench_run[PCB_RUNS];         /* oldest first */
static int     s_bench_n, s_bench_part;       /* how many; which part is shown (0 = all of it) */
static bool    s_bench_busy, s_bench_quit, s_bench_over;   /* the files are in use; PS3_BENCH=2; ... and it is over */
static std::string s_bench_said;              /* a refusal, a stop, a problem with a file */
static bool    s_bench_warn;

static const std::string& bench_root(void)    /* the port's folder, ends with "/": the program is <port>/work/port/build/ */
{
    static std::string root;
    static bool done;
    if (done) return root;
    done = true;
    const char* base = SDL_GetBasePath();
    const std::string b = base ? base : "";
    std::string up;
    for (int k = 0; k < 6; k++, up += "../")
        if (SDL_GetPathInfo((b + up + "port-version.txt").c_str(), NULL) || SDL_GetPathInfo((b + up + "assets/fonts").c_str(), NULL)) { root = b + up; return root; }
    root = b;
    return root;
}
static std::string bench_dir(void)            /* ends with "/" */
{
    const char* e = getenv("PS3_BENCH_DIR");
    return e && *e ? std::string(e) + "/" : bench_root() + "work/benchmarks/";
}
static std::string bench_port(void)
{
    std::string v = "a build from source";
    size_t n = 0;
    if (char* t = (char*)SDL_LoadFile((bench_root() + "port-version.txt").c_str(), &n)) {
        t[strcspn(t, "\r\n(")] = 0;             /* "Release v0.6.4 (<zip>)" */
        v = t;
        while (!v.empty() && v.back() == ' ') v.pop_back();
        SDL_free(t);
    }
    return v;
}
static std::string bench_cpu(void)
{
    char s[49] = "";
#if defined(__x86_64__) || defined(_M_X64)
    unsigned r[12] = { 0 };
    unsigned a = 0, b, c, d;
    if (__get_cpuid(0x80000000u, &a, &b, &c, &d) && a >= 0x80000004u)
        for (unsigned k = 0; k < 3; k++) __get_cpuid(0x80000002u + k, &r[4 * k], &r[4 * k + 1], &r[4 * k + 2], &r[4 * k + 3]);
    memcpy(s, r, 48);
#endif
    std::string o;
    for (const char* p = s; *p; p++) if (*p != ' ' || (!o.empty() && o.back() != ' ')) o += *p;
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return sfmt("%s, %d cores, %d threads", o.empty() ? "unknown" : o.c_str(), ps3_host_cores(), SDL_GetNumLogicalCPUCores());
}
static void bench_describe(pcb_run* r)          /* the settings are read now: nothing can change them during the tour */
{
    { const time_t t = time(NULL);
      if (const struct tm* lt = localtime(&t)) strftime(r->when, sizeof r->when, "%Y-%m-%d %H:%M:%S", lt); }
    QpRows q;
    qp_rows(q);
    pc_bench_info(r, "Port", bench_port().c_str());
    pc_bench_info(r, "Graphics card", s_gpu_name[0] ? s_gpu_name : "unknown");
    pc_bench_info(r, "Processor", bench_cpu().c_str());
    pc_bench_info(r, "Memory", sfmt("%.0f GB", (double)SDL_GetSystemRAM() / 1024.0).c_str());
    pc_bench_info(r, "System", SDL_GetPlatform());
    pc_bench_info(r, "Picture", sfmt("%u x %u", s_bench_w, s_bench_h).c_str());
    pc_bench_info(r, "Quality preset", kQualityName[qp_shown(q)]);
    static const struct { const char *label, *env, *none; } k[] = {
        { "3D size", "PS3RECOMP_RENDER_SCALE", "the default" }, { "Dynamic resolution", "PS3_PC_DRS", "the default" },
        { "Upscaler", "PS3RECOMP_UPSCALER", "the default" }, { "Upscaler mode", "PS3RECOMP_UPSCALE_MODE", "the default" },
        { "Frame limit", "PS3RECOMP_FPS_CAP", "none" }, { "Screen sync", "PS3RECOMP_VK_PRESENT", "the default" },
        { "Smooth edges", "PS3RECOMP_AA", "the default" }, { "Detail distance", "PS3RECOMP_DETAIL_DISTANCE", "the default" },
        { "People on the street", "PS3_CROWD_DENSITY", "the default" }, { "Shadow quality", "PS3RECOMP_SHADOW_RES", "the default" },
        { "Ambient occlusion", "PS3RECOMP_SSAO", "the default" }, { "Texture filter", "PS3RECOMP_ANISO", "the default" },
        { "HD textures", "PS3_HDTEX", "off" }, { "Mods", "PS3_GAME_MODS", "the default" } };
    for (const auto& i : k) { const char* e = getenv(i.env); pc_bench_info(r, i.label, e && *e ? e : i.none); }
}

/* the file thread: a new run is written, then the last five are read back */
static void bench_files(pcb_run* fresh)
{
    const std::string dir = bench_dir();
    std::string bad;
    if (fresh) {
        std::vector<char> buf(1 << 18);
        std::string stamp;
        for (const char* p = fresh->when; *p; p++) if (*p >= '0' && *p <= '9') stamp += *p; else if (*p == ' ') stamp += '-';
        SDL_CreateDirectory(dir.c_str());
        const std::string f = dir + "bench-" + stamp;
        int n = pc_bench_json(fresh, buf.data(), buf.size());
        bool ok = n > 0 && SDL_SaveFile((f + ".json").c_str(), buf.data(), (size_t)n);
        n = pc_bench_text(fresh, buf.data(), buf.size());
        ok = n > 0 && SDL_SaveFile((f + ".txt").c_str(), buf.data(), (size_t)n) && ok;
        n = pc_bench_tour_text(buf.data(), buf.size());
        if (n > 0) SDL_SaveFile((dir + "tour_example.ini").c_str(), buf.data(), (size_t)n);
        if (!ok) bad = "The result could not be saved to work\\benchmarks.";
        fprintf(stderr, "[bench] %s work/benchmarks/bench-%s.json\n", ok ? "saved" : "COULD NOT save", stamp.c_str());
    }
    static pcb_run run[PCB_RUNS];
    int got = 0, count = 0;
    std::vector<std::string> names;
    if (char** g = SDL_GlobDirectory(dir.c_str(), "bench-*.json", 0, &count)) {
        for (int i = 0; i < count; i++) names.push_back(g[i]);
        SDL_free(g);
    }
    std::sort(names.begin(), names.end());
    for (size_t i = names.size(); i-- > 0 && got < PCB_RUNS; ) {
        size_t n = 0;
        char* t = (char*)SDL_LoadFile((dir + names[i]).c_str(), &n);
        if (t && n < (1u << 20) && pc_bench_json_read(t, &run[PCB_RUNS - 1 - got])) got++;
        SDL_free(t);
    }
    std::lock_guard<std::mutex> g(s_bench_lock);
    memcpy(s_bench_run, run + (PCB_RUNS - got), sizeof(pcb_run) * (size_t)got);
    s_bench_n = got;
    if (!bad.empty()) { s_bench_said = bad; s_bench_warn = true; }
    s_bench_busy = false;
    delete fresh;
}
static void bench_files_start(pcb_run* fresh)
{
    std::unique_lock<std::mutex> g(s_bench_lock);
    if (s_bench_busy && !fresh) return;
    const bool wait = s_bench_busy;            /* a result is never dropped: it waits for the reading before it */
    s_bench_busy = true;
    std::thread([fresh, wait] { if (wait) std::this_thread::sleep_for(std::chrono::seconds(2)); bench_files(fresh); }).detach();
}
static void bench_opened(void) { bench_files_start(NULL); }      /* the page opens: the folder is read again */
static void bench_say(const char* t, bool warn) { std::lock_guard<std::mutex> g(s_bench_lock); s_bench_said = t; s_bench_warn = warn; }

static void bench_start(int script)
{
    size_t n = 0;
    const char* named = getenv("PS3_BENCH_TOUR");
    const std::string file = named && *named ? std::string(named) : bench_dir() + "tour.ini";
    if (char* t = (char*)SDL_LoadFile(file.c_str(), &n)) {       /* the places, corrected by hand */
        const char* why = NULL;
        const int ok = pc_bench_tour_parse(t, &why);
        SDL_free(t);
        fprintf(stderr, "[bench] %s: %s (%d stations)\n", file.c_str(), ok ? "used" : why, pc_bench_count());
        if (!ok) { bench_say(sfmt("The tour file cannot be used: %s.", why).c_str(), true); s_bench_over = script != 0; return; }
    } else if (named && *named) {
        fprintf(stderr, "[bench] %s: cannot be read\n", file.c_str());
        bench_say("The tour file cannot be read.", true);
        s_bench_over = script != 0;
        return;
    }
    bench_say("", false);
    set_open(0);
    pc_bench_ask(script);
}
static void bench_page(void) { s_tab_want = grp_of_page(1); s_sub_want = SUB_BENCH; s_focus_req = "benchgo"; set_open(1); }

/* [fpslab] the frame-rate lab: asked for by a script only, its text is saved here, then the game quits, whatever came of it */
#ifndef _WIN32
extern char** environ;
#endif
static void fpslab_start(int fps)
{
    const std::string dir = bench_dir();
    const char *why = NULL, *scenes = getenv("PS3_FPSLAB_SCENES"), *quick = getenv("PS3_FPSLAB_FAST");
    const bool fast = fps >= 1000 || (quick && *quick == '1');
    size_t n = 0;
    if (char* t = (char*)SDL_LoadFile((dir + "fpslab.ini").c_str(), &n)) {
        const int ok = pc_fpslab_places(t, &why);
        SDL_free(t);
        fprintf(stderr, "[fpslab] fpslab.ini: %s\n", ok ? "used" : why);
        if (!ok) { ps3_host_quit("PS3_FPSLAB: fpslab.ini cannot be used"); return; }
    }
    pc_fpslab_fast(fast);
    if (!pc_fpslab_ask(fps, scenes, &why)) { fprintf(stderr, "[fpslab] %s\n", why); ps3_host_quit("PS3_FPSLAB: it cannot start"); return; }
    pc_bench_guest_saves(1);
    pc_bench_guest_real(!fast);
    ps3_setting_apply("PS3RECOMP_FPS_CAP", "0");             /* the lab has its own beat; the variable of this run only, nothing is saved */
    fprintf(stderr, "[fpslab] every frame will be 1/%d s, %s; it begins after three quiet seconds of play\n", fps, fast ? "drawn as fast as the PC can" : "in real time");
}
static void fpslab_save(bool over)              /* also after every scene: a run that is ended from outside leaves what it has */
{
    const char* tag = getenv("PS3_FPSLAB_TAG");
    std::string f = sfmt("fpslab-%d", pc_fpslab_asked());
    if (tag && *tag) { f += "-"; for (const char* p = tag; *p; p++) f += isalnum((unsigned char)*p) ? *p : '_'; }
    std::string text((over ? pc_fpslab_text(NULL, 0) : pc_fpslab_so_far(NULL, NULL, 0)) + 1, 0);
    if (over) pc_fpslab_text(&text[0], text.size()); else pc_fpslab_so_far(NULL, &text[0], text.size());
    text.resize(strlen(text.c_str()));
    text += "# port " + bench_port() + "\n";
#ifdef _WIN32
    char** env = _environ;
#else
    char** env = environ;
#endif
    for (; env && *env; env++)                  /* the switches of this run; never a path (a name can be in it) */
        if ((!strncmp(*env, "PS3_", 4) || !strncmp(*env, "PS3RECOMP_", 10)) && !strpbrk(*env, "/\\\r\n")) text += std::string("# switch ") + *env + "\n";
    const std::string dir = bench_dir();
    SDL_CreateDirectory(dir.c_str());
    const std::string part = dir + f + ".part", file = dir + f + ".tsv";
    const bool ok = SDL_SaveFile(part.c_str(), text.data(), text.size()) && SDL_RenamePath(part.c_str(), file.c_str());
    if (over || !ok) fprintf(stderr, "[fpslab] %s work/benchmarks/%s.tsv\n", ok ? "saved" : "COULD NOT save", f.c_str());
}
static bool fpslab_poll(void)                   /* true: this run belongs to the lab */
{
    static bool done;
    if (!pc_fpslab_asked()) return false;
    const char* said = "";
    if (s_open && pc_bench_active()) pc_bench_stop("The menu was opened.");
    if (done) return true;
    if (!pc_fpslab_over(&said)) {
        static int saved;
        int scenes = 0;
        pc_fpslab_so_far(&scenes, NULL, 0);
        if (scenes > saved) { saved = scenes; fpslab_save(false); }      /* (the next one is being made ready: nothing is measured) */
        return true;
    }
    done = true;
    if (*said) fprintf(stderr, "[fpslab] stopped: %s\n", said);
    fpslab_save(true);
    ps3_host_quit("PS3_FPSLAB: the frame-rate lab is over");
    return true;
}

/* PS3_BENCH_FLIP: the live switch of that name goes the other way for the second half of a still moment, and back */
static void bench_flip(const char* name)
{
    static int was;
    const int now = pc_bench_shot_flip();
    if (now == was) return;
    was = now;
    pc_switch_view v;
    for (int i = 0; i < pc_switches_count(); i++)
        if (pc_switches_get(i, &v) && !strcmp(v.env, name)) {
            if (v.live) pc_switch_set(i, !v.on); else fprintf(stderr, "[bench] %s cannot be switched while the game runs\n", name);
            return;
        }
    fprintf(stderr, "[bench] no switch %s\n", name);
}
/* every pump of the window's events */
extern "C" int vk_debug_shot(const char* path);         /* vk_debug_sample.inc */
static void bench_poll(void)
{
    static int last;                              /* 0 nothing, 1 asked for, 2 running */
    static bool first = true;
    if (first) {
        first = false;
        const char* p = getenv("PS3_BENCH_SHOTS");    /* =<path and start of the names>: <it>_<station><number>.png, for a comparison of two runs */
        const char* f = getenv("PS3_BENCH_FLIP");
        if (p && *p) pc_bench_shots(f && *f ? 2 : 1);    /* before the tour file is read: it allows its length */
        const char *e = getenv("PS3_BENCH"), *lab = getenv("PS3_FPSLAB");
        if (lab && *lab && strcmp(lab, "0")) fpslab_start(atoi(lab));          /* (before PS3_BENCH: a script of the tour's can be used) */
        else if (e && (*e == '1' || *e == '2')) { s_bench_quit = *e == '2'; bench_start(1); }
    }
    if (fpslab_poll()) return;
    static const char* const flip = getenv("PS3_BENCH_FLIP");
    if (flip && *flip) bench_flip(flip);
    int sat, sn;
    if (pc_bench_shot_due(&sat, &sn)) {
        char path[560];
        snprintf(path, sizeof path, "%s_%d%02d.png", getenv("PS3_BENCH_SHOTS"), sat, sn);
        if (!vk_debug_shot(path)) fprintf(stderr, "[bench] no picture %d%02d: the last one is not taken yet\n", sat, sn);
    }
    if (pc_bench_ready()) {
        pcb_run* r = new pcb_run;
        pc_bench_take(r);
        bench_describe(r);
        s_bench_part = 0;
        bench_files_start(r);
        bench_page();
        last = 0;
        s_bench_over = true;
        update_active();
        return;
    }
    const int is = pc_bench_active() ? 2 : pc_bench_waiting() ? 1 : 0;
    if (is == 2 && s_open) pc_bench_stop("The menu was opened, so the benchmark stopped.");
    if (is != last) {
        const char* m = pc_bench_message();
        if (!is && *m) { bench_say(m, true); fprintf(stderr, "[bench] %s\n", m); if (!s_open) bench_page(); s_bench_over = true; }
        last = is;
        update_active();
    }
    if (s_bench_quit && s_bench_over) {
        std::lock_guard<std::mutex> g(s_bench_lock);
        if (!s_bench_busy) { s_bench_quit = false; ps3_host_quit("PS3_BENCH=2: the benchmark is over"); }
    }
}
/* a key while it runs: 1 = ours */
static bool bench_key(SDL_Keycode k, bool press)
{
    if (!pc_bench_active() || (k != SDLK_ESCAPE && k != SDLK_F2)) return false;
    if (press) pc_bench_stop("You stopped the benchmark.");
    return true;
}

static void bench_rows(Rows& R)
{
    std::lock_guard<std::mutex> g(s_bench_lock);
    if (!s_bench_said.empty()) mrow_head(R, "#benchsay", s_bench_said, s_bench_warn ? C_AMBER : acc());
    mrow_action(R, "benchgo", "Run the benchmark", "Start", [] { bench_start(0); })
        .d("About two minutes through five places: a street, the view from the cathedral, a fight, a flight, cars. Every PC draws the same "
           "frames, so a slow PC takes longer.")
        .nt("Cole comes back to where he stood. Nothing is saved meanwhile, and nobody can hurt him.").off(s_bench_busy);
    std::vector<std::string> parts;
    parts.push_back("All of it");
    for (int i = 0; i < PCB_STATIONS && pc_bench_tour(i); i++) parts.push_back(pc_bench_tour(i)->name);
    mrow_choice(R, "benchpart", "Show", parts, s_bench_part, [](int i) { s_bench_part = i; }).d("One of the five places, or all of them together.").wh(WH_NONE);
    mrow_action(R, "benchcopy", "Copy as text", "Copy", [] {
        static char t[1 << 16];
        std::lock_guard<std::mutex> g2(s_bench_lock);
        if (s_bench_n && pc_bench_text(&s_bench_run[s_bench_n - 1], t, sizeof t)) vk_overlay_notice(SDL_SetClipboardText(t) ? "The newest result is copied." : "It could not be copied.");
    }).d("The newest result, ready to paste. The files are in the port's folder: work\\benchmarks.")
      .nt("In it: the port, your graphics card, processor and settings. No name and no folder.").wh(WH_NONE).off(!s_bench_n);
}

static std::string bench_num(float v)
{
    return v < 0.0f ? "-" : v >= 999500.0f ? sfmt("%.2f M", (double)v / 1e6) : v >= 9999.5f ? sfmt("%.1f k", (double)v / 1e3)
         : v >= 99.95f ? sfmt("%.0f", (double)v) : sfmt("%.1f", (double)v);
}
/* the last runs next to each other, the newest at the right; under them what is different from the run before. Its height. */
static float bench_table(ImDrawList* dl, ImVec2 a, float w)
{
    std::lock_guard<std::mutex> g(s_bench_lock);
    const float lh = S(18), top = a.y;
    if (!s_bench_n) {
        txt(dl, f_reg(), 14, ImVec2(a.x + S(14), a.y + S(12)), C_MUTED2, s_bench_busy ? "Reading the results..." : "No result yet.");
        return S(40);
    }
    const int part = s_bench_part == 0 ? PCB_STATIONS : s_bench_part - 1, n = s_bench_n;
    const float lw = S(160), cw = (w - lw - S(14)) / PCB_RUNS;
    static float height;                          /* of the last frame: the background is drawn first */
    rect(dl, a, ImVec2(a.x + w, a.y + height), rgba(5, 8, 13, 0.80f), 8);
    float y = a.y + S(8);
    auto cell = [&](int i, const std::string& t, ImU32 c, bool strong) {
        txt_fit(dl, strong ? f_semi() : f_reg(), 13, ImVec2(a.x + lw + cw * (float)i, y), c, t.c_str(), cw - S(6), 1.0f); };
    auto line = [&](const char* label, bool strong, const std::function<std::string(const pcb_run&, const pcb_part&)>& f) {
        txt_fit(dl, f_reg(), 13, ImVec2(a.x + S(14), y), C_LABEL, label, lw - S(18));
        for (int i = 0; i < n; i++)
            cell(i, part < s_bench_run[i].nparts ? f(s_bench_run[i], s_bench_run[i].part[part]) : std::string("-"), i == n - 1 ? C_TEXT : C_MUTED2, strong && i == n - 1);
        y += lh; };
    auto head = [&](const char* t) { txt_spaced(dl, f_semi(), 11, ImVec2(a.x + S(14), y + S(2)), C_MUTED, t, 2); y += lh + S(3); };
    head("HOW FAST");
    y -= lh + S(3);
    for (int i = 0; i < n; i++) {                 /* the day and the time, or the time alone for a run of the same day */
        const char* t = s_bench_run[i].when;
        const bool same = i && !strncmp(t, s_bench_run[i - 1].when, 10);
        cell(i, strlen(t) >= 16 ? (same ? std::string(t + 11, 5) : std::string(t + 5, 11)) : std::string("?"), i == n - 1 ? acc() : C_MUTED, true);
    }
    y += lh + S(3);
    line("Average fps", true, [](const pcb_run&, const pcb_part& p) { return sfmt("%.1f", (double)p.fps); });
    line("1% low", true, [](const pcb_run&, const pcb_part& p) { return sfmt("%.1f", (double)p.low1); });
    line("Longest freeze", false, [](const pcb_run&, const pcb_part& p) { return sfmt("%.0f ms", (double)p.freeze_ms); });
    line("Limited by", false, [](const pcb_run&, const pcb_part& p) { return std::string(pc_bench_limit_name(p.limit)); });
    line("City still loading", false, [](const pcb_run&, const pcb_part& p) { return sfmt("%.0f%%", (double)p.loading); });
    y += S(4);
    head("WORK A FRAME");
    int main_row = 0;
    const char* label;
    for (int k = 0; (label = pc_bench_work(k, NULL, &main_row)) != NULL; k++)
        if (main_row) line(label, false, [k](const pcb_run&, const pcb_part& p) { return bench_num(p.work[k]); });
    if (!s_bench_run[n - 1].fixed_step) { txt(dl, f_reg(), 13, ImVec2(a.x + S(14), y), C_AMBER, "The game's clock could not be held: the frames are not the same as on other PCs."); y += lh; }
    if (n >= 2) {
        static char t[8192];
        const int c = pc_bench_changes(&s_bench_run[n - 2], &s_bench_run[n - 1], part, t, sizeof t);
        y += S(4);
        head("CHANGED SINCE THE RUN BEFORE");
        if (!c) { txt(dl, f_reg(), 13, ImVec2(a.x + S(14), y), C_MUTED2, "Nothing by more than 3%."); y += lh; }
        for (char* p = t; *p; ) {
            char* e = strchr(p, '\n');
            if (e) *e = 0;
            txt_fit(dl, f_reg(), 13, ImVec2(a.x + S(14), y), C_LABEL, p, w - S(28));
            y += lh;
            if (!e) break;
            p = e + 1;
        }
    }
    height = y + S(8) - top;
    return height;
}

/* while it runs: where we are, small and the same on every PC */
static void draw_bench(void)
{
    int measuring = 0;
    float part = 0.0f;
    const int at = pc_bench_station(&measuring, &part);
    const pcb_station* s = pc_bench_tour(at);
    if (!s) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float W = ImGui::GetIO().DisplaySize.x, w = S(340), x = (W - w) * 0.5f, y = S(18);
    rect(dl, ImVec2(x, y), ImVec2(x + w, y + S(62)), rgba(5, 8, 13, 0.72f), 8);
    txt_spaced(dl, f_semi(), 11, ImVec2(x + S(16), y + S(8)), C_MUTED, sfmt("BENCHMARK %d OF %d", at + 1, pc_bench_count()).c_str(), 2);
    txt_fit(dl, f_reg(), 12, ImVec2(x + w - S(156), y + S(8)), C_MUTED2, "Circle or Esc stops", S(140), 1.0f);
    txt_cond(dl, 20, ImVec2(x + S(16), y + S(22)), C_TEXT, s->name);
    if (!measuring) txt_fit(dl, f_reg(), 12, ImVec2(x + w - S(156), y + S(29)), C_MUTED2, "getting ready", S(140), 1.0f);
    rect(dl, ImVec2(x + S(16), y + S(51)), ImVec2(x + w - S(16), y + S(54)), C_TRACK, 2);
    rect(dl, ImVec2(x + S(16), y + S(51)), ImVec2(x + S(16) + (w - S(32)) * part, y + S(54)), acc(), 2);
}
