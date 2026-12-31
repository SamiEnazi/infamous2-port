// settings.cpp -- see settings.h.
#include "settings.h"
#include "fonts.h"
#include "lang.h"
#include "../../engine/libs/video/vk_overlay_lang.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
namespace fs = std::filesystem;

// ---------------------------------------------------------------- JSON (our own table only: well formed)

struct Json
{
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double n = 0;
    std::string s;                                    // a String, or a Number as it was written
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;      // in the file's order

    const Json& operator[](const char* k) const
    {
        static const Json none;
        for (const auto& m : o) if (m.first == k) return m.second;
        return none;
    }
    std::string Str() const { return type == Bool ? (b ? "1" : "0") : s; }
};

struct Reader
{
    const char* p;
    const char* end;
    void Space() { while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++; }
    bool Eat(char c) { Space(); if (p < end && *p == c) { p++; return true; } return false; }
    std::string Text()
    {
        std::string s;
        while (p < end && *p != '"')
        {
            if (*p != '\\') { s += *p++; continue; }
            if (++p >= end) break;
            char c = *p++;
            if (c == 'n') s += '\n';
            else if (c == 't') s += '\t';
            else if (c == 'u' && end - p >= 4)
            {
                unsigned u = (unsigned)std::strtoul(std::string(p, 4).c_str(), nullptr, 16);
                p += 4;
                if (u < 0x80) s += (char)u;
                else if (u < 0x800) { s += (char)(0xC0 | u >> 6); s += (char)(0x80 | (u & 63)); }
                else { s += (char)(0xE0 | u >> 12); s += (char)(0x80 | (u >> 6 & 63)); s += (char)(0x80 | (u & 63)); }
            }
            else s += c;
        }
        if (p < end) p++;
        return s;
    }
    Json Value()
    {
        Json j;
        Space();
        if (p >= end) return j;
        if (*p == '"') { p++; j.type = Json::String; j.s = Text(); }
        else if (*p == '{')
        {
            p++; j.type = Json::Object;
            while (!Eat('}') && p < end)
            {
                if (!Eat('"')) break;
                std::string k = Text();
                Eat(':');
                j.o.emplace_back(k, Value());
                Eat(',');
            }
        }
        else if (*p == '[')
        {
            p++; j.type = Json::Array;
            while (!Eat(']') && p < end) { j.a.push_back(Value()); Eat(','); }
        }
        else
        {
            const char* from = p;
            while (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r') p++;
            std::string w(from, p);
            if (w == "true" || w == "false") { j.type = Json::Bool; j.b = w == "true"; }
            else if (w != "null") { j.type = Json::Number; j.s = w; j.n = std::atof(w.c_str()); }
            if (p == from) p++;   // never stands still
        }
        return j;
    }
};

static Writes Map(const Json& j)
{
    Writes w;
    for (const auto& m : j.o) w.emplace_back(m.first, m.second.Str());
    return w;
}

// ---------------------------------------------------------------- small things

static std::string Lower(std::string s)
{
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return s;
}

static std::string Trim(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r\""), b = s.find_last_not_of(" \t\r\"");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static std::vector<std::string> FileLines(const std::string& path)
{
    std::vector<std::string> out;
    std::ifstream f(fs::u8path(path), std::ios::binary);
    for (std::string l; std::getline(f, l);)
    {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        out.push_back(l);
    }
    if (!out.empty() && out[0].rfind("\xEF\xBB\xBF", 0) == 0) out[0].erase(0, 3);
    return out;
}

static bool Number(const std::string& s, double* v)
{
    char* e = nullptr;
    *v = std::strtod(s.c_str(), &e);
    return !s.empty() && e && !*e;
}

// names some settings also take (the engine reads them; the menu writes the second)
static std::string Norm(const std::string& key, const std::string& value)
{
    static const char* const alias[][3] = {
        { "PS3RECOMP_DETAIL_DISTANCE", "low", "0.70" }, { "PS3RECOMP_DETAIL_DISTANCE", "normal", "1.00" },
        { "PS3RECOMP_DETAIL_DISTANCE", "high", "1.50" }, { "PS3RECOMP_DETAIL_DISTANCE", "ultra", "2.50" },
        { "PS3RECOMP_RENDER_SCALE", "720p", "1" }, { "PS3RECOMP_RENDER_SCALE", "native", "1" },
        { "PS3RECOMP_RENDER_SCALE", "1080p", "1.5" }, { "PS3RECOMP_RENDER_SCALE", "1440p", "2" },
        { "PS3RECOMP_RENDER_SCALE", "4k", "3" }, { "PS3RECOMP_RENDER_SCALE", "2160p", "3" },
        { "PS3RECOMP_UPSCALE_MODE", "native", "100" }, { "PS3RECOMP_UPSCALE_MODE", "dlaa", "100" },
        { "PS3RECOMP_UPSCALE_MODE", "0", "off" }, { "PS3RECOMP_UPSCALER", "fsr", "fsr1" },
        { "PS3RECOMP_UPSCALER", "fsr2", "fsr3" }, { "PS3RECOMP_UPSCALER", "0", "auto" },
        { "PS3RECOMP_UPSCALER", "1", "fsr1" }, { "PS3RECOMP_UPSCALER", "2", "fsr3" }, { "PS3RECOMP_UPSCALER", "3", "dlss" },
        { "PS3RECOMP_AA", "3", "smaat" }, { "PS3RECOMP_AA", "2", "smaa" }, { "PS3RECOMP_AA", "1", "fxaa" }, { "PS3RECOMP_AA", "0", "off" }, { "PS3RECOMP_AA", "", "off" },
        { "PS3RECOMP_MSAA", "0", "off" }, { "PS3RECOMP_MSAA", "", "off" }, { "PS3RECOMP_MSAA", "2x", "2" }, { "PS3RECOMP_MSAA", "4x", "4" },
        { "PS3RECOMP_DOF", "gameplay", "play" }, { "PS3RECOMP_DOF", "2", "play" },
        { "PS3_OVERLAY_THEME", "1", "infamous" }, { "PS3_OVERLAY_THEME", "red", "infamous" }, { "PS3_OVERLAY_THEME", "0", "hero" },
        { "PS3_MOUSE_MODE", "1", "direct" }, { "PS3_MOUSE_MODE", "0", "stick" },
    };
    std::string v = Trim(value), l = Lower(v);
    for (const auto& a : alias) if (key == a[0] && l == a[1]) return a[2];
    return v;
}

static bool Same(const std::string& key, const std::string& x, const std::string& y)
{
    std::string a = Norm(key, x), b = Norm(key, y);
    double u, v;
    if (Number(a, &u) && Number(b, &v)) return std::fabs(u - v) < 1e-6;
    return Lower(a) == Lower(b);
}

// ---------------------------------------------------------------- settings.ini

static bool IsLine(const std::string& l, const std::string& key)
{
    size_t a = l.find_first_not_of(" \t");
    return a != std::string::npos && l.compare(a, key.size(), key) == 0 && a + key.size() < l.size() && l[a + key.size()] == '=';
}

void Settings::Reread() { lines = FileLines(root + "/settings.ini"); }

bool Settings::Has(const std::string& key) const
{
    for (const std::string& l : lines) if (IsLine(l, key)) return true;
    return false;
}

std::string Settings::Get(const std::string& key) const
{
    for (const std::string& l : lines) if (IsLine(l, key)) return Trim(l.substr(l.find('=') + 1));
    return "";
}

bool Settings::On(const std::string& key, bool def) const { std::string v = Get(key); return v.empty() ? def : v != "0"; }

void Settings::Put(const std::string& key, const std::string& value)
{
    bool done = false;
    for (std::string& l : lines) if (IsLine(l, key)) { l = key + "=" + value; done = true; }
    if (!done) lines.push_back(key + "=" + value);
}

void Settings::Put(const Writes& w) { for (const auto& m : w) if (m.first != "label") Put(m.first, m.second); }

// the player's other lines stay as they are; written beside it and then put in its place, so it is never half a file
void Settings::Save()
{
#ifdef _WIN32
    const char* const nl = "\r\n";
#else
    const char* const nl = "\n";
#endif
    fs::path to = fs::u8path(root + "/settings.ini"), tmp = fs::u8path(root + "/settings.ini.new");
    std::error_code e;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        for (const std::string& l : lines) f << l << nl;
        f.flush();
        saved = f.good();
    }
    if (saved) { fs::rename(tmp, to, e); saved = !e; }
    if (!saved) fs::remove(tmp, e);
}

void Settings::Set(const std::string& key, const std::string& value) { Reread(); Put(key, value); Save(); }

// ---------------------------------------------------------------- the table

static const char* const Langs[][3] = {   // the setting's name, PS3_LANG's code, the menu's word (vk_overlay.cpp kLang)
    { "english", "en", "English" }, { "british", "en-gb", "UK English" }, { "french", "fr", "French" },
    { "german", "de", "German" }, { "italian", "it", "Italian" }, { "spanish", "es-es", "Spanish (Spain)" },
    { "latino", "es-419", "Latin-American Spanish" }, { "portuguese", "pt-pt", "Portuguese (Portugal)" },
    { "brazilian", "pt-br", "Brazilian Portuguese" }, { "dutch", "nl", "Dutch" }, { "polish", "pl", "Polish" },
    { "russian", "ru", "Russian" }, { "turkish", "tr", "Turkish" }, { "finnish", "fi", "Finnish" },
    { "swedish", "sv", "Swedish" }, { "danish", "da", "Danish" }, { "norwegian", "no", "Norwegian" },
    { "japanese", "ja", "Japanese" }, { "korean", "ko", "Korean" }, { "chinese", "zh-t", "Chinese (traditional)" },
    { "chinese_s", "zh-s", "Chinese (simplified)" } };
static const char* const ArabicPack = "/assets/lang/ar/game.pak";   // the port's own Arabic text: on no disc, for every one

// the lists F2 makes at run time: this copy's languages, the texture packs
void Settings::FillDynamic(SettingRow& r)
{
    std::string key = r.ini.empty() ? "" : r.ini[0];
    std::error_code e;
    r.choices.clear();
    auto add = [&](const std::string& label, const std::string& value) { r.choices.push_back({ label, { { key, value } } }); };
    if (key == "PS3_MODS")
    {
        add("Off", "");
        for (const char* d : { "/work/port/build/texpacks", "/work/texpacks" })
        {
            fs::path dir = fs::u8path(root + d);
            if (!fs::is_directory(dir, e)) continue;
            for (const auto& f : fs::directory_iterator(dir, e))
            {
                std::string n = f.path().filename().u8string();
                if (f.is_directory(e) && n[0] != '.' && n[0] != '_') add(n, n);
            }
            break;
        }
        return;
    }
    std::set<std::string> text, voice;
    for (const char* d : { "/game/disc/PS3_GAME/USRDIR/cache/psarc", "/game/psn/USRDIR/cache/psarc", "/game/psn/PS3_GAME/USRDIR/cache/psarc" })
    {
        fs::path dir = fs::u8path(root + d);
        if (!fs::is_directory(dir, e)) continue;
        for (const auto& f : fs::directory_iterator(dir, e))
        {
            std::string n = f.path().filename().u8string(), tail = "_text.psarc";
            if (n.size() <= tail.size() || n.compare(n.size() - tail.size(), tail.size(), tail)) continue;
            n.resize(n.size() - tail.size());
            text.insert(Lower(n));
            if (fs::exists(dir / fs::u8path(n + ".psarc"), e)) voice.insert(Lower(n));
        }
        break;
    }
    if (key == "PS3_LANG")
    {
        add("Automatic", "auto");
        for (const auto& l : Langs) if (text.empty() || text.count(l[0])) add(l[2], l[1]);
        return;
    }
    std::set<std::string>& have = key == "PS3_VOICE_LANG" ? voice : text;
    add("As game", "same");
    if (key == "PS3_TEXT_LANG" && !text.empty() && fs::exists(fs::u8path(root + ArabicPack), e)) add("Arabic", "arabic");
    for (const auto& l : Langs) if (have.erase(l[0])) add(l[2], l[0]);
    for (const std::string& h : have) add(h, h);
}

bool Settings::Load(const std::string& r)
{
    root = r;
    Reread();
    size_t size = 0;
    const char* text = (const char*)Fonts_Data(DataSettings, &size);
    if (!text) return false;
    Reader rd = { text, text + size };
    Json t = rd.Value();
    rows.clear(); pages.clear(); order.clear(); levels.clear(); presetRows.clear();

    for (const Json& j : t["rows"].a)
    {
        std::string kind = j["kind"].s, key = j["key"].s;
        if (kind.empty() || kind == "info" || kind == "list" || rows.count(key)) continue;
        SettingRow w;
        w.key = key; w.label = j["label"].s; w.hint = j["hint"].s; w.preset = j["preset"].b;
        if (w.label.empty()) w.label = key == "notes" ? "What's new" : key;
        if (j["ini"].type == Json::String) w.ini.push_back(j["ini"].s);
        for (const Json& i : j["ini"].a) w.ini.push_back(i.s);
        for (const Json& c : j["choices"].a) w.choices.push_back({ c["label"].s, Map(c["writes"]) });
        w.on = Map(j["on"]); w.off = Map(j["off"]); w.writes = Map(j["writes"]);
        if (j["default"].type == Json::Object) for (const auto& m : j["default"].o) w.defaults[m.first] = m.second.Str();
        else if (j["default"].type == Json::String && !w.ini.empty()) w.defaults[w.ini[0]] = j["default"].s;
        if (j["min"].type == Json::Number) w.min = j["min"].n;
        if (j["max"].type == Json::Number) w.max = j["max"].n;
        if (j["step"].type == Json::Number) w.step = j["step"].n;
        if (j["scale"].type == Json::Number) w.scale = j["scale"].n;
        w.whole = j["format"].s.empty() || j["format"].s == "%d";
        if (j["game_only"].b) w.kind = SettingRow::InGame;
        else if (kind == "choice") { w.kind = SettingRow::Choice; if (j["dynamic"].type == Json::String) FillDynamic(w); }
        else if (kind == "toggle") w.kind = SettingRow::Toggle;
        else if (kind == "slider") w.kind = SettingRow::Slider;
        else if (!w.writes.empty()) w.kind = SettingRow::Reset;
        else if (key == "folder") w.kind = SettingRow::OpenMods;
        else if (key == "check") w.kind = SettingRow::OpenUpdate;
        else w.kind = SettingRow::InGame;
        rows[key] = w;
    }
    for (const Json& j : t["pages"].a)
    {
        if (j["game_only"].b) continue;          // Cheats, Trophies: the running game's lists
        SettingPage p;
        p.name = j["name"].s;
        for (const Json& s : j["sections"].a)
        {
            std::vector<std::string> in;
            for (const Json& k : s["rows"].a) if (rows.count(k.s)) in.push_back(k.s);
            if (in.empty()) continue;
            if (!s["heading"].s.empty()) p.rows.push_back("#" + s["heading"].s);
            p.rows.insert(p.rows.end(), in.begin(), in.end());
        }
        if (!p.rows.empty()) pages.push_back(p);
    }
    const Json& ps = t["preset"];
    if (!ps["ini"].s.empty()) presetIni = ps["ini"].s;
    if (!ps["custom"].s.empty()) presetCustom = ps["custom"].s;
    for (const Json& l : ps["levels"].a) levels.push_back(l.s);
    for (const auto& m : ps["rows"].o) for (const auto& l : m.second.o) presetRows[m.first][l.first] = Map(l.second);
    return !pages.empty();
}

const SettingRow* Settings::Row(const std::string& key) const
{
    auto i = rows.find(key);
    return i == rows.end() ? nullptr : &i->second;
}

// ---------------------------------------------------------------- what a row shows, and its next value

// the value the game uses: settings.ini's line, else input.toml's [mouse] line (cellPad.c), else the table's default
std::string Settings::Current(const SettingRow& r, const std::string& key) const
{
    if (Has(key)) return Get(key);
    const char* toml = key == "PS3_MOUSE_SENS" ? "sensitivity" : key == "PS3_MOUSE_AIM_SENS" ? "aim_sensitivity" :
                       key == "PS3_MOUSE_INVERT_Y" ? "invert_y" : key == "PS3_MOUSE_MODE" ? "mouse_mode" : nullptr;
    auto d = r.defaults.find(key);
    if (d != r.defaults.end() && !d->second.empty()) return d->second;
    if (toml)
    {
        bool in = false;
        for (std::string l : FileLines(root + "/input.toml"))
        {
            l = Trim(l.substr(0, l.find('#')));
            if (!l.empty() && l[0] == '[') { in = l == "[mouse]"; continue; }
            size_t q = l.find('=');
            if (!in || q == std::string::npos || Trim(l.substr(0, q)) != toml) continue;
            std::string v = Lower(Trim(l.substr(q + 1)));
            return v == "true" ? "1" : v == "false" ? "0" : v;
        }
    }
    return "";
}

bool Settings::Matches(const SettingRow& r, const Writes& w) const
{
    bool any = false;
    for (const auto& m : w)
    {
        if (m.first == "label") continue;
        any = true;
        if (!Same(m.first, Current(r, m.first), m.second)) return false;
    }
    return any;
}

bool Settings::PresetMatches(const std::string& level) const
{
    for (const auto& p : presetRows)
    {
        const SettingRow* r = Row(p.first);
        auto w = p.second.find(level);
        if (r && w != p.second.end() && !Matches(*r, w->second)) return false;
    }
    return true;
}

int Settings::Level() const   // -1: Custom
{
    std::string s = Lower(Get(presetIni));
    for (size_t i = 0; i < levels.size(); i++)
        if (s.empty() ? PresetMatches(levels[i]) : s == Lower(levels[i])) return PresetMatches(levels[i]) ? (int)i : -1;
    return -1;
}

int Settings::Index(const SettingRow& r) const
{
    for (size_t i = 0; i < r.choices.size(); i++) if (Matches(r, r.choices[i].second)) return (int)i;
    return -1;
}

static bool ToggleOn(const SettingRow& r, const std::string& v)
{
    if (v.empty() || v == "0" || Lower(v) == "off") return false;
    for (const auto& m : r.off) if (m.first == r.ini[0] && Same(m.first, v, m.second)) return false;
    return true;
}

static int SliderNow(const SettingRow& r, const std::string& value)
{
    double v;
    if (!Number(Norm(r.ini[0], value), &v)) v = r.min * r.scale;
    return (int)std::max(r.min, std::min(r.max, (double)std::lround(v / r.scale)));
}

std::string Settings::Value(const SettingRow& r) const
{
    switch (r.kind)
    {
    case SettingRow::Choice:
    {
        if (r.ini.size() == 1 && r.ini[0] == presetIni && !levels.empty())
        {
            int l = Level();
            if (l < 0 && Lower(Get(presetIni)) == "auto") return "Auto";   // the game picks the level at its start
            return l >= 0 && l < (int)r.choices.size() ? r.choices[(size_t)l].first : "Custom";
        }
        int i = Index(r);
        if (i >= 0) return r.choices[(size_t)i].first;
        std::string v = r.ini.empty() ? "" : Current(r, r.ini[0]);
        return (v.empty() ? "?" : v) + " (custom)";
    }
    case SettingRow::Toggle: return ToggleOn(r, Current(r, r.ini[0])) ? "On" : "Off";
    case SettingRow::Slider:
    {
        int x = SliderNow(r, Current(r, r.ini[0]));
        if (r.min < 0) return x == 0 ? "Off" : (x > 0 ? "+" : "") + std::to_string(x);
        if (x == 0 && r.key == "sharpen") return "Off";
        return std::to_string(x) + "%";
    }
    case SettingRow::Reset: return "Reset";
    case SettingRow::OpenMods: return "Open";
    case SettingRow::OpenUpdate: return "Update";
    default: return "In game (F2)";
    }
}

std::string Settings::Help(const SettingRow& r) const
{
    if (r.kind == SettingRow::InGame) return r.hint + " Only while the game runs: press F2 there.";
    if (r.key == "menulang") return Tr(r.hint) + Gap() + Tr("Automatic: Arabic when the game's text is Arabic, Portuguese or Spanish when the game's text or the PC is, Chinese when the PC is, else English.");
    if (r.kind != SettingRow::Choice || r.ini.size() != 1 || r.ini[0] != presetIni || levels.empty()) return r.hint;
    int l = Level();
    std::string lv = levels[l >= 0 ? (size_t)l : std::min<size_t>(2, levels.size() - 1)], s;
    for (const auto& p : presetRows)
    {
        const SettingRow* q = Row(p.first);
        auto w = p.second.find(lv);
        if (!q || w == p.second.end()) continue;
        for (const auto& m : w->second) if (m.first == "label") s += (s.empty() ? "" : vk_ov_comma()) + Tr(q->label) + " " + Tr(m.second);
    }
    return Tr(r.hint) + Gap() + Tr(l >= 0 ? "Now:" : "High sets:") + Gap() + s + (Gap().empty() ? "\xE3\x80\x82" : ".");
}

bool Settings::Dim(const SettingRow& r) const
{
    static const char* const rules[][3] = { { "uptech", "PS3RECOMP_UPSCALE_MODE", "off" }, { "rumbleS", "PS3_RUMBLE", "0" },
                                            { "aim", "PS3_MOUSE_MODE", "stick" }, { "mapmouse", "PS3_MAP_ALT_MK", "0" } };
    for (const auto& d : rules)
        if (r.key == d[0])
            for (const auto& o : rows)
                if (std::find(o.second.ini.begin(), o.second.ini.end(), d[1]) != o.second.ini.end())
                    return Same(d[1], Current(o.second, d[1]), d[2]);
    return false;
}

void Settings::Step(const SettingRow& r, int dir)
{
    Reread();
    if (r.kind == SettingRow::Choice && !r.choices.empty())
    {
        bool preset = r.ini.size() == 1 && r.ini[0] == presetIni && !levels.empty();
        int n = preset ? (int)levels.size() : (int)r.choices.size(), i = preset ? Level() : Index(r);
        i = i < 0 ? (dir > 0 ? 0 : n - 1) : ((i + dir) % n + n) % n;
        if (preset)
        {
            for (const auto& p : presetRows) { auto w = p.second.find(levels[(size_t)i]); if (w != p.second.end()) Put(w->second); }
            Put(presetIni, levels[(size_t)i]);
        }
        else Put(r.choices[(size_t)i].second);
    }
    else if (r.kind == SettingRow::Toggle) Put(ToggleOn(r, Current(r, r.ini[0])) ? r.off : r.on);
    else if (r.kind == SettingRow::Slider)
    {
        int s = std::max(1, (int)r.step), x = SliderNow(r, Current(r, r.ini[0]));
        // to the next stop of the step; round from one end to the other
        int y = dir > 0 ? (int)(std::floor((double)x / s) + 1) * s : (int)(std::ceil((double)x / s) - 1) * s;
        if (x == (int)r.max && dir > 0) y = (int)r.min;
        else if (x == (int)r.min && dir < 0) y = (int)r.max;
        y = std::max((int)r.min, std::min((int)r.max, y));
        char text[32];
        if (r.whole) snprintf(text, sizeof text, "%d", (int)std::lround(y * r.scale));
        else snprintf(text, sizeof text, "%.2f", y * r.scale);
        Put(r.ini[0], text);
    }
    else if (r.kind == SettingRow::Reset) Put(r.writes);
    else return;
    const bool isPresetRow = r.ini.size() == 1 && r.ini[0] == presetIni;
    if (isPresetRow) Put("PS3_QUALITY_HAND", "");   // a level picked afresh sets everything
    else if (Lower(Get(presetIni)) == "auto")
    {   // Auto stays; this row is the player's from now on (the game reads the list)
        if (r.preset || r.key == "soft" || r.key == "hdtex")
        {
            std::string h = Get("PS3_QUALITY_HAND");
            if (("," + h + ",").find("," + r.key + ",") == std::string::npos)
                Put("PS3_QUALITY_HAND", h.empty() ? r.key : h + "," + r.key);
        }
    }
    else if (r.preset) Put(presetIni, presetCustom);   // a quality row changed by hand: the preset says Custom
    Save();
}

// the rows' lines go, so the game's own defaults apply again, as for a player who never changed them
void Settings::ResetPage(const SettingPage& p)
{
    Reread();
    std::set<std::string> keys;
    for (const std::string& k : p.rows)
    {
        const SettingRow* r = Row(k);
        if (!r || r->kind == SettingRow::InGame) continue;
        keys.insert(r->ini.begin(), r->ini.end());
        if (r->preset) keys.insert(presetIni);   // ("custom" no longer: the preset shows the level the rows match)
        for (const auto& c : r->choices) for (const auto& m : c.second) keys.insert(m.first);
        for (const Writes* w : { &r->on, &r->off, &r->writes }) for (const auto& m : *w) keys.insert(m.first);
    }
    lines.erase(std::remove_if(lines.begin(), lines.end(), [&](const std::string& l) {
        size_t q = l.find('=');
        return q != std::string::npos && keys.count(Trim(l.substr(0, q))) > 0;
    }), lines.end());
    Save();
}
