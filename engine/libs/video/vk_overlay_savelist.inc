/* vk_overlay_savelist.inc -- [saves] the save screen: a list, and beside it what the selected save holds. Included by
 * vk_overlay_saves.cpp, which has the dialog's state, its input and the thread that waits for the answer.
 *
 *   page Saves      "New Save Data", the player's saves (favourites first), the autosave, the quick saves
 *   page Missions   the first save of every mission he has reached (loading only): libs/system/savedata_pc.h keeps them
 * A save's picture and its numbers come from its files as its row comes into view, read by a thread of their own; until
 * then the row shows what PARAM.SFO says. Nothing is shown that the save does not say. */

/* ---- pictures and numbers ------------------------------------------------------------------------------------------ */
enum { PIC_W = PC_SAVESHOT_W, PIC_H = PC_SAVESHOT_H, PIC_TEX = 20, PIC_WAIT = 24 };
struct SdMore {
    std::string dir;
    long long mtime = 0;
    int state = 0;                      /* 1 asked for, 2 read */
    pc_save_info info = {};
    std::vector<unsigned char> px;      /* PIC_W x PIC_H RGBA, until it is in a texture */
    bool has_pic = false;
    int tex = -1;
    unsigned seen = 0;                  /* s_pic_now when its row was last on the screen */
};
static std::mutex              s_more_m;            /* s_know, s_want, s_more_end */
static std::condition_variable s_more_cv;
static std::vector<SdMore*>    s_know;              /* never shrinks while the screen lives; one for each save seen */
static std::vector<SdMore*>    s_want;              /* the newest wish last: it is read first */
static std::thread             s_more_thread;
static bool                    s_more_end;
static const std::string       s_none;
static ImTextureData*          s_pic_tex[PIC_TEX];  /* render thread */
static SdMore*                 s_pic_of[PIC_TEX];
static unsigned                s_pic_used[PIC_TEX], s_pic_now;

static void more_work(void)
{
    std::unique_lock<std::mutex> lk(s_more_m);
    for (;;) {
        s_more_cv.wait(lk, [] { return s_more_end || !s_want.empty(); });
        if (s_more_end) return;
        SdMore* const m = s_want.back();
        s_want.pop_back();
        const std::string dir = m->dir;
        const auto more = s_more;
        lk.unlock();
        pc_save_info info;
        memset(&info, 0, sizeof info);
        unsigned char *jpg = NULL, *rgba = NULL;
        unsigned n = 0, w = 0, h = 0;
        bool dim = false;
        std::vector<unsigned char> px;
        if (dir.empty()) { pc_saveshot_get(&jpg, &n); pc_save_now(&info); }     /* "New Save Data": the game as it is now */
        else if (more) more(dir.c_str(), &jpg, &n, &info);
        if (jpg && n && pc_jpeg_load_mem(jpg, n, &rgba, &w, &h) && w && h) {
            try { px.resize((size_t)PIC_W * PIC_H * 4); } catch (...) { dim = true; }       /* no memory left: no picture */
            for (unsigned y = 0; !dim && y < PIC_H; y++) {          /* ours is of this size; any other one is brought to it */
                const unsigned char* row = rgba + (size_t)(y * h / PIC_H) * w * 4;
                if (w == PIC_W) memcpy(&px[(size_t)y * PIC_W * 4], row, (size_t)PIC_W * 4);
                else for (unsigned x = 0; x < PIC_W; x++) memcpy(&px[((size_t)y * PIC_W + x) * 4], row + (size_t)(x * w / PIC_W) * 4, 4);
            }
        }
        free(rgba);
        free(jpg);
        lk.lock();
        m->info = info;
        m->has_pic = !px.empty();
        m->px.swap(px);
        m->state = 2;
        for (;;) {                                          /* read and gone from the screen before they were shown: only a few are kept */
            int waits = 0;
            SdMore* old = NULL;
            for (SdMore* x : s_know) if (!x->px.empty()) { waits++; if (x != m && (!old || x->seen < old->seen)) old = x; }
            if (waits <= PIC_WAIT || !old) break;
            std::vector<unsigned char>().swap(old->px);     /* (pic_of has it read again) */
        }
    }
}

/* What is known of a row's save; asks for it the first time. NULL = nothing more to know. (s_m held) */
static SdMore* more_of(const SdRow& r)
{
    if (!s_more) return NULL;
    const std::string& dir = r.is_new ? s_none : r.dir;
    const long long mtime = r.is_new ? (long long)s_gen : r.mtime;
    std::lock_guard<std::mutex> g(s_more_m);
    SdMore* m = NULL;
    for (SdMore* x : s_know) if (x->dir == dir && x->mtime == mtime) { m = x; break; }
    if (!m) {
        m = new SdMore();
        m->dir = dir; m->mtime = mtime;
        s_know.push_back(m);
    }
    m->seen = s_pic_now;
    if (!m->state) {
        if (s_want.size() >= PIC_WAIT) { s_want.front()->state = 0; s_want.erase(s_want.begin()); }    /* a list that runs past: its row asks again */
        m->state = 1;
        s_want.push_back(m);
        if (!s_more_thread.joinable()) { s_more_end = false; s_more_thread = std::thread(more_work); }
        s_more_cv.notify_one();
    }
    return m;
}
static const pc_save_info* info_of(SdMore* m)
{
    if (!m) return NULL;
    std::lock_guard<std::mutex> g(s_more_m);
    return m->info.ok ? &m->info : NULL;                    /* (also while its picture is read again) */
}
/* The save's own picture as a texture, NULL = none (yet). The one not shown for the longest gives up its place. */
static ImTextureData* pic_of(SdMore* m)
{
    if (!m) return NULL;
    std::lock_guard<std::mutex> g(s_more_m);
    if (m->state != 2 || !m->has_pic) return NULL;
    if (m->tex < 0) {
        if (m->px.empty()) { m->state = 0; return NULL; }   /* it had one and lost it: read again (more_of asks) */
        int at = 0;
        for (int i = 0; i < PIC_TEX; i++) {
            if (!s_pic_of[i]) { at = i; break; }
            if (s_pic_used[i] < s_pic_used[at]) at = i;
        }
        if (s_pic_of[at] && s_pic_used[at] == s_pic_now) return NULL;   /* all of them are on the screen */
        if (s_pic_of[at]) s_pic_of[at]->tex = -1;
        ImTextureData*& t = s_pic_tex[at];
        const bool fresh = !t;
        if (fresh) { t = new ImTextureData(); t->Create(ImTextureFormat_RGBA32, PIC_W, PIC_H); t->UseColors = true; }
        memcpy(t->Pixels, m->px.data(), m->px.size());
        if (fresh) ImGui::RegisterUserTexture(t);
        else if (t->Status == ImTextureStatus_OK || t->Status == ImTextureStatus_WantUpdates) {
            ImTextureRect all;
            all.x = all.y = 0; all.w = PIC_W; all.h = PIC_H;
            t->Updates.clear(); t->Updates.push_back(all);
            t->UpdateRect = t->UsedRect = all;
            t->SetStatus(ImTextureStatus_WantUpdates);
        }
        std::vector<unsigned char>().swap(m->px);
        s_pic_of[at] = m;
        m->tex = at;
    }
    s_pic_used[m->tex] = s_pic_now;
    return s_pic_tex[m->tex];
}
/* The list closes: what is not read yet is not read now (the game is about to save or load) */
static void more_drop(void)
{
    std::lock_guard<std::mutex> g(s_more_m);
    for (SdMore* m : s_want) m->state = 0;
    s_want.clear();
}
/* After the ImGui context is gone */
static void pics_stop(void)
{
    { std::lock_guard<std::mutex> g(s_more_m); s_more_end = true; s_more_cv.notify_all(); }
    if (s_more_thread.joinable()) s_more_thread.join();
    std::lock_guard<std::mutex> g(s_more_m);
    for (SdMore* m : s_know) delete m;
    s_know.clear(); s_want.clear();
    for (int i = 0; i < PIC_TEX; i++) { delete s_pic_tex[i]; s_pic_tex[i] = NULL; s_pic_of[i] = NULL; s_pic_used[i] = 0; }
}

/* ---- what is shown, in which order ---------------------------------------------------------------------------------- */
enum { PAGE_SAVES, PAGE_MISSIONS };
enum { BY_NEWEST, BY_OLDEST, BY_PROGRESS, BY_PLAYED, BY_NAME, BY_COUNT };
static const char* const kBy[BY_COUNT] = { "Newest first", "Oldest first", "Most progress first", "Longest played first", "By name" };
static int s_page, s_by;
static std::vector<int> s_view;         /* the page's rows: places in s_rows. s_cur is a place in here */
static int  s_menu = -1;                /* the line of the "More" menu, -1 = it is closed */
static bool s_view_old;                 /* page or order changed */
static int  s_place;                    /* where the cursor stood (a new list brings the caller's in s_cur) */
static std::string s_said;              /* a line under the list */

static const std::string& shown_name(const SdRow& r) { return !r.sub.empty() ? r.sub : !r.title.empty() ? r.title : r.dir; }   /* the game's: its mission */
static std::string row_title(const SdRow& r) { return r.side.name[0] ? std::string(r.side.name) : shown_name(r); }

static bool before(int a, int b)
{
    const SdRow &x = s_rows[(size_t)a], &y = s_rows[(size_t)b];
    if (x.is_new != y.is_new) return x.is_new;
    if (x.side.fav != y.side.fav) return x.side.fav > y.side.fav;
    switch (s_by) {
    case BY_OLDEST:   if (x.mtime != y.mtime) return x.mtime < y.mtime; break;
    case BY_PROGRESS: if (x.pct != y.pct) return x.pct > y.pct; break;
    case BY_PLAYED:   if (x.side.play != y.side.play) return x.side.play > y.side.play; break;
    case BY_NAME:     { const int c = row_title(x).compare(row_title(y)); if (c) return c < 0; break; }
    default: break;
    }
    if (x.mtime != y.mtime) return x.mtime > y.mtime;
    return a < b;
}
static bool on_page(const SdRow& r) { return (r.side.kind == PS3_SAVEKIND_MISSION) == (s_page == PAGE_MISSIONS); }
static int missions_n(void) { int n = 0; for (const SdRow& r : s_rows) n += r.side.kind == PS3_SAVEKIND_MISSION; return n; }

/* s_rows is a new list, or the page or the order is another one. `row`: the one the cursor goes to (-1 = stay at the place) */
static void view_make(int row)
{
    s_view.clear();
    for (int i = 0; i < (int)s_rows.size(); i++) if (on_page(s_rows[(size_t)i])) s_view.push_back(i);
    std::stable_sort(s_view.begin(), s_view.end(), before);
    for (int i = 0; row >= 0 && i < (int)s_view.size(); i++) if (s_view[(size_t)i] == row) s_cur = i;
    const int n = (int)s_view.size();
    s_cur = s_cur >= n ? (n ? n - 1 : 0) : s_cur < 0 ? 0 : s_cur;
    s_scroll = true;
}
static const SdRow* cur_row(void) { return s_cur >= 0 && s_cur < (int)s_view.size() ? &s_rows[(size_t)s_view[(size_t)s_cur]] : NULL; }
static void answer_row(int action, const char* text)     /* s_m held */
{
    s_text = text ? text : "";
    answer(action, s_cur >= 0 && s_cur < (int)s_view.size() ? s_view[(size_t)s_cur] : -1);
}

/* ---- the words ---------------------------------------------------------------------------------------------------------- */
static void fmt_played(double secs, bool part, char* out, size_t n)
{
    const int m = (int)(secs / 60.0);
    if (m < 60) snprintf(out, n, part ? "at least %d min" : "%d min", m);
    else snprintf(out, n, part ? "at least %d h %02d min" : "%d h %02d min", m / 60, m % 60);
}
static bool played_of(const SdRow& r, const pc_save_info* in, char* out, size_t n)   /* false: not known ("at least 0 min" says nothing) */
{
    double t = r.side.play;
    bool part = r.side.play_part != 0;
    if (r.is_new) { int p = 0; t = -1.0; ps3_savedata_played(&t, &p); part = p != 0; in = NULL; }   /* what a save made now would say */
    if (in && (t < 0.0 || part) && in->played > t) { t = in->played; part = true; }     /* a save from before: the game's own count */
    if (t < (part ? 60.0 : 0.0)) return false;
    fmt_played(t, part, out, n);
    return true;
}
static void star(ImDrawList* dl, ImVec2 c, float r, ImU32 col)
{
    ImVec2 p[10];
    for (int i = 0; i < 10; i++) {
        const float a = (float)i * 0.62831853f - 1.5707963f, q = i & 1 ? r * 0.42f : r;
        p[i] = ImVec2(c.x + cosf(a) * q, c.y + sinf(a) * q);
    }
    dl->AddConcavePolyFilled(p, 10, col);
}
static void padlock(ImDrawList* dl, ImVec2 c, float r, ImU32 col)
{
    dl->AddRectFilled(ImVec2(c.x - r * 0.75f, c.y - r * 0.1f), ImVec2(c.x + r * 0.75f, c.y + r), col, r * 0.2f);
    dl->PathArcTo(ImVec2(c.x, c.y - r * 0.1f), r * 0.48f, 3.14159265f, 6.2831853f, 12);
    dl->PathStroke(col, 0, r * 0.26f);
}
static float pill(ImDrawList* dl, ImVec2 p, const char* t, float fs, float k, ImU32 col)   /* its width */
{
    ImFont* f = ImGui::GetFont();
    const ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0.0f, t);
    const float w = ts.x + 12.0f * k;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + ts.y + 2.0f * k), col, 4.0f * k);
    dl->AddText(f, fs, ImVec2(p.x + 6.0f * k, p.y + 1.0f * k), col_text(), t);
    return w;
}
static const char* karma_word(int rank)
{
    static const char* const kGood[] = { "Guardian", "Champion", "Hero" };
    static const char* const kEvil[] = { "Thug", "Outlaw", "Infamous" };
    return rank > 0 ? kGood[rank > 3 ? 2 : rank - 1] : rank < 0 ? kEvil[rank < -3 ? 2 : -rank - 1] : "Neutral";
}
static const char* kind_word(const SdRow& r)
{
    return r.side.kind == PS3_SAVEKIND_AUTO ? "Autosave" : r.side.kind == PS3_SAVEKIND_QUICK ? "Quick save" : NULL;
}

/* A picture in its frame: the save's own, else the game's icon in the middle of it */
static void draw_pic(ImDrawList* dl, const SdRow& r, SdMore* m, ImVec2 a, ImVec2 b, float k)
{
    if (ImTextureData* t = pic_of(m)) { dl->AddImageRounded(t->GetTexRef(), a, b, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 4.0f * k); return; }
    dl->AddRectFilled(a, b, IM_COL32(18, 24, 32, 255), 4.0f * k);
    ImTextureData* const t = icon_tex(r.icon);
    if (t && t->Width > 0 && t->Height > 0) {
        const float w = b.x - a.x, h = b.y - a.y, s = w / (float)t->Width < h / (float)t->Height ? w / (float)t->Width : h / (float)t->Height;
        const float iw = (float)t->Width * s, ih = (float)t->Height * s;
        dl->AddImage(t->GetTexRef(), ImVec2(a.x + (w - iw) * 0.5f, a.y + (h - ih) * 0.5f), ImVec2(a.x + (w + iw) * 0.5f, a.y + (h + ih) * 0.5f));
        return;
    }
    dl->AddRect(a, b, vk_ov_u32(vk_ov_theme().accent, 0.35f), 4.0f * k, 0, 1.0f * k);
    if (!r.is_new) return;
    const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);       /* a plus */
    const float q = (b.y - a.y) * 0.22f;
    dl->AddLine(ImVec2(c.x - q, c.y), ImVec2(c.x + q, c.y), col_accent(), 3.0f * k);
    dl->AddLine(ImVec2(c.x, c.y - q), ImVec2(c.x, c.y + q), col_accent(), 3.0f * k);
}

static void draw_row(int i, const SdRow& r, float k, bool live, double now, unsigned* act)
{
    const float pad = 7.0f * k, pic_h = 72.0f * k, pic_w = 128.0f * k, row_h = pic_h + 2.0f * pad;
    ImFont* f = ImGui::GetFont();
    const float fs = ImGui::GetFontSize();
    ImGui::PushID(i);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::InvisibleButton("row", ImVec2(w > 1.0f ? w : 1.0f, row_h));
    const bool hov = ImGui::IsItemHovered();
    if (live && !s_confirm && s_menu < 0 && now - s_open_t >= kGrace) {
        if (ImGui::IsItemClicked(1) && !r.is_new) { s_cur = i; *act |= A_DEL; }
        else if (ImGui::IsItemClicked(0)) { if (s_cur == i) *act |= A_OK; else s_cur = i; }   /* a click on the selected row chooses it */
    }
    if (i == s_cur && s_scroll) { ImGui::SetScrollHereY(0.5f); s_scroll = false; }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + row_h);
    if (!ImGui::IsRectVisible(p0, p1)) { ImGui::PopID(); return; }   /* a long list: only the rows in view are drawn, and read */
    const VkOvTheme& th = vk_ov_theme();
    if (i == s_cur) {                                                  /* lit, with a soft glow round its edge */
        dl->AddRect(ImVec2(p0.x - 2.0f * k, p0.y - 2.0f * k), ImVec2(p1.x + 2.0f * k, p1.y + 2.0f * k), vk_ov_u32(th.accent, 0.28f), 8.0f * k, 0, 3.0f * k);
        dl->AddRectFilled(p0, p1, vk_ov_u32(th.sel_bg), 6.0f * k);
        dl->AddRect(p0, p1, vk_ov_u32(th.accent_hi), 6.0f * k, 0, 2.0f * k);
    } else if (hov) dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, 14), 6.0f * k);
    const ImVec2 i0(p0.x + pad, p0.y + pad), i1(i0.x + pic_w, i0.y + pic_h);
    SdMore* const more = r.is_new ? NULL : more_of(r);
    draw_pic(dl, r, more, i0, i1, k);

    const float big = fs * 1.15f, small = fs * 0.85f, tx = i1.x + 12.0f * k, right = p1.x - pad;
    float ty = i0.y - 1.0f * k, rx = right;
    if (r.is_new) {
        dl->AddText(f, big, ImVec2(tx, i0.y + (pic_h - big - small) * 0.5f - 2.0f * k), col_text(), "New Save Data");
        VkOvNames own(!r.title.empty());
        dl->AddText(f, small, ImVec2(tx, i0.y + (pic_h + big - small) * 0.5f + 2.0f * k), col_dim(), r.title.empty() ? "Make a new save." : r.title.c_str());
        ImGui::PopID();
        return;
    }
    char t[96];
    fmt_time(r.mtime, t, sizeof t);
    if (t[0]) { const float tw = f->CalcTextSizeA(small, FLT_MAX, 0.0f, t).x; dl->AddText(f, small, ImVec2(right - tw, ty + (big - small) * 0.5f), col_dim(), t); rx = right - tw - 10.0f * k; }
    if (r.side.lock) { padlock(dl, ImVec2(rx - 6.0f * k, ty + big * 0.45f), 6.5f * k, col_accent()); rx -= 19.0f * k; }
    if (r.side.fav) { star(dl, ImVec2(rx - 7.0f * k, ty + big * 0.52f), 7.5f * k, IM_COL32(255, 206, 84, 255)); rx -= 21.0f * k; }
    dl->PushClipRect(ImVec2(tx, p0.y), ImVec2(rx - 4.0f * k, p1.y), true);
    { VkOvNames own(true); dl->AddText(f, big, ImVec2(tx, ty), col_text(), row_title(r).c_str()); }     /* [lang] a save's own words stay */
    dl->PopClipRect();
    ty += big + 5.0f * k;
    float x = tx;
    if (const char* kw = kind_word(r)) x += pill(dl, ImVec2(x, ty), kw, small, k, vk_ov_u32(vk_ov_theme().accent_dim)) + 8.0f * k;
    const pc_save_info* const in = info_of(more);
    if (in && in->karma_max > 0.0f && in->karma_rank)
        x += pill(dl, ImVec2(x, ty), karma_word(in->karma_rank), small, k, in->karma_rank > 0 ? IM_COL32(34, 92, 160, 255) : IM_COL32(150, 44, 30, 255)) + 8.0f * k;
    if (r.side.name[0] || r.side.note[0]) {                         /* a name of his own: the mission under it; else the note */
        dl->PushClipRect(ImVec2(x, p0.y), ImVec2(right, p1.y), true);
        VkOvNames own(true);
        dl->AddText(f, small, ImVec2(x, ty + 1.0f * k), col_dim(), r.side.name[0] ? shown_name(r).c_str() : r.side.note);
        dl->PopClipRect();
    }
    ty = i1.y - small - 1.0f * k;
    x = tx;
    if (r.pct >= 0) {                                                 /* how far, as a bar and a number */
        const float bw = 84.0f * k, by = ty + small * 0.5f - 2.0f * k;
        dl->AddRectFilled(ImVec2(x, by), ImVec2(x + bw, by + 5.0f * k), IM_COL32(255, 255, 255, 30), 2.5f * k);
        if (r.pct) dl->AddRectFilled(ImVec2(x, by), ImVec2(x + bw * (float)r.pct / 100.0f, by + 5.0f * k), col_accent(), 2.5f * k);
        snprintf(t, sizeof t, "%d%%", r.pct);
        dl->AddText(f, small, ImVec2(x + bw + 7.0f * k, ty), col_text(), t);
        x += bw + 52.0f * k;
    }
    if (played_of(r, in, t, sizeof t)) dl->AddText(f, small, ImVec2(x, ty), col_dim(), t);
    fmt_size(r.bytes, t, sizeof t);
    dl->AddText(f, small, ImVec2(right - f->CalcTextSizeA(small, FLT_MAX, 0.0f, t).x, ty), col_dim(), t);
    ImGui::PopID();
}

/* ---- beside the list: the selected save ----------------------------------------------------------------------------------- */
static void line_text(const char* label, const char* value)
{
    const float x = ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(value).x;
    ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (x > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(x);
    ImGui::TextUnformatted(value);
}
static void line_of(const char* label, int have, int all, bool left, float k)     /* "15 of 305" and a bar; left: how many are still out there */
{
    if (have < 0) return;
    char v[80];
    if (all <= 0) snprintf(v, sizeof v, "%d", have);
    else if (left && have < all) snprintf(v, sizeof v, "%d of %d (%d left)", have, all, all - have);
    else snprintf(v, sizeof v, "%d of %d", have, all);
    line_text(label, v);
    if (all <= 0) return;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = 4.0f * k, q = have >= all ? 1.0f : (float)have / (float)all;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 255, 255, 26), h * 0.5f);
    if (q > 0.0f) dl->AddRectFilled(p, ImVec2(p.x + w * q, p.y + h), have >= all ? IM_COL32(120, 214, 130, 255) : col_accent(), h * 0.5f);
    ImGui::Dummy(ImVec2(w, h + 2.0f * k));
}
static void draw_details(const SdRow& r, float k)
{
    const float w = ImGui::GetContentRegionAvail().x, h = w * 9.0f / 16.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 4.0f * k));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    SdMore* const m = more_of(r);
    draw_pic(ImGui::GetWindowDrawList(), r, m, p, ImVec2(p.x + w, p.y + h), k);
    ImGui::Dummy(ImVec2(w, h + 2.0f * k));
    char t[96];
    ImGui::PushTextWrapPos(0.0f);
    if (r.is_new) ImGui::TextUnformatted("A new save. You can make as many as you like.");
    else {
        VkOvNames own(true);
        ImGui::PushFont(vk_ov_theme_bold(), ImGui::GetStyle().FontSizeBase * 1.15f);
        ImGui::TextUnformatted(row_title(r).c_str());
        ImGui::PopFont();
        if (r.side.name[0]) { ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim); ImGui::TextUnformatted(shown_name(r).c_str()); ImGui::PopStyleColor(); }
        if (r.side.note[0]) ImGui::TextUnformatted(r.side.note);
    }
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(1.0f, 2.0f * k));
    const pc_save_info* const in = info_of(m);
    if (played_of(r, in, t, sizeof t)) line_text("Time played", t);
    if (!in) {                                       /* what the game itself wrote about it */
        VkOvNames own(true);
        ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim);
        ImGui::PushTextWrapPos(0.0f); ImGui::TextUnformatted(r.detail.c_str()); ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        return;
    }
    if (r.pct >= 0) { snprintf(t, sizeof t, "%d%%", r.pct); line_text("Completed", t); }
    if (in->karma_max > 0.0f) {                      /* evil to the left, good to the right */
        line_text("Karma", karma_word(in->karma_rank));
        const ImVec2 q = ImGui::GetCursorScreenPos();
        const float bh = 6.0f * k, mid = q.x + w * 0.5f;
        float v = in->karma / in->karma_max;
        v = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(q, ImVec2(q.x + w, q.y + bh), IM_COL32(255, 255, 255, 26), bh * 0.5f);
        const float e = mid + v * w * 0.5f;
        dl->AddRectFilled(ImVec2(v < 0.0f ? e : mid, q.y), ImVec2(v < 0.0f ? mid : e, q.y + bh), v < 0.0f ? IM_COL32(232, 72, 48, 255) : IM_COL32(70, 160, 255, 255), bh * 0.5f);
        dl->AddLine(ImVec2(mid, q.y - 2.0f * k), ImVec2(mid, q.y + bh + 2.0f * k), IM_COL32(255, 255, 255, 120), 1.0f * k);
        ImGui::Dummy(ImVec2(w, bh + 3.0f * k));
    }
    if (in->difficulty >= 0) line_text("Difficulty", in->difficulty == 0 ? "Easy" : in->difficulty == 1 ? "Medium" : "Hard");
    if (in->xp_total > 0) { snprintf(t, sizeof t, "%d to spend, %d in all", in->xp, in->xp_total); line_text("XP", t); }
    line_of("Story missions", in->story_done, -1, false, k);     /* (how many there are depends on his choices: not said) */
    line_of("Side missions", in->side_done, in->side_all, false, k);
    line_of("Blast shards", in->shards, in->shards_all, true, k);
    line_of("Dead drops", in->drops, in->drops_all, true, k);
    line_of("Powers", in->powers, in->powers_all, false, k);
    for (int i = 0; i < in->n_stats && i < PC_SAVE_STATS_MAX; i++) {
        if (in->stat[i].kind == 1) snprintf(t, sizeof t, "%.1f km", in->stat[i].value / 1000.0);
        else snprintf(t, sizeof t, "%.0f", in->stat[i].value);
        line_text(in->stat[i].label, t);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim);
    { VkOvNames own(true); ImGui::TextUnformatted(r.dir.c_str()); }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

/* ---- the questions over it --------------------------------------------------------------------------------------------------- */
static void draw_confirm(float k, unsigned* act)
{
    const ImGuiIO& io = ImGui::GetIO();
    const SdRow* r = cur_row();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(480.0f * k, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, vk_ov_theme().panel_hi);
    ImGui::PushStyleColor(ImGuiCol_Border, vk_ov_theme().accent);
    if (ImGui::Begin("##savedlg_confirm", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav |
                                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        ImGui::PushFont(vk_ov_theme_bold(), ImGui::GetStyle().FontSizeBase * 1.2f);
        ImGui::TextUnformatted(s_confirm == 1 ? "Overwrite this save?" : "Delete this save?");
        ImGui::PopFont();
        if (r) {
            char when[40];
            fmt_time(r->mtime, when, sizeof when);
            ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim);
            { VkOvNames own(true); ImGui::TextUnformatted(row_title(*r).c_str()); }
            if (when[0]) ImGui::TextUnformatted(when);
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        ImGui::TextUnformatted(s_confirm == 1 ? "The game saved in it will be replaced." : "It cannot be brought back.");
        ImGui::Spacing();
        const ImVec2 bs(140.0f * k, 0.0f);
        for (int b = 0; b < 2; b++) {   /* Yes, No: the highlighted one is where the pad is */
            const bool hl = (b == 0) == s_yes;
            if (b) ImGui::SameLine();
            if (vk_ov_choice(b == 0 ? "Yes" : "No", hl, bs)) *act |= b == 0 ? A_YES : A_NO;
        }
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim);
        ImGui::TextUnformatted("Left / Right: choose    Cross / Enter: confirm    Circle / Esc: back");
        ImGui::PopStyleColor();
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
}

/* The "More" menu: what can be done with this save. */
enum { M_NAME, M_NOTE, M_FAV, M_LOCK, M_COPY, M_ERASE };
static int menu_lines(const SdRow& r, int out[6])
{
    int n = 0;
    if (s_more && (r.side.kind == PS3_SAVEKIND_OWN || r.side.kind == PS3_SAVEKIND_MISSION)) { out[n++] = M_NAME; out[n++] = M_NOTE; out[n++] = M_FAV; out[n++] = M_LOCK; }
    if (s_more) out[n++] = M_COPY;
    out[n++] = M_ERASE;
    return n;
}
static int draw_more(const SdRow& r, float k)    /* the line that was clicked, -1 = none */
{
    int line[6], hit = -1;
    const int n = menu_lines(r, line);
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(360.0f * k, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, vk_ov_theme().panel_hi);
    ImGui::PushStyleColor(ImGuiCol_Border, vk_ov_theme().accent);
    if (ImGui::Begin("##savedlg_more", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav |
                                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        { VkOvNames own(true); ImGui::PushFont(vk_ov_theme_bold(), ImGui::GetStyle().FontSizeBase * 1.1f); ImGui::TextUnformatted(row_title(r).c_str()); ImGui::PopFont(); }
        ImGui::Spacing();
        for (int i = 0; i < n; i++) {
            const char* t = line[i] == M_NAME ? (r.side.name[0] ? "Change the name" : "Give it a name") : line[i] == M_NOTE ? (r.side.note[0] ? "Change the note" : "Write a note")
                          : line[i] == M_FAV ? (r.side.fav ? "No longer a favourite" : "Favourite") : line[i] == M_LOCK ? (r.side.lock ? "Unlock" : "Lock")
                          : line[i] == M_COPY ? (r.side.kind == PS3_SAVEKIND_OWN ? "Make a copy" : "Keep as a save of my own") : "Delete";
            if (vk_ov_choice(t, i == s_menu, ImVec2(ImGui::GetContentRegionAvail().x, 0.0f))) hit = i;
        }
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim);
        ImGui::PushTextWrapPos(0.0f);
        if (s_menu >= 0 && s_menu < n && line[s_menu] == M_LOCK) ImGui::TextUnformatted("A locked save can't be overwritten or deleted.");
        else if (s_menu >= 0 && s_menu < n && line[s_menu] == M_FAV) ImGui::TextUnformatted("Favourites stand at the top of the list.");
        else ImGui::TextUnformatted("Cross / Enter: choose    Circle / Esc: back");
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    return hit;
}

/* A name or a note: typed on the system's on-screen keyboard (the caller fires its answer without s_m) */
static int s_typing;                    /* PS3_SAVEDLG_NAME or _NOTE */
static void typed(unsigned, int ok, const char* text)
{
    std::lock_guard<std::mutex> g(s_m);
    if (ok && s_waiting && !s_answered && cur_row() && s_typing) answer_row(s_typing, text);
    s_typing = 0;
}
static void type_open(int what, const SdRow& r)   /* s_m held */
{
    if (s_os.load() != OS_IDLE) return;
    s_typing = what;
    s_os_id = 0xFFFFFFF0u;
    s_os_title = vk_ov_tr(what == PS3_SAVEDLG_NAME ? "The name of this save" : "A note on this save");
    os_decode(what == PS3_SAVEDLG_NAME ? r.side.name : r.side.note, s_os_text);
    s_os_limit = what == PS3_SAVEDLG_NAME ? 40 : 120;
    s_os_caret = s_os_text.size();
    s_os_done = typed;
    s_os_kx = s_os_ky = 0;
    s_os_shift = false;
    s_os = OS_WANT_OPEN;
}

/* ---- the screen (s_m held). `blocked`: a message dialog or the keyboard is over it and has the input. ------------------------- */
static void draw_list(float k, unsigned act, double now, bool blocked)
{
    if (s_seen_gen != s_gen) {
        const bool keep = s_keep && s_seen_gen;
        s_seen_gen = s_gen;
        s_confirm = 0; s_menu = -1;
        const int row = s_cur;                            /* the caller's: a place in s_rows */
        if (!keep) { s_page = PAGE_SAVES; s_said.clear(); }
        s_cur = keep ? s_place : 0;
        const bool same = keep && row >= 0 && row < (int)s_rows.size() && on_page(s_rows[(size_t)row]);
        view_make(!keep || (same && s_action != PS3_SAVEDLG_DELETE) ? row : -1);
        s_said = keep && s_action == PS3_SAVEDLG_COPY && !same && s_msg.empty() ? "The copy is in your saves." : "";
        s_view_old = false;
    }
    if (s_view_old) { const SdRow* c = cur_row(); view_make(c && on_page(*c) ? (int)(c - &s_rows[0]) : -1); s_view_old = false; }
    s_place = s_cur;
    s_drawn = true;
    s_pic_now++;
    const ImGuiIO& io = ImGui::GetIO();
    const bool live = s_waiting && !s_answered && s_phase.load() == PH_SHOWING && !blocked;
    const int n = (int)s_view.size();

    /* the game dimmed behind it */
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 170));
    const float ww = 1180.0f * k < io.DisplaySize.x - 20.0f ? 1180.0f * k : io.DisplaySize.x - 20.0f;
    const float wh = 676.0f * k < io.DisplaySize.y - 20.0f ? 676.0f * k : io.DisplaySize.y - 20.0f;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ww, wh), ImGuiCond_Always);
    if (!s_confirm && s_menu < 0) ImGui::SetNextWindowFocus();
    const bool ready = now - s_open_t >= kGrace;
    int page = s_page;
    if (vk_ov_begin(s_is_save ? "Save Game###ps3savedlg" : "Load Game###ps3savedlg", NULL,
                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        int saves = 0;
        unsigned long long bytes = 0;
        for (const SdRow& r : s_rows) { bytes += r.bytes; if (!r.is_new && r.side.kind != PS3_SAVEKIND_MISSION) saves++; }
        if (!s_is_save && s_more) {                       /* the two pages */
            char t[48];
            snprintf(t, sizeof t, "Saves (%d)", saves);
            if (vk_ov_choice(t, s_page == PAGE_SAVES, ImVec2(0.0f, 0.0f)) && live && ready) page = PAGE_SAVES;
            ImGui::SameLine();
            snprintf(t, sizeof t, "Missions (%d)", missions_n());
            if (vk_ov_choice(t, s_page == PAGE_MISSIONS, ImVec2(0.0f, 0.0f)) && live && ready) page = PAGE_MISSIONS;
        } else {
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim);
            ImGui::Text("%d saved game%s", saves, saves == 1 ? "" : "s");
            ImGui::PopStyleColor();
        }
        if (bytes) {                                      /* what they take on the disk, at the right */
            char size[32], text[64];
            fmt_size(bytes, size, sizeof size);
            snprintf(text, sizeof text, "Total size: %s", size);
            const float x = ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(text).x;
            ImGui::SameLine();
            if (x > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(x);
            ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim);
            ImGui::TextUnformatted(text);
            ImGui::PopStyleColor();
        }
        const char* say = !s_msg.empty() ? s_msg.c_str() : !s_said.empty() ? s_said.c_str() : NULL;
        const float footer = ImGui::GetFontSize() * 1.6f + ImGui::GetStyle().ItemSpacing.y + (say ? ImGui::GetTextLineHeightWithSpacing() : 0.0f);
        const bool beside = ww >= 960.0f * k && n > 0;
        const float side_w = 392.0f * k;
        bool below = false;                               /* the details are longer than their place */
        ImGui::BeginChild("##savedlg_list", ImVec2(beside ? -(side_w + ImGui::GetStyle().ItemSpacing.x) : 0.0f, -footer), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoNav);
        if (n == 0) {
            const char* t = s_page == PAGE_MISSIONS ? "Every mission you reach from now on is kept here." : "There is no saved data.";
            const ImVec2 ts = ImGui::CalcTextSize(t), av = ImGui::GetContentRegionAvail();
            ImGui::SetCursorPos(ImVec2((av.x - ts.x) * 0.5f, (av.y - ts.y) * 0.45f));
            ImGui::TextUnformatted(t);
        }
        for (int i = 0; i < n; i++) draw_row(i, s_rows[(size_t)s_view[(size_t)i]], k, live, now, &act);
        ImGui::EndChild();
        if (beside) {
            ImGui::SameLine();
            ImGui::BeginChild("##savedlg_side", ImVec2(0.0f, -footer), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoNav);
            static int of = -1;                          /* another save: from its top again */
            if (of != s_cur) { of = s_cur; ImGui::SetScrollY(0.0f); }
            else if (act & (A_LEFT | A_RIGHT)) ImGui::SetScrollY(ImGui::GetScrollY() + (act & A_RIGHT ? 90.0f : -90.0f) * k);
            if (const SdRow* r = cur_row()) draw_details(*r, k);
            below = ImGui::GetScrollMaxY() > 0.0f;
            ImGui::EndChild();
        }
        if (say) ImGui::TextColored(!s_msg.empty() ? vk_ov_theme().warn : vk_ov_theme().accent_hi, "%s", say);
        /* the footer: what each button does (each is clickable too) */
        const SdRow* r = cur_row();
        const bool can = live && !s_confirm && s_menu < 0;
        const char* ok = !r ? "Select" : !s_is_save ? "Load" : r->is_new ? "Save" : "Overwrite";
        if (!live && s_answered && s_action >= PS3_SAVEDLG_DELETE) {
            ImGui::TextUnformatted(s_action == PS3_SAVEDLG_DELETE ? "Deleting..." : "One moment...");
        } else {
            const float gap = 14.0f * k;
            if (hint_button("##ok", 0, ok, "Enter", can && r, k) && ready) act |= A_OK;
            ImGui::SameLine(0.0f, gap);
            if (hint_button("##more", 2, "More", "M", can && r && !r->is_new, k) && ready) act |= A_DEL;
            ImGui::SameLine(0.0f, gap);
            if (hint_button("##by", 3, kBy[s_by], "S", can && n > 1, k) && ready) act |= A_BS;
            if (!s_is_save && s_more) {
                ImGui::SameLine(0.0f, gap);
                if (hint_button("##page", -1, s_page == PAGE_SAVES ? "L1 / R1: Missions" : "L1 / R1: Saves", "Q / E", can, k) && ready) act |= A_TAB;
            }
            ImGui::SameLine(0.0f, gap);
            if (hint_button("##back", 1, "Back", "Esc", can, k) && ready) act |= A_BACK;
            if (below) {
                ImGui::SameLine(0.0f, gap);
                ImGui::AlignTextToFramePadding();
                ImGui::PushStyleColor(ImGuiCol_Text, vk_ov_theme().text_dim);
                ImGui::TextUnformatted("Left / Right: more details");
                ImGui::PopStyleColor();
            }
        }
    }
    ImGui::End();
    const SdRow* const r = cur_row();
    int hit = -1;
    if (s_menu >= 0 && r) hit = draw_more(*r, k);
    if (s_confirm) draw_confirm(k, &act);

    /* act on it */
    if (!live) return;
    if (!ready) act &= ~(unsigned)(A_OK | A_BACK | A_DEL | A_ERASE | A_YES | A_NO | A_BS | A_SHIFT | A_TAB);   /* still held from before */
    if (s_confirm) {
        if (act & A_YES) { s_yes = true; act |= A_OK; }
        if (act & A_NO) { s_yes = false; act |= A_OK; }
        if (act & (A_UP | A_DOWN | A_SIDE)) s_yes = !s_yes;
        if (act & A_BACK) {
            fprintf(stderr, "[savedlg] %s? no (back)\n", s_confirm == 1 ? "overwrite" : "delete");
            s_confirm = 0;
        } else if (act & A_OK) {
            fprintf(stderr, "[savedlg] %s? %s\n", s_confirm == 1 ? "overwrite" : "delete", s_yes ? "yes" : "no");
            if (s_yes) answer_row(s_confirm == 1 ? PS3_SAVEDLG_PICK : PS3_SAVEDLG_DELETE, NULL);
            s_confirm = 0;
        }
        return;
    }
    const auto erase = [&] {
        if (r->side.lock) { s_msg = "This save is locked. Unlock it first."; return; }
        s_confirm = 2; s_yes = false;
        fprintf(stderr, "[savedlg] delete? asked for %d '%s'\n", s_cur, r->dir.c_str());
    };
    if (s_menu >= 0) {
        int line[6];
        const int m = r ? menu_lines(*r, line) : 0;
        if (!m || (act & (A_BACK | A_DEL))) { s_menu = -1; return; }
        if (act & A_UP) s_menu = (s_menu + m - 1) % m;
        if (act & A_DOWN) s_menu = (s_menu + 1) % m;
        if (hit < 0 && (act & A_OK)) hit = s_menu;
        if (hit < 0 || hit >= m) return;
        s_menu = -1; s_msg.clear();
        switch (line[hit]) {
        case M_NAME: type_open(PS3_SAVEDLG_NAME, *r); break;
        case M_NOTE: type_open(PS3_SAVEDLG_NOTE, *r); break;
        case M_FAV:  answer_row(PS3_SAVEDLG_FAV, NULL); break;
        case M_LOCK: answer_row(PS3_SAVEDLG_LOCK, NULL); break;
        case M_COPY: answer_row(PS3_SAVEDLG_COPY, NULL); break;
        default: erase(); break;
        }
        return;
    }
    if ((act & (A_SHIFT | A_TAB)) && !s_is_save && s_more) page = s_page == PAGE_SAVES ? PAGE_MISSIONS : PAGE_SAVES;
    if (page != s_page) { s_page = page; s_cur = 0; s_view_old = true; s_msg.clear(); s_said.clear(); return; }
    if ((act & A_BS) && n > 1) { s_by = (s_by + 1) % BY_COUNT; s_view_old = true; return; }
    if ((act & A_UP) && s_cur > 0) { s_cur--; s_scroll = true; }
    if ((act & A_DOWN) && s_cur < n - 1) { s_cur++; s_scroll = true; }
    if (act & A_BACK) {
        s_text.clear();
        answer(PS3_SAVEDLG_CANCEL, -1);
    } else if ((act & A_OK) && r) {
        if (s_is_save && !r->is_new) {
            if (r->side.lock) { s_msg = "This save is locked. Unlock it first."; return; }
            s_confirm = 1; s_yes = false;
            fprintf(stderr, "[savedlg] overwrite? asked for %d '%s'\n", s_cur, r->dir.c_str());
        } else answer_row(PS3_SAVEDLG_PICK, NULL);
    } else if ((act & A_DEL) && r && !r->is_new) { s_menu = 0; s_msg.clear(); }
    else if ((act & A_ERASE) && r && !r->is_new) erase();
}
