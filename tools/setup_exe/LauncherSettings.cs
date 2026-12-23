// LauncherSettings.cs -- the launcher's settings pages, built from the F2 menu's own table.
//
// settings_table.json (beside this file, embedded in Setup.exe by build.cmd) is what tools\check_settings_parity.py
// extracts from the in-game menu (engine\libs\video\vk_overlay_menu.inc, vk_overlay.cpp): its pages and their order,
// the "Advanced" sub-headings, each row's label, hint, kind, the settings.ini key(s) each choice writes, its default
// (tools\play.ps1's PS3_OVERLAY_DEFAULTS where it names one) and the Quality preset's levels. The launcher only draws
// those rows; it holds no list of its own, so the two cannot drift: refresh the copy with
//     python -I tools\check_settings_parity.py --out tools\setup_exe\settings_table.json
// What stays here is what a table cannot say: the lists read from the player's disc and packs folder (languages,
// texture packs), which rows grey out while another is off, input.toml's mouse lines, and what a launcher can do for
// an action row (open the mods folder, open Setup, reset the lighting) -- the rest say "in game (F2)".
// C# 5 (build.cmd), as SetupWizard.cs.

using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Web.Script.Serialization;

namespace Inf2Setup
{
    // ------------------------------------------------------------------ the table (settings_table.json)

    sealed class SChoice
    {
        public string Label;
        public Dictionary<string, string> Writes = new Dictionary<string, string>();
    }

    sealed class SRow
    {
        public string Key, Page, Section, Label, Kind, Hint, Dynamic;
        public bool Advanced, GameOnly, Preset;
        public string[] Ini = new string[0];
        public List<SChoice> Choices = new List<SChoice>();
        public Dictionary<string, string> On, Off, Writes;
        public Dictionary<string, string> Default = new Dictionary<string, string>();
        public double Min, Max, Step = 1, Scale = 1;
        public string Format = "%d";
    }

    sealed class SPage
    {
        public string Name, Key;
        public bool GameOnly;
        public List<KeyValuePair<string, List<string>>> Sections = new List<KeyValuePair<string, List<string>>>();
    }

    sealed class SPreset
    {
        public string Ini = "PS3_QUALITY_PRESET", Custom = "custom";
        public List<string> Levels = new List<string>();
        // row key -> level -> the keys it writes (and "label", the row's choice name)
        public Dictionary<string, Dictionary<string, Dictionary<string, string>>> Rows = new Dictionary<string, Dictionary<string, Dictionary<string, string>>>();
    }

    sealed class STable
    {
        public readonly List<SPage> Pages = new List<SPage>();
        public readonly Dictionary<string, SRow> Rows = new Dictionary<string, SRow>();
        public SPreset Preset;

        public static STable Load()
        {
            STable t = new STable();
            try
            {
                string json = null;
                using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream("settings_table.json"))
                    if (s != null) using (StreamReader r = new StreamReader(s)) json = r.ReadToEnd();
                if (json == null) return t;
                JavaScriptSerializer js = new JavaScriptSerializer();
                js.MaxJsonLength = 16 << 20;
                Dictionary<string, object> d = (Dictionary<string, object>)js.DeserializeObject(json);
                foreach (object po in List(d, "pages"))
                {
                    Dictionary<string, object> p = (Dictionary<string, object>)po;
                    SPage pg = new SPage();
                    pg.Name = Str(p, "name"); pg.Key = Str(p, "key"); pg.GameOnly = Bool(p, "game_only");
                    foreach (object so in List(p, "sections"))
                    {
                        Dictionary<string, object> s = (Dictionary<string, object>)so;
                        List<string> keys = new List<string>();
                        foreach (object k in List(s, "rows")) keys.Add(Convert.ToString(k, CultureInfo.InvariantCulture));
                        pg.Sections.Add(new KeyValuePair<string, List<string>>(Str(s, "heading"), keys));
                    }
                    t.Pages.Add(pg);
                }
                foreach (object ro in List(d, "rows"))
                {
                    Dictionary<string, object> r = (Dictionary<string, object>)ro;
                    if (!r.ContainsKey("kind")) continue;          // a second place for a row (its "also_on")
                    SRow row = new SRow();
                    row.Key = Str(r, "key"); row.Page = Str(r, "page"); row.Section = Str(r, "section");
                    row.Label = Str(r, "label"); row.Kind = Str(r, "kind"); row.Hint = Str(r, "hint") ?? "";
                    row.Dynamic = Str(r, "dynamic");
                    row.Advanced = Bool(r, "advanced"); row.GameOnly = Bool(r, "game_only"); row.Preset = Bool(r, "preset");
                    object ini; r.TryGetValue("ini", out ini);
                    if (ini is string) row.Ini = new string[] { (string)ini };
                    else if (ini is IEnumerable) { List<string> l = new List<string>(); foreach (object o in (IEnumerable)ini) l.Add(Convert.ToString(o, CultureInfo.InvariantCulture)); row.Ini = l.ToArray(); }
                    foreach (object co in List(r, "choices"))
                    {
                        Dictionary<string, object> c = (Dictionary<string, object>)co;
                        SChoice ch = new SChoice();
                        ch.Label = Str(c, "label");
                        ch.Writes = Map(c, "writes");
                        row.Choices.Add(ch);
                    }
                    row.On = Map(r, "on"); row.Off = Map(r, "off"); row.Writes = Map(r, "writes");
                    object def; r.TryGetValue("default", out def);
                    if (def is string && row.Ini.Length > 0) row.Default[row.Ini[0]] = (string)def;
                    else if (def is Dictionary<string, object>) row.Default = Map(r, "default");
                    row.Min = Num(r, "min", 0); row.Max = Num(r, "max", 100); row.Step = Num(r, "step", 1); row.Scale = Num(r, "scale", 1);
                    row.Format = Str(r, "format") ?? "%d";
                    if (!t.Rows.ContainsKey(row.Key)) t.Rows[row.Key] = row;
                }
                object pre;
                if (d.TryGetValue("preset", out pre) && pre is Dictionary<string, object>)
                {
                    Dictionary<string, object> p = (Dictionary<string, object>)pre;
                    SPreset ps = new SPreset();
                    ps.Ini = Str(p, "ini") ?? ps.Ini; ps.Custom = Str(p, "custom") ?? ps.Custom;
                    foreach (object l in List(p, "levels")) ps.Levels.Add(Convert.ToString(l, CultureInfo.InvariantCulture));
                    object rows;
                    if (p.TryGetValue("rows", out rows) && rows is Dictionary<string, object>)
                        foreach (KeyValuePair<string, object> kv in (Dictionary<string, object>)rows)
                        {
                            Dictionary<string, Dictionary<string, string>> byLevel = new Dictionary<string, Dictionary<string, string>>();
                            foreach (KeyValuePair<string, object> lv in (Dictionary<string, object>)kv.Value)
                                byLevel[lv.Key] = Map((Dictionary<string, object>)kv.Value, lv.Key);
                            ps.Rows[kv.Key] = byLevel;
                        }
                    if (ps.Levels.Count > 0) t.Preset = ps;
                }
            }
            catch (Exception) { }
            return t;
        }

        static IEnumerable List(Dictionary<string, object> d, string k)
        {
            object o;
            return d.TryGetValue(k, out o) && o is IEnumerable && !(o is string) ? (IEnumerable)o : new object[0];
        }
        static string Str(Dictionary<string, object> d, string k)
        {
            object o;
            return d.TryGetValue(k, out o) && o != null ? Convert.ToString(o, CultureInfo.InvariantCulture) : null;
        }
        static bool Bool(Dictionary<string, object> d, string k) { object o; return d.TryGetValue(k, out o) && o is bool && (bool)o; }
        static double Num(Dictionary<string, object> d, string k, double def)
        {
            object o;
            return d.TryGetValue(k, out o) && o != null ? Convert.ToDouble(o, CultureInfo.InvariantCulture) : def;
        }
        static Dictionary<string, string> Map(Dictionary<string, object> d, string k)
        {
            Dictionary<string, string> m = new Dictionary<string, string>();
            object o;
            if (d.TryGetValue(k, out o) && o is Dictionary<string, object>)
                foreach (KeyValuePair<string, object> kv in (Dictionary<string, object>)o)
                    m[kv.Key] = kv.Value == null ? null : Convert.ToString(kv.Value, CultureInfo.InvariantCulture);
            return m;
        }
    }

    // ------------------------------------------------------------------ the rows, from the table

    sealed partial class ComicView
    {
        STable table;

        // vk_overlay.cpp kLang: the setting's name (PS3_VOICE_LANG / PS3_TEXT_LANG), PS3_LANG's code, the menu's word
        static readonly string[,] Langs = {
            { "english", "en", "English" }, { "british", "en-gb", "UK English" }, { "french", "fr", "French" },
            { "german", "de", "German" }, { "italian", "it", "Italian" }, { "spanish", "es-es", "Spanish (Spain)" },
            { "latino", "es-419", "Latin-American Spanish" }, { "portuguese", "pt-pt", "Portuguese (Portugal)" },
            { "brazilian", "pt-br", "Brazilian Portuguese" }, { "dutch", "nl", "Dutch" }, { "polish", "pl", "Polish" },
            { "russian", "ru", "Russian" }, { "turkish", "tr", "Turkish" }, { "finnish", "fi", "Finnish" },
            { "swedish", "sv", "Swedish" }, { "danish", "da", "Danish" }, { "norwegian", "no", "Norwegian" },
            { "japanese", "ja", "Japanese" }, { "korean", "ko", "Korean" }, { "chinese", "zh-t", "Chinese (traditional)" },
            { "chinese_s", "zh-s", "Chinese (simplified)" } };

        // names some settings also take (the engine reads them; the menu writes the numbers)
        static readonly Dictionary<string, Dictionary<string, string>> Alias = new Dictionary<string, Dictionary<string, string>>
        {
            { "PS3RECOMP_DETAIL_DISTANCE", new Dictionary<string, string> { { "low", "0.70" }, { "normal", "1.00" }, { "high", "1.50" }, { "ultra", "2.50" } } },
            { "PS3RECOMP_RENDER_SCALE", new Dictionary<string, string> { { "720p", "1" }, { "native", "1" }, { "1080p", "1.5" }, { "1440p", "2" }, { "4k", "3" }, { "2160p", "3" } } },
            { "PS3RECOMP_UPSCALE_MODE", new Dictionary<string, string> { { "native", "100" }, { "dlaa", "100" }, { "0", "off" } } },
            { "PS3RECOMP_UPSCALER", new Dictionary<string, string> { { "fsr", "fsr1" }, { "fsr2", "fsr3" }, { "0", "auto" }, { "1", "fsr1" }, { "2", "fsr3" }, { "3", "dlss" } } },
            { "PS3RECOMP_AA", new Dictionary<string, string> { { "3", "smaat" }, { "2", "smaa" }, { "1", "fxaa" }, { "0", "off" }, { "", "off" } } },
            { "PS3RECOMP_MSAA", new Dictionary<string, string> { { "0", "off" }, { "", "off" }, { "2x", "2" }, { "4x", "4" } } },
            { "PS3RECOMP_DOF", new Dictionary<string, string> { { "gameplay", "play" }, { "2", "play" } } },
            { "PS3_OVERLAY_THEME", new Dictionary<string, string> { { "1", "infamous" }, { "red", "infamous" }, { "0", "hero" } } },
            { "PS3_MOUSE_MODE", new Dictionary<string, string> { { "1", "direct" }, { "0", "stick" } } },
        };

        // A row that is greyed while another is off (F2's .off()): the row, the other row's key, the value(s) that turn it off
        static readonly string[][] DimRules = {
            new string[] { "uptech", "PS3RECOMP_UPSCALE_MODE", "off" },
            new string[] { "rumbleS", "PS3_RUMBLE", "0" },
            new string[] { "aim", "PS3_MOUSE_MODE", "stick" },
            new string[] { "mapmouse", "PS3_MAP_ALT_MK", "0" },
        };

        void MakePages()
        {
            table = STable.Load();
            foreach (SPage sp in table.Pages)
            {
                LPage p = Page(sp.Name);
                p.GameOnly = sp.GameOnly;
                if (sp.GameOnly)
                {
                    LRow r = new LRow();
                    r.Label = sp.Name + " are in the game"; r.Info = true;
                    r.Help = sp.Name + " come from the running game: press F2 there.";
                    r.Value = delegate { return "IN GAME (F2)"; };
                    p.Rows.Add(r);
                    continue;
                }
                foreach (KeyValuePair<string, List<string>> sec in sp.Sections)
                {
                    List<LRow> rows = new List<LRow>();
                    foreach (string k in sec.Value)
                    {
                        SRow sr;
                        if (!table.Rows.TryGetValue(k, out sr)) continue;   // "(the mods' own rows)" and the like: the game's lists
                        LRow r = Build(sr);
                        if (r != null) rows.Add(r);
                    }
                    if (rows.Count == 0) continue;
                    if (!string.IsNullOrEmpty(sec.Key)) { LRow h = new LRow(); h.Label = sec.Key; h.Heading = true; h.Help = ""; p.Rows.Add(h); }
                    p.Rows.AddRange(rows);
                }
            }
        }

        // the value the game uses for a key: the file's line, else the table's default for it
        string Cur(SRow r, string key)
        {
            string v = ini.Get(key);
            if (v == null) { string d; if (r.Default.TryGetValue(key, out d)) v = d; }
            if (v == null) v = Toml(key);
            return v;
        }

        // input.toml's [mouse] lines: what the game uses when settings.ini has no PS3_MOUSE_* line (cellPad.c)
        string Toml(string key)
        {
            string tk = key == "PS3_MOUSE_SENS" ? "sensitivity" : key == "PS3_MOUSE_AIM_SENS" ? "aim_sensitivity" :
                        key == "PS3_MOUSE_INVERT_Y" ? "invert_y" : key == "PS3_MOUSE_MODE" ? "mouse_mode" : null;
            if (tk == null) return null;
            string t = InputToml(tk, null);
            if (t == "true") return "1";
            if (t == "false") return "0";
            return t;
        }

        string InputToml(string key, string def)
        {
            try
            {
                string f = Path.Combine(root, "input.toml");
                if (!File.Exists(f)) return def;
                bool inMouse = false;
                foreach (string l in File.ReadAllLines(f))
                {
                    string t = l.Trim();
                    int hash = t.IndexOf('#');
                    if (hash >= 0) t = t.Substring(0, hash).Trim();
                    if (t.StartsWith("[")) { inMouse = t == "[mouse]"; continue; }
                    int eq = t.IndexOf('=');
                    if (inMouse && eq > 0 && t.Substring(0, eq).Trim() == key) return t.Substring(eq + 1).Trim().Trim('"').ToLowerInvariant();
                }
            }
            catch (Exception) { }
            return def;
        }

        static string Norm(string key, string v)
        {
            if (v == null) return "";
            string t = v.Trim();
            Dictionary<string, string> a;
            string n;
            if (Alias.TryGetValue(key, out a) && a.TryGetValue(t.ToLowerInvariant(), out n)) return n;
            return t;
        }

        static bool Same(string key, string a, string b)
        {
            a = Norm(key, a); b = Norm(key, b);
            double x, y;
            if (double.TryParse(a, NumberStyles.Float, CultureInfo.InvariantCulture, out x) &&
                double.TryParse(b, NumberStyles.Float, CultureInfo.InvariantCulture, out y)) return Math.Abs(x - y) < 1e-6;
            return string.Equals(a, b, StringComparison.OrdinalIgnoreCase);
        }

        bool Matches(SRow r, Dictionary<string, string> writes)
        {
            if (writes == null || writes.Count == 0) return false;
            foreach (KeyValuePair<string, string> kv in writes)
                if (kv.Key != "label" && !Same(kv.Key, Cur(r, kv.Key), kv.Value)) return false;
            return true;
        }

        void Write(Dictionary<string, string> writes)
        {
            foreach (KeyValuePair<string, string> kv in writes)
                if (kv.Key != "label") ini.Set(kv.Key, kv.Value ?? "");
        }

        LRow Build(SRow sr)
        {
            if (sr.Kind == "info" || sr.Kind == "list") return null;   // the About lines, the game's own lists
            LRow r = new LRow();
            // a label the game makes at run time ("What's new in v0.6.4") has none in the table
            r.Label = !string.IsNullOrEmpty(sr.Label) ? sr.Label : sr.Key == "notes" ? "What's new" : sr.Key;
            r.Help = sr.Hint; r.Keys = sr.Ini;
            if (sr.GameOnly || (sr.Kind == "action" && !LauncherAction(sr, r)))
            {
                r.GameOnly = true;
                r.Value = delegate { return "IN GAME (F2)"; };
                r.Help = sr.Hint + " (Only while the game runs: F2 there.)";
                r.Keys = new string[0];
                return r;
            }
            if (sr.Kind == "action") return r;
            if (table.Preset != null && sr.Ini.Length == 1 && sr.Ini[0] == table.Preset.Ini) return PresetRow(sr, r);
            if (sr.Dynamic != null) DynamicChoices(sr);
            switch (sr.Kind)
            {
                case "choice":
                    r.Value = delegate
                    {
                        int i = ChoiceIndex(sr);
                        if (i >= 0) return sr.Choices[i].Label;
                        string v = sr.Ini.Length > 0 ? Cur(sr, sr.Ini[0]) : null;
                        return (string.IsNullOrEmpty(v) ? "?" : v) + " (custom)";
                    };
                    r.Step = delegate(int d)
                    {
                        int n = sr.Choices.Count;
                        if (n == 0) return;
                        int i = ChoiceIndex(sr);
                        i = i < 0 ? 0 : ((i + d) % n + n) % n;
                        Write(sr.Choices[i].Writes);
                        ByHand(sr);
                    };
                    break;
                case "toggle":
                    r.Value = delegate { return ToggleOn(sr) ? "On" : "Off"; };
                    r.Step = delegate(int d) { Write(ToggleOn(sr) ? sr.Off : sr.On); ByHand(sr); };
                    break;
                case "slider":
                    r.Value = delegate { return SliderText(sr, SliderNow(sr)); };
                    r.Step = delegate(int d)
                    {
                        int x = SliderNext(SliderNow(sr), d, (int)sr.Min, (int)sr.Max, Math.Max(1, (int)sr.Step));
                        double v = x * sr.Scale;
                        ini.Set(sr.Ini[0], sr.Format == "%d" ? ((int)Math.Round(v)).ToString(CultureInfo.InvariantCulture) : v.ToString("0.00", CultureInfo.InvariantCulture));
                        ByHand(sr);
                    };
                    break;
                default:
                    return null;
            }
            foreach (string[] rule in DimRules)
                if (rule[0] == sr.Key)
                {
                    string key = rule[1], off = rule[2];
                    r.Dim = delegate { SRow o = RowFor(key); return Same(key, o != null ? Cur(o, key) : ini.Get(key), off); };
                }
            return r;
        }

        SRow RowFor(string iniKey)
        {
            foreach (SRow s in table.Rows.Values) if (Array.IndexOf(s.Ini, iniKey) >= 0) return s;
            return null;
        }

        int ChoiceIndex(SRow sr)
        {
            for (int i = 0; i < sr.Choices.Count; i++) if (Matches(sr, sr.Choices[i].Writes)) return i;
            return -1;
        }

        bool ToggleOn(SRow sr)
        {
            if (sr.Ini.Length == 0) return false;
            string k = sr.Ini[0], v = Cur(sr, k);
            if (string.IsNullOrEmpty(v)) return false;
            string off; sr.Off.TryGetValue(k, out off);
            if (off != null && Same(k, v, off)) return false;
            return v != "0" && !string.Equals(v, "off", StringComparison.OrdinalIgnoreCase);
        }

        int SliderNow(SRow sr)
        {
            double v;
            string s = Norm(sr.Ini[0], Cur(sr, sr.Ini[0]));
            if (!double.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out v)) v = sr.Min * sr.Scale;
            int x = (int)Math.Round(v / sr.Scale);
            return Math.Max((int)sr.Min, Math.Min((int)sr.Max, x));
        }

        static string SliderText(SRow sr, int x)
        {
            if (sr.Min < 0) return x == 0 ? "Off" : (x > 0 ? "+" : "") + x;    // the tone sliders
            if (x == 0 && sr.Key == "sharpen") return "Off";
            return x + "%";
        }

        // a quality row changed by hand: the preset says Custom (F2's rule)
        void ByHand(SRow sr)
        {
            if (table.Preset == null) return;
            if (string.Equals(ini.Get(table.Preset.Ini), "auto", StringComparison.OrdinalIgnoreCase))
            {   // Auto stays; this row is the player's from now on (the game reads the list)
                if (!sr.Preset && sr.Key != "soft" && sr.Key != "hdtex") return;
                string h = ini.Get("PS3_QUALITY_HAND") ?? "";
                if (("," + h + ",").IndexOf("," + sr.Key + ",", StringComparison.Ordinal) < 0)
                    ini.Set("PS3_QUALITY_HAND", h.Length == 0 ? sr.Key : h + "," + sr.Key);
            }
            else if (sr.Preset) ini.Set(table.Preset.Ini, table.Preset.Custom);
        }

        // what a launcher can do for an action row; false = only in the game
        bool LauncherAction(SRow sr, LRow r)
        {
            if (sr.Writes != null && sr.Writes.Count > 0)
            {
                r.Value = delegate { return "RESET"; };
                List<string> keys = new List<string>(sr.Writes.Keys);
                r.Keys = keys.ToArray();
                r.Click = delegate { Write(sr.Writes); Say(sr.Label + ": done. The game uses it when it starts."); };
                return true;
            }
            switch (sr.Key)
            {
                case "folder":
                    r.Value = delegate { int n = ModsOn(); return n == 0 ? "OPEN" : "OPEN (" + n + " ON)"; };
                    r.Click = OpenMods;
                    return true;
                case "scan":
                    r.Value = delegate { return "AT START"; };
                    r.Click = delegate { Say("The game reads the mods folder each time it starts: nothing to do here."); };
                    return true;
                case "check":
                    r.Value = delegate { return "OPEN SETUP"; };
                    r.Click = OpenWizard;
                    return true;
            }
            return false;
        }

        // Quality preset: Low / Medium / High / Ultra set the [P] rows; Custom as soon as one of them differs (or the
        // player changed one by hand: PS3_QUALITY_PRESET=custom). Nothing saved: the level the rows match, else Custom.
        LRow PresetRow(SRow sr, LRow r)
        {
            SPreset ps = table.Preset;
            r.Keys = new string[] { ps.Ini };
            Func<int> level = delegate
            {
                string saved = ini.Get(ps.Ini);
                if (saved != null)
                {
                    int i = ps.Levels.FindIndex(delegate(string l) { return string.Equals(l, saved, StringComparison.OrdinalIgnoreCase); });
                    return i >= 0 && PresetMatches(ps.Levels[i]) ? i : -1;
                }
                for (int i = 0; i < ps.Levels.Count; i++) if (PresetMatches(ps.Levels[i])) return i;
                return -1;
            };
            r.Value = delegate
            {
                int i = level();
                if (i < 0 && string.Equals(ini.Get(ps.Ini), "auto", StringComparison.OrdinalIgnoreCase)) return "Auto";   // picked at the game's start
                return i >= 0 && i < sr.Choices.Count ? sr.Choices[i].Label : "Custom";
            };
            r.HelpNow = delegate
            {
                int i = level();
                string lv = i >= 0 ? ps.Levels[i] : ps.Levels[Math.Min(2, ps.Levels.Count - 1)];
                List<string> parts = new List<string>();
                foreach (KeyValuePair<string, Dictionary<string, Dictionary<string, string>>> kv in ps.Rows)
                {
                    SRow pr; Dictionary<string, string> w; string lab;
                    if (!table.Rows.TryGetValue(kv.Key, out pr) || !kv.Value.TryGetValue(lv, out w)) continue;
                    w.TryGetValue("label", out lab);
                    parts.Add(pr.Label + " " + (lab ?? "?"));
                }
                return sr.Hint + " " + (i >= 0 ? "Now: " : "High sets: ") + string.Join(", ", parts.ToArray()) + ".";
            };
            r.Step = delegate(int d)
            {
                int n = ps.Levels.Count, i = level();
                i = i < 0 ? (d > 0 ? 0 : n - 1) : ((i + d) % n + n) % n;
                string lv = ps.Levels[i];
                foreach (Dictionary<string, Dictionary<string, string>> byLevel in ps.Rows.Values)
                {
                    Dictionary<string, string> w;
                    if (byLevel.TryGetValue(lv, out w)) Write(w);
                }
                ini.Set(ps.Ini, lv);
            };
            return r;
        }

        bool PresetMatches(string lv)
        {
            foreach (KeyValuePair<string, Dictionary<string, Dictionary<string, string>>> kv in table.Preset.Rows)
            {
                SRow pr; Dictionary<string, string> w;
                if (!table.Rows.TryGetValue(kv.Key, out pr) || !kv.Value.TryGetValue(lv, out w)) continue;
                if (!Matches(pr, w)) return false;
            }
            return true;
        }

        // the lists F2 makes at run time: this copy's languages (USRDIR\cache\psarc: <name>_text.psarc, the dubs'
        // <name>.psarc beside it) and the texture packs (the game's texpacks folder)
        void DynamicChoices(SRow sr)
        {
            string key = sr.Ini.Length > 0 ? sr.Ini[0] : "";
            sr.Choices.Clear();
            if (key == "PS3_MODS")
            {
                Add(sr, "Off", key, "");
                try
                {
                    string exeDir = Path.GetDirectoryName(Util.BuiltExe(root));
                    foreach (string c in new string[] { Path.Combine(exeDir, "texpacks"), Path.GetFullPath(Path.Combine(exeDir, "..\\..\\texpacks")) })
                    {
                        if (!Directory.Exists(c)) continue;
                        foreach (string d in Directory.GetDirectories(c))
                        {
                            string n = Path.GetFileName(d);
                            if (!n.StartsWith(".") && !n.StartsWith("_")) Add(sr, n, key, n);
                        }
                        break;
                    }
                }
                catch (Exception) { }
                return;
            }
            List<string> text = new List<string>(), voice = new List<string>();
            try
            {
                string dir = Path.Combine(LauncherArt.GameDir(root), "USRDIR\\cache\\psarc");
                if (Directory.Exists(dir))
                    foreach (string f in Directory.GetFiles(dir, "*_text.psarc"))
                    {
                        string n = Path.GetFileName(f);
                        n = n.Substring(0, n.Length - "_text.psarc".Length);
                        text.Add(n);
                        if (File.Exists(Path.Combine(dir, n + ".psarc"))) voice.Add(n);
                    }
            }
            catch (Exception) { }
            if (key == "PS3_LANG")
            {
                Add(sr, "Automatic", key, "auto");
                for (int i = 0; i < Langs.GetLength(0); i++)
                    if (text.Count == 0 || Has(text, Langs[i, 0])) Add(sr, Langs[i, 2], key, Langs[i, 1]);
                return;
            }
            List<string> have = key == "PS3_VOICE_LANG" ? voice : text;
            Add(sr, "As game", key, "same");
            List<string> known = new List<string>();
            for (int i = 0; i < Langs.GetLength(0); i++)
                if (Has(have, Langs[i, 0])) { Add(sr, Langs[i, 2], key, Langs[i, 0]); known.Add(Langs[i, 0]); }
            foreach (string h in have) if (!Has(known, h)) Add(sr, h, key, h);
        }

        static bool Has(List<string> l, string s) { return l.Exists(delegate(string x) { return string.Equals(x, s, StringComparison.OrdinalIgnoreCase); }); }

        static void Add(SRow sr, string label, string key, string value)
        {
            SChoice c = new SChoice();
            c.Label = label;
            c.Writes[key] = value;
            sr.Choices.Add(c);
        }
    }
}
