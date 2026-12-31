/* The menu in Arabic, in Chinese, in Portuguese and in Spanish without a game: ImGui, the real fonts, the real menu.txt and vk_overlay_lang.cpp, drawn by the processor.
 *   g++ -std=c++17 -O1 -Iengine/third_party/imgui -I<SDL3>/include engine/libs/video/tests/test_overlay_lang.cpp \
 *       engine/libs/video/vk_overlay_lang.cpp engine/third_party/imgui/imgui{,_draw,_tables,_widgets}.cpp <SDL3 library> -o work/tmp/test_overlay_lang
 *   PS3_HOST_LANG=en PS3_LANG_DIR=assets/lang work/tmp/test_overlay_lang assets/fonts [out]     out: out_en.ppm, out_ar.ppm, out_pt.ppm and out_zh.ppm, one page in each
 * Checks: every glyph is upright and inside its line, a Latin run reads from left to right, clip rectangles, pictures and the
 * mouse follow the mirror, VkOvLtr's parts stay where they were, English draws what it drew. Chinese (with the PC's own font; none,
 * or PS3_MENU_CN_FONT=none: the menu stays English): every letter of its files is in every face, lines end where they may. */
#include "../vk_overlay_lang.h"
#include "imgui_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "../vk_overlay_cn.h"
#include "../vk_overlay_words.h"
#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

static int g_n, g_bad;
#define CHECK(c) do { g_n++; if (!(c)) { g_bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static const int W = 1280, H = 720;
static ImFont *reg, *semi, *bold;
static ImTextureData pic;

static void textures(ImDrawData* dd)
{
    for (ImTextureData* t : *dd->Textures) {
        if (t->Status == ImTextureStatus_WantCreate) t->SetTexID((ImTextureID)(intptr_t)t);
        if (t->Status != ImTextureStatus_WantDestroy) t->SetStatus(ImTextureStatus_OK);
        else { t->SetTexID(ImTextureID_Invalid); t->SetStatus(ImTextureStatus_Destroyed); }
    }
}
static void raster(ImDrawData* dd, std::vector<float>& px)
{
    px.assign((size_t)(W * H * 3), 0.0f);
    for (size_t i = 0; i < px.size(); i += 3) { px[i] = 0.10f; px[i + 1] = 0.13f; px[i + 2] = 0.17f; }
    for (ImDrawList* dl : dd->CmdLists)
        for (const ImDrawCmd& c : dl->CmdBuffer) {
            ImTextureData* t = (ImTextureData*)(intptr_t)c.GetTexID();
            for (unsigned e = 0; e + 2 < c.ElemCount; e += 3) {
                const ImDrawVert* v[3];
                for (int k = 0; k < 3; k++) v[k] = &dl->VtxBuffer[(int)(c.VtxOffset + dl->IdxBuffer[(int)(c.IdxOffset + e + k)])];
                const ImVec2 a = v[0]->pos, b = v[1]->pos, d = v[2]->pos;
                const float area = (b.x - a.x) * (d.y - a.y) - (b.y - a.y) * (d.x - a.x);
                if (fabsf(area) < 1e-6f) continue;
                const int x0 = (int)std::max(floorf(std::min(a.x, std::min(b.x, d.x))), std::max(c.ClipRect.x, 0.0f)), x1 = (int)std::min(ceilf(std::max(a.x, std::max(b.x, d.x))), std::min(c.ClipRect.z, (float)W));
                const int y0 = (int)std::max(floorf(std::min(a.y, std::min(b.y, d.y))), std::max(c.ClipRect.y, 0.0f)), y1 = (int)std::min(ceilf(std::max(a.y, std::max(b.y, d.y))), std::min(c.ClipRect.w, (float)H));
                for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
                    const float X = x + 0.5f, Y = y + 0.5f;
                    const float w1 = ((X - a.x) * (d.y - a.y) - (Y - a.y) * (d.x - a.x)) / area, w2 = ((b.x - a.x) * (Y - a.y) - (b.y - a.y) * (X - a.x)) / area, w0 = 1 - w1 - w2;
                    if (w0 < 0 || w1 < 0 || w2 <= 0) continue;
                    float col[4];
                    for (int k = 0; k < 4; k++) col[k] = (w0 * (v[0]->col >> (8 * k) & 255) + w1 * (v[1]->col >> (8 * k) & 255) + w2 * (v[2]->col >> (8 * k) & 255)) / 255.0f;
                    if (t) {
                        const float u = (w0 * v[0]->uv.x + w1 * v[1]->uv.x + w2 * v[2]->uv.x) * t->Width - 0.5f, q = (w0 * v[0]->uv.y + w1 * v[1]->uv.y + w2 * v[2]->uv.y) * t->Height - 0.5f;
                        const int iu = (int)floorf(u), iv = (int)floorf(q);
                        float s[4] = {};
                        for (int j = 0; j < 4; j++) {
                            const int xx = std::min(std::max(iu + (j & 1), 0), t->Width - 1), yy = std::min(std::max(iv + (j >> 1), 0), t->Height - 1);
                            const float f = ((j & 1) ? u - iu : 1 - (u - iu)) * ((j >> 1) ? q - iv : 1 - (q - iv));
                            const unsigned char* p = (const unsigned char*)t->GetPixelsAt(xx, yy);
                            for (int k = 0; k < 4; k++) s[k] += f * (t->BytesPerPixel == 4 ? p[k] : k == 3 ? p[0] : 255) / 255.0f;
                        }
                        for (int k = 0; k < 4; k++) col[k] *= s[k];
                    }
                    float* o = &px[(size_t)((y * W + x) * 3)];
                    for (int k = 0; k < 3; k++) o[k] += (col[k] - o[k]) * col[3];
                }
            }
        }
}
static void save(const std::string& name, const std::vector<float>& px)
{
    FILE* f = fopen(name.c_str(), "wb");
    if (!f) return;
    fprintf(f, "P6 %d %d 255\n", W, H);
    for (float v : px) fputc((int)(std::min(std::max(v, 0.0f), 1.0f) * 255.0f + 0.5f), f);
    fclose(f);
}

static ImVec4 g_button;                                /* the button's rectangle in the layout */
static bool g_hovered;
static void page(void)                                 /* what a page of the menu is made of */
{
    ImGui::SetNextWindowPos(ImVec2(0, 0)); ImGui::SetNextWindowSize(ImVec2((float)W, (float)H));
    ImGui::Begin("##page", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    static const char* const g[] = { "Display", "Quality", "World", "Lighting and effects", "Controls", "Audio and language", "Interface" };
    for (int i = 0; i < 7; i++) {
        if (i == 5) dl->AddRectFilled(ImVec2(30, 80.0f + 40 * i), ImVec2(250, 114.0f + 40 * i), IM_COL32(40, 90, 140, 160), 8);
        dl->AddText(i == 5 ? semi : reg, 17, ImVec2(44, 86.0f + 40 * i), IM_COL32(230, 235, 240, 255), g[i]);
    }
    dl->AddText(bold, 38, ImVec2(290, 40), IM_COL32_WHITE, "AUDIO AND LANGUAGE");
    static const char* const r[][2] = { { "Master volume", "70%" }, { "Game language", "Auto (English)" }, { "Voice", "As game" }, { "Text", "As game" }, { "Menu language", "Automatic" }, { "Aspect ratio", "16:9" }, { "V-Sync", "Fast (Mailbox)" }, { "Not translated yet", "DLSS 3.1" } };
    for (int i = 0; i < 8; i++) {
        const float y = 110.0f + 44 * i;
        dl->AddText(reg, 19, ImVec2(300, y), IM_COL32(230, 235, 240, 255), r[i][0]);
        const float w = semi->CalcTextSizeA(17, FLT_MAX, 0, r[i][1]).x;
        dl->AddText(semi, 28, ImVec2(540, y - 6), IM_COL32(150, 160, 170, 255), "\xE2\x80\xB9");
        dl->AddText(semi, 17, ImVec2(640 - w * 0.5f, y), IM_COL32(90, 180, 255, 255), r[i][1]);
        dl->AddText(semi, 28, ImVec2(730, y - 6), IM_COL32(150, 160, 170, 255), "\xE2\x80\xBA");
    }
    dl->AddRectFilled(ImVec2(800, 400), ImVec2(1240, 700), IM_COL32(5, 8, 13, 210), 12);
    float y = 420;
    static const char* const p[] = { "Auto follows your screen. 4:3 narrows the view; ultrawide shows more of the city.", "Now 16:9: window 1920 x 1080, game image 1920 x 1080.",
                                     "Now: told English, voice English, text French.", "Lets Lossless Scaling and OBS grab the game.", "Drag to compare with the PS3 look (L2 / R2)", "This one is not translated: it stays English, and wraps from the left to the right in its lines.",
                                     "Fast: low input lag, no tearing. Off may tear." };
    for (const char* t : p) { dl->AddText(reg, 16, ImVec2(820, y), IM_COL32(200, 208, 216, 255), t, NULL, 400); y += reg->CalcTextSizeA(16, FLT_MAX, 400, t).y + 6; }
    dl->AddImage(pic.GetTexRef(), ImVec2(820, 300), ImVec2(884, 364));
    ImGui::SetCursorPos(ImVec2(300, 600));
    ImGui::Button("Resume");
    g_button = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y, ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
    g_hovered = ImGui::IsItemHovered();
    ImGui::SetCursorPos(ImVec2(300, 640));
    ImGui::BeginChild("##clip", ImVec2(120, 30)); ImGui::TextUnformatted("Settings are saved as you change them."); ImGui::EndChild();
    ImGui::End();
    { VkOvLtr ltr;
      ImGui::SetNextWindowPos(ImVec2(10, 660)); ImGui::Begin("##hud", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize); ImGui::Text("60 fps  1%% low 55"); ImGui::End();
      ImGui::GetForegroundDrawList()->AddText(reg, 16, ImVec2(1100, 20), IM_COL32(255, 220, 120, 255), "Enter F2"); }
}
static ImDrawData* frame(int lang, float mx, float my)
{
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)W, (float)H); io.DeltaTime = 1.0f / 60.0f;
    vk_ov_lang_set(lang);
    vk_ov_lang_input((float)W, true);
    io.AddMousePosEvent(mx, my);
    ImGui::NewFrame();
    vk_ov_lang_begin();
    page();
    ImGui::Render();
    vk_ov_lang_end();
    textures(ImGui::GetDrawData());
    return ImGui::GetDrawData();
}
static ImDrawList* list(ImDrawData* dd, const char* name) { for (ImDrawList* l : dd->CmdLists) if (l->_OwnerName && strstr(l->_OwnerName, name)) return l; return NULL; }
static bool all_upright(ImDrawList* l, int least = 20)                 /* every glyph quad of a list: x and u grow together */
{
    int n = 0;
    for (const ImDrawCmd& c : l->CmdBuffer) for (unsigned e = 0; e + 5 < c.ElemCount; ) {
        const ImDrawIdx* i = &l->IdxBuffer[(int)(c.IdxOffset + e)];
        if (i[1] == i[0] + 1 && i[2] == i[0] + 2 && i[3] == i[0] && i[4] == i[2] && i[5] == i[0] + 3) {
            const ImDrawVert* v = &l->VtxBuffer[(int)(c.VtxOffset + i[0])];
            if (v[0].uv.x != v[1].uv.x) { n++; if ((v[1].pos.x - v[0].pos.x) * (v[1].uv.x - v[0].uv.x) <= 0) return false; }
            e += 6;
        } else e += 3;
    }
    return n > least;
}

static std::vector<ImVec2> points(void)
{
    std::vector<ImVec2> v;
    for (ImDrawList* l : ImGui::GetDrawData()->CmdLists) for (const ImDrawVert& d : l->VtxBuffer) v.push_back(d.pos);
    return v;
}

static double ms_since(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }
static std::string slurp(const std::string& p)
{
    std::string t;
    if (FILE* f = fopen(p.c_str(), "rb")) { char b[65536]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) t.append(b, n); fclose(f); }
    return t;
}
static double atlas_mb(void) { ImTextureData* t = ImGui::GetIO().Fonts->TexData; return (double)t->Width * t->Height * t->BytesPerPixel / 1048576.0; }

/* every text of a file: its letters are in all faces (no boxes), and no line of it begins or ends with a sign that must not stand there */
static void chinese_file(const std::string& path)
{
    const std::string t = slurp(path);
    int texts = 0, boxes = 0, bad = 0, wide = 0;
    for (size_t i = 0; i < t.size(); ) {
        size_t e = t.find('\n', i);
        if (e == std::string::npos) e = t.size();
        const std::string l = t.substr(i, e - i);
        i = e + 1;
        if (l.compare(0, 4, "zh: ")) continue;
        texts++;
        const char *s = l.c_str() + 4, *const end = l.c_str() + l.size();
        for (const char* q = s; q < end; ) {
            unsigned u = 0;
            q += ImTextCharFromUtf8(&u, q, end);
            for (ImFont* f : { reg, semi, bold }) if (!f->IsGlyphInFont((ImWchar)u)) { if (!boxes++) printf("not in a face: U+%04X in %s\n", u, l.c_str()); }
        }
        while (s < end) {                                  /* the menu's narrowest box, about */
            const char* n = reg->CalcWordWrapPosition(16, s, end, 170);
            if (n <= s) { bad++; break; }
            if (reg->CalcTextSizeA(16, FLT_MAX, 0, s, n).x > 170.5f && memchr(s, ' ', (size_t)(n - s))) wide++;
            unsigned u = 0;
            const char* const next = ImTextCalcWordWrapNextLineStart(n, end);
            if (next < end) { ImTextCharFromUtf8(&u, next, end); if (u >= 0x3001 && !cn_break(0x4E00, u)) { if (!bad++) printf("a line begins with U+%04X: %s\n", u, l.c_str()); } }
            s = next;
        }
    }
    printf("%s: %d texts\n", path.c_str(), texts);
    CHECK(texts > 500 && !boxes && !bad && !wide);
}

int main(int argc, char** argv)
{
    SDL_setenv_unsafe("PS3_HOST_LANG", "en", 1);           /* (the rule's checks do not go by this PC's language) */
    if (argc < 2) { printf("usage: test_overlay_lang <assets/fonts> [out]\n"); return 1; }
    const std::string fonts = argv[1];
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = NULL;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    reg = io.Fonts->AddFontFromFileTTF((fonts + "/NotoSans/NotoSans-Regular.ttf").c_str(), 17);
    bold = io.Fonts->AddFontFromFileTTF((fonts + "/NotoSans/NotoSans-Bold.ttf").c_str(), 17);
    semi = io.Fonts->AddFontFromFileTTF((fonts + "/NotoSans/NotoSans-SemiBold.ttf").c_str(), 17);
    pic.Create(ImTextureFormat_RGBA32, 8, 8);
    for (int i = 0; i < 64; i++) { unsigned char* p = (unsigned char*)pic.GetPixelsAt(i & 7, i >> 3); p[0] = (unsigned char)(i & 7) * 36; p[1] = 60; p[2] = 60; p[3] = 255; }   /* red to the right */
    ImGui::RegisterUserTexture(&pic);
    vk_ov_lang_faces(fonts.c_str(), reg, semi, bold);

    std::vector<float> a, b, c;
    for (int i = 0; i < 3; i++) frame(VK_OV_EN, -10, -10);
    raster(ImGui::GetDrawData(), a);
    const std::vector<ImVec2> first = points();
    CHECK(all_upright(list(ImGui::GetDrawData(), "##page")));
    CHECK(vk_ov_tr("Quality") == std::string("Quality") && !vk_ov_rtl());
    CHECK(vk_ov_lang_pick("auto", "arabic") == VK_OV_AR);      /* the menu's and the launcher's rule: automatic goes by the game's text */
    CHECK(vk_ov_lang_pick("auto", "") == VK_OV_EN);
    CHECK(vk_ov_lang_pick("en", "arabic") == VK_OV_EN);
    CHECK(vk_ov_lang_pick("auto", "chinese_s") == VK_OV_ZH && vk_ov_lang_pick(NULL, "chinese_s") == VK_OV_ZH);
    CHECK(vk_ov_lang_pick("auto", "chinese") == VK_OV_EN && vk_ov_lang_pick("en", "chinese_s") == VK_OV_EN);
    CHECK(vk_ov_lang_pick("zh", "arabic") == VK_OV_ZH && vk_ov_lang_pick("ar", "chinese_s") == VK_OV_AR);
    CHECK(vk_ov_lang_pick("pt", "arabic") == VK_OV_PT && vk_ov_lang_pick("pt-BR", "") == VK_OV_PT && vk_ov_lang_pick("en", "brazilian") == VK_OV_EN);
    CHECK(vk_ov_lang_pick("auto", "brazilian") == VK_OV_PT && vk_ov_lang_pick("auto", "portuguese") == VK_OV_PT && vk_ov_lang_pick("ar", "brazilian") == VK_OV_AR);
    CHECK(vk_ov_lang_pick("es", "arabic") == VK_OV_ES && vk_ov_lang_pick("es-MX", "") == VK_OV_ES && vk_ov_lang_pick("en", "latino") == VK_OV_EN);
    CHECK(vk_ov_lang_pick("auto", "latino") == VK_OV_ES && vk_ov_lang_pick("auto", "spanish") == VK_OV_ES && vk_ov_lang_pick("pt", "latino") == VK_OV_PT);
    CHECK(cn_named("zh-CN") && cn_named("zh_SG") && cn_named("zh-Hans") && !cn_named("zh-TW") && !cn_named("zh-hant") && !cn_named("zu") && !cn_named("") && !cn_named(NULL));

    for (int i = 0; i < 3; i++) frame(VK_OV_AR, -10, -10);
    ImDrawData* dd = ImGui::GetDrawData();
    raster(dd, b);
    CHECK(vk_ov_rtl() && vk_ov_tr("Quality") != std::string("Quality"));
    CHECK(all_upright(list(dd, "##page")) && all_upright(list(dd, "##clip"), 8));
    { ImDrawList* l = list(dd, "##clip");              /* the child at 300..420 is seen at W-420..W-300 */
      CHECK(l && l->CmdBuffer[0].ClipRect.x >= W - 420.5f && l->CmdBuffer[0].ClipRect.z <= W - 299.5f && l->CmdBuffer[0].ClipRect.x < l->CmdBuffer[0].ClipRect.z); }
    { const float* l = &b[(size_t)((330 * W + (W - 884 + 4)) * 3)];      /* the picture: still dark at its left, red at its right */
      const float* r = &b[(size_t)((330 * W + (W - 820 - 4)) * 3)];
      CHECK(l[0] < 0.2f && r[0] > 0.8f); }
    { bool same = true;                                /* the parts that are not mirrored: pixel for pixel the English ones */
      for (int y = 664; y < 690; y++) for (int x = 14; x < 120; x++) for (int k = 0; k < 3; k++) same = same && fabsf(a[(size_t)((y * W + x) * 3 + k)] - b[(size_t)((y * W + x) * 3 + k)]) < 0.02f;
      CHECK(same);
      same = true;
      for (int y = 18; y < 40; y++) for (int x = 1098; x < 1180; x++) for (int k = 0; k < 3; k++) same = same && fabsf(a[(size_t)((y * W + x) * 3 + k)] - b[(size_t)((y * W + x) * 3 + k)]) < 0.02f;
      CHECK(same); }
    /* the mouse where the button is seen */
    const float bx = W - (g_button.x + g_button.z) * 0.5f, by = (g_button.y + g_button.w) * 0.5f;
    frame(VK_OV_AR, bx, by); frame(VK_OV_AR, bx, by);
    CHECK(g_hovered);
    frame(VK_OV_AR, W - bx - 1, by); frame(VK_OV_AR, W - bx - 1, by);
    CHECK(!g_hovered);
    /* back to English with the mouse at rest: the pointer is where it is, the page is the first one again */
    for (int i = 0; i < 3; i++) frame(VK_OV_EN, -10, -10);
    raster(ImGui::GetDrawData(), c);
    { const std::vector<ImVec2> now = points(); CHECK(now.size() == first.size() && !now.empty() && !memcmp(now.data(), first.data(), now.size() * sizeof(ImVec2)));
      size_t d = 0;                                    /* (the letters lie elsewhere in the texture now: a rounding here and there) */
      for (size_t i = 0; i < a.size(); i++) d += fabsf(a[i] - c[i]) > 0.02f;
      CHECK(d < 300); }
    CHECK(vk_ov_arabic_name() != std::string("Arabic"));

    /* Spanish and Portuguese: at once, the page as in English with other words */
    std::vector<float> p;
    for (int i = 0; i < 3; i++) frame(VK_OV_ES, -10, -10);
    CHECK(vk_ov_lang() == VK_OV_ES && !vk_ov_rtl() && vk_ov_tr("Quality") == std::string("Calidad") && vk_ov_comma() == std::string(", "));
    CHECK(all_upright(list(ImGui::GetDrawData(), "##page")));
    for (int i = 0; i < 3; i++) frame(VK_OV_PT, -10, -10);
    raster(ImGui::GetDrawData(), p);
    CHECK(vk_ov_lang() == VK_OV_PT && !vk_ov_rtl() && vk_ov_tr("Quality") == std::string("Qualidade") && vk_ov_comma() == std::string(", "));
    CHECK(all_upright(list(ImGui::GetDrawData(), "##page")));
    if (const char* dir = getenv("PS3_LANG_DIR")) for (const char* f : { "/pt/menu.txt", "/pt/launcher.txt", "/es/menu.txt", "/es/launcher.txt" }) {      /* every letter is in every face */
        const std::string t = slurp(std::string(dir) + f);
        const char* s = t.data();
        const char* const e = s + t.size();
        int missing = 0;
        while (s < e) {
            unsigned int ch = 0;
            s += ImTextCharFromUtf8(&ch, s, e);
            if (ch > ' ') for (ImFont* face : { reg, semi, bold }) missing += !face->IsGlyphInFont((ImWchar)ch);
        }
        CHECK(!t.empty() && !missing);
    }
    for (int i = 0; i < 3; i++) frame(VK_OV_EN, -10, -10);

    /* Chinese: the frames go on in English while its files are read, then it is there */
    const double mb0 = atlas_mb();
    std::vector<float> z;
    auto t0 = std::chrono::steady_clock::now();
    frame(VK_OV_ZH, -10, -10);
    printf("the frame that asks for Chinese: %.1f ms\n", ms_since(t0));
    CHECK(vk_ov_lang() == VK_OV_EN);
    const bool there = vk_ov_lang_wait(20000);
    printf("Chinese is there after %.0f ms: %s\n", ms_since(t0), there ? "yes" : "no");
    CHECK(there || vk_ov_chinese_missing());
    if (there) {
        t0 = std::chrono::steady_clock::now();
        frame(VK_OV_ZH, -10, -10);
        printf("its first frame: %.1f ms (this test's own drawing apart), atlas %.1f MB, before %.1f MB\n", ms_since(t0), atlas_mb(), mb0);
        for (int i = 0; i < 3; i++) frame(VK_OV_ZH, -10, -10);
        raster(ImGui::GetDrawData(), z);
        CHECK(vk_ov_lang() == VK_OV_ZH && !vk_ov_rtl() && vk_ov_tr("Quality") != std::string("Quality") && vk_ov_chinese("Quality"));
        CHECK(vk_ov_chinese_name(false) != std::string("Chinese (simplified)") && vk_ov_comma() == std::string("\xE3\x80\x81"));
        CHECK(all_upright(list(ImGui::GetDrawData(), "##page")));
        bool same = true;                              /* the parts that are not translated: the English ones */
        for (int y = 664; y < 690; y++) for (int x = 14; x < 120; x++) for (int k = 0; k < 3; k++) same = same && fabsf(a[(size_t)((y * W + x) * 3 + k)] - z[(size_t)((y * W + x) * 3 + k)]) < 0.02f;
        CHECK(same);
        const char* dir = getenv("PS3_LANG_DIR");
        if (dir) for (const char* f : { "/zh/menu.txt", "/zh/launcher.txt" }) chinese_file(std::string(dir) + f);
        if (dir) {                                     /* a name that goes into a text: no space between two Chinese letters */
            MenuWords w;
            const std::string t = slurp(std::string(dir) + "/zh/menu.txt");
            std::string o;
            w.load(t.data(), t.size());
            CHECK(w.find("Now: told English, voice French, text Polish.", o) && o.find(' ') == std::string::npos);
            CHECK(w.find("Circle is already on Jump", o) && o.find("  ") == std::string::npos && o.find("\xE8\xB7\xB3\xE8\xB7\x83 ") == std::string::npos);
        }
        printf("after every letter was measured: atlas %.1f MB\n", atlas_mb());
    } else CHECK(vk_ov_lang() == VK_OV_EN && vk_ov_chinese_name(false) == std::string("Chinese (simplified)"));
    for (int i = 0; i < 3; i++) frame(VK_OV_EN, -10, -10);
    { const std::vector<ImVec2> now = points(); CHECK(now.size() == first.size() && !now.empty() && !memcmp(now.data(), first.data(), now.size() * sizeof(ImVec2))); }
    if (argc > 2) { save(std::string(argv[2]) + "_en.ppm", a); save(std::string(argv[2]) + "_ar.ppm", b); save(std::string(argv[2]) + "_pt.ppm", p); if (!z.empty()) save(std::string(argv[2]) + "_zh.ppm", z); }
    printf("%d checks, %d failed\n", g_n, g_bad);
    return g_bad;
}
