/* The menu in Arabic without a menu: joined letters, the order on a line, the mirror, the words' lookup (Chinese too: vk_overlay_cn.h).
 *   c++ -std=c++17 -Wall -Wextra engine/libs/video/tests/test_overlay_ar.cpp -o work/tmp/test_overlay_ar && work/tmp/test_overlay_ar
 *   test_overlay_ar <assets/lang/ar/menu.txt> [text]   that file: how many texts, and what [text] becomes.
 * Prints one line per failed check and "N checks, M failed"; exit code = failures. */
#include "../vk_overlay_ar.h"
#include "../vk_overlay_words.h"
#include <stdio.h>

static int g_n, g_bad;
#define CHECK(c) do { g_n++; if (!(c)) { g_bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static void same(int line, const std::string& got, const std::string& want)
{
    g_n++;
    if (got == want) return;
    g_bad++;
    printf("FAIL line %d\n   got  \"%s\"\n   want \"%s\"\n", line, got.c_str(), want.c_str());
}
#define SAME(a, b) same(__LINE__, a, b)

/* Menu language: automatic follows the game's text, a chosen one wins; a player who never touched Arabic sees no change. */
static void menu_language()
{
    for (const char* m : { (const char*)0, "", "auto", "Auto" })
        for (const char* t : { (const char*)0, "", "same", "english", "french", "latino", "arabic_x", "a", "arab" }) CHECK(!ar_menu(m, t));
    for (const char* t : { "arabic", "ar", "Arabic", "AR" }) { CHECK(ar_menu(0, t)); CHECK(ar_menu("auto", t)); CHECK(!ar_menu("en", t)); CHECK(!ar_menu("English", t)); CHECK(ar_menu("ar", t)); }
    CHECK(ar_menu("ar", 0)); CHECK(ar_menu("ar", "english")); CHECK(!ar_menu("en", 0));
}

static std::string join(const std::string& s) { return ar_join(s.data(), s.data() + s.size()); }
static std::string codes(const std::string& s)
{
    ArText t;
    ar_decode(s.data(), s.data() + s.size(), t);
    std::string o;
    char b[16];
    for (uint32_t c : t) { snprintf(b, sizeof b, "%s%04X", o.empty() ? "" : " ", (unsigned)c); o += b; }
    return o;
}
/* What a reader sees from the left to the right: the mirrored list's order is the screen's from right to left. */
static std::string back(const std::string& s)
{
    ArText t;
    ar_decode(s.data(), s.data() + s.size(), t);
    std::string o;
    for (size_t i = t.size(); i-- > 0; ) ar_put(o, t[i]);
    return o;
}
static std::string seen(const std::string& s, bool arabic = true)
{
    const std::string m = back(ar_line(s.data(), s.data() + s.size(), arabic, true));
    SAME(ar_line(s.data(), s.data() + s.size(), arabic, false), m);      /* both kinds of list show the same line */
    return m;
}

int main(int argc, char** argv)
{
    if (argc > 1) {
        FILE* f = fopen(argv[1], "rb");
        if (!f) { printf("%s cannot be read\n", argv[1]); return 1; }
        std::string t;
        char b[4096];
        for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0; ) t.append(b, n);
        fclose(f);
        MenuWords w;
        printf("%d texts\n", w.load(t.data(), t.size()));
        std::string o;
        if (argc > 2) printf("%s\n", w.find(argv[2], o) ? o.c_str() : "(not there)");
        return 0;
    }
    menu_language();
    /* ---- joined letters ---- */
    SAME(codes(join("باب")), "FE91 FE8E FE8F");                          /* start, end, alone */
    SAME(codes(join("سلام")), "FEB3 FEFC FEE1");                         /* lam + alef after a joining letter */
    SAME(codes(join("لا")), "FEFB");
    SAME(codes(join("الأداء")), "FE8D FEF7 FEA9 FE8D FE80");
    SAME(codes(join("تعيين")), "FE97 FECC FEF4 FEF4 FEE6");
    SAME(codes(join("شيء")), "FEB7 FEF2 FE80");                         /* hamza joins to nothing */
    SAME(codes(join("مدّة")), "FEE3 FEAA 0651 FE93");                    /* a sign over a letter does not break the word */
    SAME(codes(join("قوّة")), "FED7 FEEE 0651 FE93");
    SAME(codes(join("لـ HUD")), "FEDF 0640 0020 0048 0055 0044");
    SAME(join("FSR 3.1"), "FSR 3.1");
    SAME(join(join("القوائم")), join("القوائم"));                        /* once is enough */
    CHECK(ar_has("a ب", "a ب" + strlen("a ب")) && !ar_has("a \xC3\xA9 \xC2\xB7 \xE2\x80\xB9", "a \xC3\xA9 \xC2\xB7 \xE2\x80\xB9" + 10));
    { const std::string j = join("ب"); CHECK(ar_has(j.data(), j.data() + j.size())); }

    /* ---- the order: letters are seen from the right to the left, so "أب" is seen as "بأ" ---- */
    SAME(seen("أب"), "بأ");
    SAME(seen("أب 60"), "60 بأ");
    SAME(seen("أب FSR 3.1 جد"), "دج FSR 3.1 بأ");
    SAME(seen("أب 1920 x 1080."), ".1920 x 1080 بأ");
    SAME(seen("أب 70%، ج"), "ج ،70% بأ");
    SAME(seen("أب +10 أو -5"), "-5 وأ +10 بأ");
    SAME(seen("أب 16:9 و4:3"), "4:3و 16:9 بأ");
    SAME(seen("أب (L2 / R2)"), "(L2 / R2) بأ");                          /* the brackets open to the right side of what they hold */
    SAME(seen("DLSS (NVIDIA RTX) أب"), "بأ DLSS (NVIDIA RTX)");
    SAME(seen("أب (جد) FSR"), "FSR (دج) بأ");
    SAME(seen("FSR، DLSS، أ"), "أ ،DLSS ،FSR");                           /* a list goes to the left */
    SAME(seen("F2 > أب"), "بأ < F2");                                     /* a path of pages too */
    SAME(seen("أب PS3_LANG=ar ج"), "ج PS3_LANG=ar بأ");
    SAME(seen("أب \"Play inFAMOUS 2\"."), ".\"Play inFAMOUS 2\" بأ");
    SAME(seen("DLSS (NVIDIA RTX) - 60 fps.", false), "DLSS (NVIDIA RTX) - 60 fps.");      /* a Latin line stays as it is */
    SAME(seen("(-SpuLighting) أ"), "أ (-SpuLighting)");
    SAME(seen("أ .iso أو (.pkg أو .rap)."), ".(.rap وأ .pkg) وأ .iso أ");             /* the dot of a file's ending stays with it */
    SAME(seen(""), "");
    SAME(seen("\xE2\x80\xB9", false), "\xE2\x80\xBA");                    /* the arrow at the start of a choice points outwards */
    SAME(seen("\xE2\x80\xB9 أب"), "بأ \xE2\x80\xBA");
    SAME(seen("L1", false), "L1");

    /* ---- words ---- */
    const char* file =
        "# a remark\n"
        "en: Quality\nar: الجودة\n\n"
        "en: Off\nar: معطّل\n"
        "en: Jump\nar: القفز\n"
        "en: Space\nar: المسافة\n"
        "en: Melee\nar: القتال\n"
        "en: A restart is needed to see a change.\nar: يلزم إعادة التشغيل.\n"
        "en: Instant (a short reload).\nar: فوري.\n"
        "en: 100% is the game's own camera.\nar: 100% هي كاميرا اللعبة.\n"
        "en: Two\\nlines\nar: سطران\\nهنا\n"
        "en: %.0f fps\nar: %.0f إطار\n"
        "en: Now %u x %u.\nar: الآن %u x %u.\n"
        "en: %s: %s cleared\nar: %1$s: مُسح %2$s\n"
        "en: No %s dub: the voices stay %s.\nar: الأصوات %2$s لأن %1$s غير موجودة.\n"
        "en: %s and %s\nar: %s و%s\n"
        "en: %s was set\nar: ضُبط %s\n"
        "en: (busiest thread %.0f%)\nar: (الخيط %.0f%)\r\n"
        "en: no translation\nar: \n";
    MenuWords w;
    std::string o;
    std::vector<std::string> told;
    w.gap = [&](const std::string& s) { told.push_back(s); };
    CHECK(w.empty());
    CHECK(w.load(file, strlen(file)) == 16);
    CHECK(w.find("Quality", o)); SAME(o, "الجودة");
    CHECK(w.find("  QUALITY ", o)); SAME(o, "  الجودة ");
    CHECK(w.find("100% is the game's own camera.", o)); SAME(o, "100% هي كاميرا اللعبة.");
    CHECK(w.find("Two\nlines", o)); SAME(o, "سطران\nهنا");
    CHECK(w.find("144 fps", o)); SAME(o, "144 إطار");
    CHECK(w.find("1,204 fps", o)); SAME(o, "1,204 إطار");
    CHECK(!w.find("1,20 fps", o) && !w.find("1,2045 fps", o));
    CHECK(w.find("Now 1920 x 1080. A restart is needed to see a change.", o)); SAME(o, "الآن 1920 x 1080. يلزم إعادة التشغيل.");
    CHECK(w.find("Jump: Space cleared", o)); SAME(o, "القفز: مُسح المسافة");
    CHECK(w.find("Jump: Space", o)); SAME(o, "القفز: المسافة");
    CHECK(w.find("Jump: 5", o)); SAME(o, "القفز: 5");
    CHECK(w.find("No Quality dub: the voices stay Off.", o)); SAME(o, "الأصوات معطّل لأن الجودة غير موجودة.");
    CHECK(w.find("Jump, Space and Melee", o)); SAME(o, "القفز، المسافة والقتال");
    CHECK(w.find("Jump, Space, Melee, Quality, Off, Jump, Space, DLSS, ...", o)); SAME(o, "القفز، المسافة، القتال، الجودة، معطّل، القفز، المسافة، DLSS، ...");
    CHECK(w.find("L1 · Jump", o)); SAME(o, "L1 · القفز");
    CHECK(!w.find("Jump, then something else", o));
    CHECK(w.find("PS3_LANG was set", o)); SAME(o, "ضُبط PS3_LANG");
    CHECK(w.find("(busiest thread 97%)", o)); SAME(o, "(الخيط 97%)");
    CHECK(w.find("Quality\nsomething else here", o)); SAME(o, "الجودة\nsomething else here");
    CHECK(!w.find("fps", o) && !w.find("x fps", o) && !w.find("60", o) && !w.find("", o) && !w.find("Qual", o));
    CHECK(!w.find("A long story of a man and his dog and all", o));
    CHECK(w.find("the game and its module", o));
    w.careful = true;
    CHECK(!w.find("the game and its module", o) && w.find("L1 and Jump", o));
    w.careful = false;
    {
        const char* two = "en: %s: %d of %d files, %s so far\nar: %s (%d من %d)، مضى %s\nen: progress: %d% %s\nar: التقدم %d%: %s\nen: Building\nar: البناء\n";
        MenuWords v;                                                      /* the form of which every word is known, before a longer one */
        CHECK(v.load(two, strlen(two)) == 3);
        CHECK(v.find("progress: 40% Building: 1204 of 2980 files, 3:05 so far", o)); SAME(o, "التقدم 40%: البناء (1204 من 2980)، مضى 3:05");
        CHECK(v.find("Other work: 1 of 2 files, 3:05 so far", o)); SAME(o, "Other work (1 من 2)، مضى 3:05");
        const char* why = "en: Held open (%s).\nar: مفتوح (%s).\nen: Close it.\nar: أغلقه.\nen: It was step %d (%s).\nar: الخطوة %d (%s).\nen: Building\nar: البناء\n";
        CHECK(v.load(why, strlen(why)) == 4);                             /* the words of the system end where their sentence does */
        CHECK(v.find("Held open (The file is used.). Close it. It was step 3 (building). Close it.", o));
        SAME(o, "مفتوح (The file is used.). أغلقه. الخطوة 3 (البناء). أغلقه.");
    }
    {                                                                      /* the same file in Chinese: no space between two of its letters */
        const char* zh = "en: Settings saved.\nzh: 设置已保存。\nen: The game goes on.\nzh: 游戏继续。\nen: %s is on %s.\nzh: 按键 %s 对应 %s 键。\nen: Jump\nzh: 跳跃\nen: Circle\nzh: 圆圈\n"
                         "en: Quality\nzh: 画质\nen: High\nzh: 高\nen: Sound\nzh: 声音\nen: About %d minutes%s, once.\nzh: 约 %d 分钟%s，只需一次。\nen: on this PC (%d cores)\nzh: （%d 核）\n";
        MenuWords v;
        CHECK(v.load(zh, strlen(zh)) == 10);
        CHECK(v.find("Settings saved. The game goes on.", o)); SAME(o, "设置已保存。游戏继续。");
        CHECK(v.find("Quality: High", o)); SAME(o, "画质：高");
        CHECK(v.find("Quality, Sound, L1", o)); SAME(o, "画质、声音、L1");
        CHECK(v.find("Circle is on Jump.", o)); SAME(o, "按键圆圈对应跳跃键。");
        CHECK(v.find("F5 is on Jump.", o)); SAME(o, "按键 F5 对应跳跃键。");
        CHECK(v.find("About 7 minutes on this PC (14 cores), once.", o)); SAME(o, "约 7 分钟（14 核），只需一次。");
        CHECK(v.find("About 7 minutes on Sunday, once.", o)); SAME(o, "约 7 分钟 on Sunday，只需一次。");
        CHECK(cn_break(0x4E00, 0x4E01) && !cn_break(0x4E00, 0xFF0C) && !cn_break(0xFF08, 0x4E00) && !cn_break('a', 'b') && !cn_break(0x4E00, '%') && cn_break(0x3002, 'A'));
        CHECK(cn_has("a中", "a中" + 4) && !cn_has("abc", "abc" + 3) && !cn_has("…“”", "…“”" + 9) && !cn_has("العربية", "العربية" + 14));
    }
    {                                                                      /* and in Portuguese: big letters for big letters, the English signs */
        const char* pt = "en: Settings saved.\npt: Ajustes salvos.\nen: The game goes on.\npt: O jogo continua.\nen: Audio and language\npt: Áudio e idioma\nen: High\npt: Alto\n"
                         "en: Quality\npt: Qualidade\nen: SAVE\npt: Salvo\nen: Reset options\npt: Redefinir opções ÷ não\nen: %s is already on %s\npt: %s já está em %s\nen: Jump\npt: Pular\n";
        MenuWords v;
        CHECK(v.load(pt, strlen(pt)) == 9);
        CHECK(v.find("Settings saved. The game goes on.", o)); SAME(o, "Ajustes salvos. O jogo continua.");
        CHECK(v.find("Quality: High", o)); SAME(o, "Qualidade: Alto");
        CHECK(v.find("Quality, High, L1", o)); SAME(o, "Qualidade, Alto, L1");
        CHECK(v.find("Quality, Jump, High", o) && !strcmp(v.comma(), ", ")); SAME(o, "Qualidade, Pular, Alto");
        CHECK(v.find("AUDIO AND LANGUAGE", o)); SAME(o, "ÁUDIO E IDIOMA");
        CHECK(v.find("audio and Language", o)); SAME(o, "Áudio e idioma");
        CHECK(v.find("RESET OPTIONS", o)); SAME(o, "REDEFINIR OPÇÕES ÷ NÃO");
        CHECK(v.find("SAVE", o)); SAME(o, "Salvo");
        CHECK(v.find("F5 is already on Jump", o)); SAME(o, "F5 já está em Pular");
        CHECK(pt_named("pt") && pt_named("pt-BR") && pt_named("pt_BR") && pt_named("pt-PT") && pt_named("brazilian") && pt_named("Portuguese") && !pt_named("pl") && !pt_named("p") && !pt_named("") && !pt_named(NULL));
    }
    {                                                                      /* and in Spanish */
        const char* es = "en: Reset options\nes: Restablecer opciones de año\nen: Quality\nes: Calidad\nen: High\nes: Alto\nen: Are you sure?\nes: ¿Seguro?\nen: Settings saved.\nes: Ajustes guardados.\n";
        MenuWords v;
        CHECK(v.load(es, strlen(es)) == 5 && !strcmp(v.comma(), ", "));
        CHECK(v.find("Quality: High", o)); SAME(o, "Calidad: Alto");
        CHECK(v.find("RESET OPTIONS", o)); SAME(o, "RESTABLECER OPCIONES DE AÑO");
        CHECK(v.find("Settings saved. Are you sure?", o)); SAME(o, "Ajustes guardados. ¿Seguro?");
        CHECK(es_named("es") && es_named("es-419") && es_named("es_MX") && es_named("ES") && es_named("spanish") && es_named("Latino"));
        CHECK(!es_named("est") && !es_named("english") && !es_named("en") && !es_named("e") && !es_named("latin") && !es_named("") && !es_named(NULL));
    }
    CHECK(!w.find_or_tell("Not there 12 times", o) && !w.find_or_tell("Not there 13 times", o));
    CHECK(told.size() == 1 && told[0] == "Not there 12 times");
    CHECK(!w.find_or_tell("DLSS", o) && !w.find_or_tell("C:\\games\\port", o) && told.size() == 1);
    { std::string deep;                                                    /* a long text that is not there costs no time */
      for (int i = 0; i < 60; i++) deep += "Some words here. ";
      CHECK(!w.find(deep, o)); }
    printf("%d checks, %d failed\n", g_n, g_bad);
    return g_bad;
}
