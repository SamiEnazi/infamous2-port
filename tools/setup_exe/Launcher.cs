// Launcher.cs -- the game launcher of the inFAMOUS 2 Windows port ("Living comic"): Setup.exe --launcher [--folder <port>].
//
// The desktop shortcut starts it (tools\shortcut.ps1). It shows comic art taken from the player's own game at run time
// (none is shipped: class LauncherArt extracts it once into work\launcher_art with BinkReader.cs), lets the player change
// the main settings of the in-game F2 menu before playing, and starts the game the way the shortcut did before:
// powershell -File tools\play.ps1, minimized. The launcher closes once the game's process is there.
//   - The settings are lines of <port>\settings.ini (class SettingsIni), the same KEY=value lines the F2 menu writes
//     (engine\libs\video\vk_overlay.cpp kVar, vk_overlay_menu.inc for the names and values); the player's other lines
//     are kept. The game reads the file at its start.
//   - "Repair / update" opens the Setup wizard (SetupWizard.cs) for the same folder. A folder whose game is not built
//     yet opens the wizard at once (Program.Main).
//   - The art (class LauncherArt): the logo from focus_intro_loop.bik, a 45 s loop of v_00_intro_montage_g.bik as
//     12 fps JPEGs and four stills, in <port>\work\launcher_art with a stamp file (art.txt). Until that is done, and for
//     every piece that failed, the game's PIC1.PNG is the left side's picture and the page has no panels.
// The settings' pages come from the F2 menu's own table (LauncherSettings.cs, settings_table.json).
// One double-buffered control (ComicView) paints everything with GDI+ in the design's 1100 x 640 space
// (work\launcher_design\b_comic.html), scaled for the screen's DPI: the video loop (decoded and scaled on a thread of its
// own, class LoopPlayer: 12 fps, 6 when the window is not in front, paused when it is minimized), the left side's
// foreground (the halftone dots and the vignette, logo, captions, the PLAY burst) and the right side's page,
// each cached as a bitmap and drawn again only when it changes.
// The drawing pieces it shares with the Setup wizard (palette, burst, captions, panels, halftone) are in Comic.cs.
// C# 5 (build.cmd), as SetupWizard.cs. Fonts: the open fonts Setup.exe carries (class Fonts, Comic.cs).

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Drawing.Text;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;

namespace Inf2Setup
{
    static class Launcher
    {
        // root: a port folder with a built game (Program.Main checks it)
        public static int Run(string root, string exeDir)
        {
            bool first;
            using (Mutex m = new Mutex(true, "inFAMOUS2-port-launcher-" + Util.Hash(root.ToLowerInvariant()), out first))
            {
                if (!first) return 3;   // already open for this folder
                using (LauncherForm f = new LauncherForm(root, exeDir)) Application.Run(f);
                return 0;
            }
        }
    }

    // ------------------------------------------------------------------ settings.ini

    // <port>\settings.ini: KEY=value lines (the F2 menu's file). A change rewrites only its own line; every other line
    // (comments, the player's own, the cheats') stays as it was.
    sealed class SettingsIni
    {
        readonly string path;
        public SettingsIni(string root) { path = Path.Combine(root, "settings.ini"); }

        public string Get(string key)
        {
            try
            {
                if (!File.Exists(path)) return null;
                foreach (string l in File.ReadAllLines(path))
                {
                    string t = l.Trim();
                    if (t.StartsWith(key + "=", StringComparison.Ordinal)) return t.Substring(key.Length + 1).Trim().Trim('"');
                }
            }
            catch (Exception) { }
            return null;
        }

        public bool On(string key, bool def)
        {
            string v = Get(key);
            return string.IsNullOrEmpty(v) ? def : v != "0";
        }

        public bool Set(string key, string value)
        {
            try
            {
                List<string> lines = File.Exists(path) ? new List<string>(File.ReadAllLines(path)) : new List<string>();
                bool done = false;
                for (int i = 0; i < lines.Count; i++)
                    if (lines[i].TrimStart().StartsWith(key + "=", StringComparison.Ordinal)) { lines[i] = key + "=" + value; done = true; }
                if (!done) lines.Add(key + "=" + value);
                File.WriteAllLines(path, lines.ToArray());
                return true;
            }
            catch (Exception) { return false; }
        }

        // "Reset to defaults": the keys' lines go, so the game's (and tools\play.ps1's) defaults apply again, as for a
        // player who never changed them.
        public bool Remove(ICollection<string> keys)
        {
            try
            {
                if (!File.Exists(path)) return true;
                List<string> lines = new List<string>(File.ReadAllLines(path));
                int n = lines.RemoveAll(delegate(string l)
                {
                    string t = l.TrimStart();
                    int eq = t.IndexOf('=');
                    return eq > 0 && keys.Contains(t.Substring(0, eq).TrimEnd());
                });
                if (n > 0) File.WriteAllLines(path, lines.ToArray());
                return true;
            }
            catch (Exception) { return false; }
        }
    }

    // One settings row: its label and one-line help (the F2 menu's words), the pill's text, and what a click does.
    sealed class LRow
    {
        public string Label, Help;
        public Func<string> Value;
        public Action<int> Step;          // +1 the next value, -1 the one before
        public Action Click;              // instead of Step (Mods: the folder)
        public Func<bool> Dim;            // greyed: not used now (Upscaler while Upscaler quality is Off)
        public string[] Keys = new string[0];   // its settings.ini lines (Reset to defaults)
        public Func<string> HelpNow;      // help that depends on the values (the Quality preset's "Now: ...")
        public bool Heading;              // a sub-heading line ("Advanced"), not a setting
        public bool Info;                 // a line to read (a page only the game has)
        public bool GameOnly;             // works only while the game runs: greyed, "in game (F2)"
    }

    // One page of settings (a tab), as the F2 menu groups them.
    sealed class LPage
    {
        public string Name;
        public bool GameOnly;             // Cheats, Trophies: the running game's lists
        public readonly List<LRow> Rows = new List<LRow>();
        public LPage(string name) { Name = name; }
    }

    // ------------------------------------------------------------------ the art, from the player's own game

    static class LauncherArt
    {
        // the first line of art.txt; a new value makes every install extract again (a change to what is extracted)
        public const string Stamp = "launcher-art 1";
        const double LoopSec = 45, LoopFps = 12;
        const int LoopW = 640;
        public static readonly string[] Stills = { "eyes", "beast", "zeke", "team" };
        // the stills: the montage at 36 s (glowing eyes) and 102 s (the team with the orb), the empire video at 54 s
        // (the fire beast) and 72 s (Zeke)

        public static string Dir(string root) { return Path.Combine(root, "work\\launcher_art"); }
        public static string LoopDir(string root) { return Path.Combine(Dir(root), "loop"); }
        public static string LogoPath(string root) { return Path.Combine(Dir(root), "logo.png"); }
        public static string StillPath(string root, string name) { return Path.Combine(Dir(root), name + ".jpg"); }

        // game\disc (a junction to the player's game, or its copy): a disc's PS3_GAME, or a PSN copy's title folder
        public static string GameDir(string root)
        {
            string d = Path.Combine(root, "game\\disc");
            string ps3 = Path.Combine(d, "PS3_GAME");
            return Directory.Exists(ps3) ? ps3 : d;
        }
        // a game folder the player picked (Setup, before the port is there): its PS3_GAME, or a PSN copy's title folder;
        // null for a disc image or a package (nothing to read before the build unpacks it)
        public static string GameDirOf(string pick)
        {
            try
            {
                if (string.IsNullOrEmpty(pick) || !Directory.Exists(pick)) return null;
                string ps3 = Path.Combine(pick, "PS3_GAME");
                return Directory.Exists(ps3) ? ps3 : pick;
            }
            catch (Exception) { return null; }
        }
        public static string Movie(string root, string name) { return MovieIn(GameDir(root), name); }
        public static string MovieIn(string gameDir, string name) { return Path.Combine(gameDir, "USRDIR\\movies\\cutscene\\" + name + ".bik"); }
        public static string Pic1(string root) { return Pic1In(GameDir(root)); }
        public static string Pic1In(string gameDir)
        {
            try { string p = Path.Combine(gameDir, "PIC1.PNG"); return File.Exists(p) ? p : null; }
            catch (Exception) { return null; }
        }

        // art.txt: the stamp line, then "ok" or "failed: <why>"; null = not made yet (or by an older Setup)
        public static string State(string root)
        {
            try
            {
                string f = Path.Combine(Dir(root), "art.txt");
                if (!File.Exists(f)) return null;
                string[] l = File.ReadAllLines(f);
                if (l.Length >= 2 && l[0] == Stamp) return l[1];
            }
            catch (Exception) { }
            return null;
        }

        public static bool CanMake(string root) { return CanMakeIn(GameDir(root)); }
        public static bool CanMakeIn(string gameDir)
        {
            try { return gameDir != null && File.Exists(MovieIn(gameDir, "v_00_intro_montage_g")); } catch (Exception) { return false; }
        }

        public static string[] LoopFrames(string root)
        {
            try
            {
                string d = LoopDir(root);
                if (!Directory.Exists(d)) return new string[0];
                string[] f = Directory.GetFiles(d, "*.jpg");
                Array.Sort(f, StringComparer.OrdinalIgnoreCase);
                return f;
            }
            catch (Exception) { return new string[0]; }
        }

        // Everything: the logo, then ONE forward pass through each video (its only keyframe is frame 0, so a still at
        // 102 s costs a decode from the start): the montage gives the loop and two stills, the empire video two more.
        // progress(0..100). Returns art.txt's state, or null when cancelled (no stamp: made again next time). A piece
        // that fails is left out; the others are kept.
        public static string Make(string root, Action<int> progress, Func<bool> cancelled) { return Make(root, GameDir(root), progress, cancelled); }

        // The same from a game folder that is not the port's game\disc yet (Setup: the player's pick, read in place).
        public static string Make(string root, string gameDir, Action<int> progress, Func<bool> cancelled)
        {
            string dir = Dir(root);
            try
            {
                if (Directory.Exists(dir)) Directory.Delete(dir, true);
                Directory.CreateDirectory(LoopDir(root));
            }
            catch (Exception ex) { return Finish(root, "failed: " + ex.Message); }
            List<string> errs = new List<string>();
            progress(1);
            try { using (Bitmap lg = LogoFrom(gameDir)) lg.Save(LogoPath(root), ImageFormat.Png); } catch (Exception ex) { errs.Add("logo: " + ex.Message); }
            progress(3);
            if (cancelled()) return null;
            string loopDir = LoopDir(root);
            int loopN = 0;
            try
            {
                Bitmap small = null;
                try
                {
                    bool done = Pass(MovieIn(gameDir, "v_00_intro_montage_g"), new double[] { 36, 102 }, new string[] { "eyes", "team" }, SaveStill(root), LoopSec,
                        delegate(int k, Bitmap full)
                        {
                            if (small == null) small = new Bitmap(LoopW, Math.Max(1, (int)Math.Round((double)LoopW * full.Height / full.Width)), PixelFormat.Format24bppRgb);
                            using (Graphics g = Graphics.FromImage(small))
                            using (ImageAttributes ia = Gfx.Clamp())
                            {
                                g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                                g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                                g.CompositingMode = CompositingMode.SourceCopy;
                                g.DrawImage(full, new Rectangle(0, 0, small.Width, small.Height), 0, 0, full.Width, full.Height, GraphicsUnit.Pixel, ia);
                            }
                            SaveJpeg(small, Path.Combine(loopDir, k.ToString("0000", CultureInfo.InvariantCulture) + ".jpg"), 82);
                            loopN++;
                        },
                        delegate(double f) { progress(3 + (int)(f * 67)); }, cancelled, errs);
                    if (!done) return null;
                }
                finally { if (small != null) small.Dispose(); }
            }
            catch (Exception ex) { errs.Add("montage: " + ex.Message); }
            if (loopN < 12) errs.Add("loop: only " + loopN + " frames");
            if (cancelled()) return null;
            try
            {
                if (!Pass(MovieIn(gameDir, "v_01_empire_g"), new double[] { 54, 72 }, new string[] { "beast", "zeke" }, SaveStill(root), 0, null,
                          delegate(double f) { progress(70 + (int)(f * 30)); }, cancelled, errs)) return null;
            }
            catch (Exception ex) { errs.Add("empire: " + ex.Message); }
            progress(100);
            return Finish(root, errs.Count == 0 ? "ok" : "failed: " + string.Join("; ", errs.ToArray()));
        }

        // One pass from frame 0: ReadFrame at the frames wanted (the stills, saved as <name>.jpg, and the loop's frames
        // at LoopFps for loopSec, handed to loopGot), SkipFrame for the rest. False when cancelled.
        static Action<string, Bitmap> SaveStill(string root)
        {
            return delegate(string name, Bitmap full) { SaveJpeg(full, StillPath(root, name), 88); };
        }

        // The stills alone, in memory: the logo and the four pictures, for Setup before the port's folder is there (no
        // file is written: game art is kept only in a port's work\launcher_art). Null when cancelled; a piece that
        // failed is missing. About 20 s, as Make.
        public static Dictionary<string, Bitmap> StillsInMemory(string gameDir, Func<bool> cancelled)
        {
            Dictionary<string, Bitmap> got = new Dictionary<string, Bitmap>();
            List<string> errs = new List<string>();
            Action<string, Bitmap> keep = delegate(string name, Bitmap full)
            {
                int w = Math.Min(960, full.Width), h = Math.Max(1, (int)Math.Round((double)w * full.Height / full.Width));
                Bitmap b = new Bitmap(w, h, PixelFormat.Format24bppRgb);
                using (Graphics g = Graphics.FromImage(b))
                {
                    g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                    g.DrawImage(full, new Rectangle(0, 0, w, h), 0, 0, full.Width, full.Height, GraphicsUnit.Pixel);
                }
                got[name] = b;
            };
            try { got["logo"] = LogoFrom(gameDir); } catch (Exception) { }
            if (cancelled()) return null;
            try
            {
                if (!Pass(MovieIn(gameDir, "v_00_intro_montage_g"), new double[] { 36, 102 }, new string[] { "eyes", "team" }, keep, 0, null,
                          delegate(double f) { }, cancelled, errs)) return null;
                if (!Pass(MovieIn(gameDir, "v_01_empire_g"), new double[] { 54, 72 }, new string[] { "beast", "zeke" }, keep, 0, null,
                          delegate(double f) { }, cancelled, errs)) return null;
            }
            catch (Exception) { }
            return got;
        }

        static bool Pass(string bik, double[] stillSec, string[] stillName, Action<string, Bitmap> still, double loopSec, Action<int, Bitmap> loopGot,
                         Action<double> prog, Func<bool> cancelled, List<string> errs)
        {
            using (BinkReader r = BinkReader.Open(bik))
            {
                double fps = r.Fps;
                int n = r.FrameCount, last = -1;
                Dictionary<int, List<int>> loopAt = new Dictionary<int, List<int>>();
                if (loopGot != null)
                    for (int k = 0; ; k++)
                    {
                        double t = k / LoopFps;
                        if (t >= loopSec - 1e-9) break;
                        int fi = (int)Math.Floor(t * fps + 1e-6);
                        if (fi >= n) break;
                        List<int> l;
                        if (!loopAt.TryGetValue(fi, out l)) loopAt[fi] = l = new List<int>();
                        l.Add(k);
                        last = Math.Max(last, fi);
                    }
                int[] stillFi = new int[stillSec.Length];
                bool[] done = new bool[stillSec.Length];
                for (int i = 0; i < stillSec.Length; i++)
                {
                    stillFi[i] = Math.Max(0, Math.Min(n - 1, (int)Math.Floor(stillSec[i] * fps + 1e-6)));
                    last = Math.Max(last, stillFi[i]);
                }
                using (Bitmap full = new Bitmap(r.Width, r.Height, PixelFormat.Format24bppRgb))
                    for (int f = 0; f <= last; f++)
                    {
                        if ((f & 7) == 0)
                        {
                            if (cancelled()) return false;
                            prog(f / (double)(last + 1));
                        }
                        bool want = loopAt.ContainsKey(f) || Array.IndexOf(stillFi, f) >= 0;
                        if (!want) { if (!r.SkipFrame()) break; continue; }
                        if (!r.ReadFrame(full)) break;
                        List<int> ks;
                        if (loopAt.TryGetValue(f, out ks)) foreach (int k in ks) loopGot(k, full);
                        for (int i = 0; i < stillFi.Length; i++)
                            if (stillFi[i] == f)
                                try { still(stillName[i], full); done[i] = true; }
                                catch (Exception ex) { errs.Add(stillName[i] + ": " + ex.Message); }
                    }
                for (int i = 0; i < stillName.Length; i++)
                    if (!done[i] && !errs.Exists(delegate(string e) { return e.StartsWith(stillName[i] + ":"); }))
                        errs.Add(stillName[i] + ": the video ended first");
                return true;
            }
        }

        static string Finish(string root, string state)
        {
            try
            {
                Directory.CreateDirectory(Dir(root));
                File.WriteAllLines(Path.Combine(Dir(root), "art.txt"), new string[] { Stamp, state.Replace('\r', ' ').Replace('\n', ' ') });
            }
            catch (Exception) { }
            return state;
        }

        // The title's logo at 2 s of the focus intro (white and red on black), cut out; its black made see-through:
        // alpha from the brightest channel, the colour brought back up (drawn over the video it looks like the
        // design's screen blend).
        static Bitmap LogoFrom(string gameDir)
        {
            using (Bitmap f = BinkReader.FrameAt(MovieIn(gameDir, "focus_intro_loop"), 2.0))
            {
                if (f == null) throw new Exception("no frame");
                float kx = f.Width / 1280f, ky = f.Height / 720f;
                Rectangle src = new Rectangle((int)(280 * kx), (int)(190 * ky), (int)(720 * kx), (int)(220 * ky));
                Bitmap c = new Bitmap(src.Width, src.Height, PixelFormat.Format32bppArgb);
                using (Graphics g = Graphics.FromImage(c))
                {
                    g.CompositingMode = CompositingMode.SourceCopy;
                    g.DrawImage(f, new Rectangle(0, 0, src.Width, src.Height), src, GraphicsUnit.Pixel);
                }
                KeyBlack(c);
                return c;
            }
        }

        static void KeyBlack(Bitmap b)
        {
            int w = b.Width, h = b.Height;
            BitmapData d = b.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.ReadWrite, PixelFormat.Format32bppArgb);
            try
            {
                int[] px = new int[w];
                for (int y = 0; y < h; y++)
                {
                    IntPtr row = new IntPtr(d.Scan0.ToInt64() + (long)y * d.Stride);
                    Marshal.Copy(row, px, 0, w);
                    for (int x = 0; x < w; x++)
                    {
                        int p = px[x], r = (p >> 16) & 255, g = (p >> 8) & 255, bl = p & 255;
                        int m = Math.Max(r, Math.Max(g, bl));
                        int a = m <= 14 ? 0 : Math.Min(255, (m - 14) * 255 / 200);   // the video's near-black noise goes clear
                        if (a == 0) { px[x] = 0; continue; }
                        r = Math.Min(255, r * 255 / m); g = Math.Min(255, g * 255 / m); bl = Math.Min(255, bl * 255 / m);
                        px[x] = (a << 24) | (r << 16) | (g << 8) | bl;
                    }
                    Marshal.Copy(px, 0, row, w);
                }
            }
            finally { b.UnlockBits(d); }
        }

        static void SaveJpeg(Bitmap b, string path, int quality)
        {
            ImageCodecInfo jpg = null;
            foreach (ImageCodecInfo c in ImageCodecInfo.GetImageEncoders()) if (c.FormatID == ImageFormat.Jpeg.Guid) jpg = c;
            if (jpg == null) { b.Save(path, ImageFormat.Jpeg); return; }
            using (EncoderParameters ps = new EncoderParameters(1))
            {
                ps.Param[0] = new EncoderParameter(System.Drawing.Imaging.Encoder.Quality, (long)quality);
                b.Save(path, jpg, ps);
            }
        }

        // A picture read whole into memory (the file is not kept open), or null.
        public static Bitmap Load(string path)
        {
            try
            {
                if (string.IsNullOrEmpty(path) || !File.Exists(path)) return null;
                using (MemoryStream ms = new MemoryStream(File.ReadAllBytes(path)))
                using (Image i = Image.FromStream(ms))
                {
                    Bitmap b = new Bitmap(i.Width, i.Height, PixelFormat.Format32bppPArgb);
                    using (Graphics g = Graphics.FromImage(b)) { g.CompositingMode = CompositingMode.SourceCopy; g.DrawImage(i, 0, 0, i.Width, i.Height); }
                    return b;
                }
            }
            catch (Exception) { return null; }
        }
    }

    static class Gfx
    {
        // img over dst, cropped to dst's shape (CSS object-fit: cover); edges clamped, no seam
        public static void Cover(Graphics g, Image img, Rectangle dst, ImageAttributes ia)
        {
            float ra = img.Width / (float)img.Height, da = dst.Width / (float)dst.Height;
            float sx = 0, sy = 0, sw = img.Width, sh = img.Height;
            if (ra > da) { sw = img.Height * da; sx = (img.Width - sw) / 2; }
            else { sh = img.Width / da; sy = (img.Height - sh) / 2; }
            g.DrawImage(img, dst, sx, sy, sw, sh, GraphicsUnit.Pixel, ia);
        }

        public static ImageAttributes Clamp()
        {
            ImageAttributes ia = new ImageAttributes();
            ia.SetWrapMode(WrapMode.TileFlipXY);
            return ia;
        }
    }

    // ------------------------------------------------------------------ the video loop's thread

    // The left side's picture: the loop's JPEGs (or one picture), scaled to the side's size on this thread into a back
    // buffer that is swapped with the one the window paints.
    sealed class LoopPlayer
    {
        readonly Control owner;
        readonly Size size;          // device pixels
        readonly object gate = new object();
        readonly AutoResetEvent wake = new AutoResetEvent(false);
        Bitmap front, back;
        string[] frames;             // under gate
        string backdrop;             // a picture's file to show (under gate); used while there is no loop
        volatile int mode;           // 0 playing, 1 slow (not in front), 2 paused (minimized, the game starting)
        volatile bool stop;

        public LoopPlayer(Control owner, Size size)
        {
            this.owner = owner; this.size = size;
            Thread t = new Thread(Loop);
            t.IsBackground = true;
            t.Priority = ThreadPriority.BelowNormal;
            t.Name = "launcher loop";
            t.Start();
        }

        public void SetFrames(string[] f) { lock (gate) frames = f; wake.Set(); }
        public void SetBackdrop(string file) { lock (gate) backdrop = file; wake.Set(); }
        public void SetMode(int m) { mode = m; wake.Set(); }
        public void Stop() { stop = true; wake.Set(); }

        // false: nothing to show yet
        public bool Paint(Graphics g, Rectangle dst)
        {
            lock (gate)
            {
                if (front == null) return false;
                g.DrawImage(front, dst);
                return true;
            }
        }

        void Loop()
        {
            ImageAttributes ia = Gfx.Clamp();
            Stopwatch sw = Stopwatch.StartNew();
            long next = 0;
            int idx = 0;
            string shown = null;     // the backdrop now on screen
            while (!stop)
            {
                string[] f; string bd;
                lock (gate) { f = frames; bd = backdrop; }
                if (f == null || f.Length == 0)
                {
                    if (bd != null && bd != shown)
                    {
                        shown = bd;
                        using (Bitmap b = LauncherArt.Load(bd)) if (b != null) { Compose(b, ia); Publish(); }
                        continue;
                    }
                    wake.WaitOne(1000);
                    continue;
                }
                if (mode == 2) { wake.WaitOne(1000); continue; }
                long now = sw.ElapsedMilliseconds;
                if (now < next) { wake.WaitOne((int)Math.Min(1000, next - now)); continue; }
                int period = mode == 1 ? 167 : 83;
                next = now - next > period ? now + period : next + period;
                if (idx >= f.Length) idx = 0;
                try
                {
                    byte[] data = File.ReadAllBytes(f[idx]);
                    using (MemoryStream ms = new MemoryStream(data))
                    using (Bitmap src = new Bitmap(ms))
                        Compose(src, ia);
                    Publish();
                }
                catch (Exception) { }
                idx++;
            }
            lock (gate)
            {
                if (front != null) front.Dispose();
                if (back != null) back.Dispose();
                front = back = null;
            }
        }

        void Compose(Image src, ImageAttributes ia)
        {
            if (back == null) back = new Bitmap(size.Width, size.Height, PixelFormat.Format32bppPArgb);
            using (Graphics g = Graphics.FromImage(back))
            {
                g.CompositingMode = CompositingMode.SourceCopy;
                g.CompositingQuality = CompositingQuality.HighSpeed;
                g.InterpolationMode = InterpolationMode.Bilinear;
                g.PixelOffsetMode = PixelOffsetMode.HighSpeed;
                Gfx.Cover(g, src, new Rectangle(0, 0, size.Width, size.Height), ia);
            }
        }

        void Publish()
        {
            lock (gate) { Bitmap t = front; front = back; back = t; }
            try
            {
                if (owner.IsHandleCreated && !owner.IsDisposed)
                    owner.BeginInvoke((MethodInvoker)delegate { if (!owner.IsDisposed) owner.Invalidate(new Rectangle(Point.Empty, size)); });
            }
            catch (Exception) { }
        }
    }

    // ------------------------------------------------------------------ the window

    sealed class LauncherForm : Form
    {
        readonly ComicView view;

        public LauncherForm(string root, string exeDir)
        {
            float s = FitScale();
            Text = "inFAMOUS 2";
            try { Icon = Res.WindowIcon(exeDir); } catch (Exception) { }
            FormBorderStyle = FormBorderStyle.None;
            AutoScaleMode = AutoScaleMode.None;
            StartPosition = FormStartPosition.CenterScreen;
            BackColor = Color.Black;
            KeyPreview = true;
            ClientSize = new Size((int)Math.Round(ComicView.W * s), (int)Math.Round(ComicView.H * s));
            view = new ComicView(this, root, s);
            view.Dock = DockStyle.Fill;
            Controls.Add(view);
        }

        // a borderless window that still minimizes from the taskbar, with Windows' drop shadow
        protected override CreateParams CreateParams
        {
            get
            {
                CreateParams cp = base.CreateParams;
                cp.Style |= 0x00020000 | 0x00080000;   // WS_MINIMIZEBOX, WS_SYSMENU
                cp.ClassStyle |= 0x00020000;           // CS_DROPSHADOW
                return cp;
            }
        }

        static float FitScale()
        {
            float s = 1f;
            try { using (Graphics g = Graphics.FromHwnd(IntPtr.Zero)) s = g.DpiX / 96f; } catch (Exception) { }
            s = Util.TestScale(s);
            try
            {
                Rectangle wa = Screen.PrimaryScreen.WorkingArea;
                s = Math.Min(s, Math.Min((wa.Width - 24) / (float)ComicView.W, (wa.Height - 24) / (float)ComicView.H));
            }
            catch (Exception) { }
            return Math.Max(0.5f, s);
        }

        protected override void OnShown(EventArgs e) { base.OnShown(e); view.Started(); }
        public bool Active;
        protected override void OnActivated(EventArgs e) { base.OnActivated(e); Active = true; view.Pace(); }
        protected override void OnDeactivate(EventArgs e) { base.OnDeactivate(e); Active = false; view.Pace(); }
        protected override void OnResize(EventArgs e) { base.OnResize(e); if (view != null) view.Pace(); }
        protected override void OnFormClosing(FormClosingEventArgs e) { view.Closing(); base.OnFormClosing(e); }
        // the wheel comes to the window (the view takes no focus): a value up or down, or the next page over the tabs
        protected override void OnMouseWheel(MouseEventArgs e)
        {
            base.OnMouseWheel(e);
            view.Wheel(view.PointToClient(Cursor.Position), e.Delta);
        }

        protected override bool ProcessCmdKey(ref Message msg, Keys keyData)
        {
            if (view.Key(keyData)) return true;
            return base.ProcessCmdKey(ref msg, keyData);
        }

        [DllImport("user32.dll")] static extern bool ReleaseCapture();
        [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr h, int msg, IntPtr w, IntPtr l);
        public void Drag()
        {
            try { ReleaseCapture(); SendMessage(Handle, 0xA1, (IntPtr)2, IntPtr.Zero); } catch (Exception) { }   // WM_NCLBUTTONDOWN, HTCAPTION
        }
    }

    sealed partial class ComicView : Control
    {
        // the design's size (work\launcher_design\b_comic.html, its page made wider for the settings' pages), in its
        // pixels; everything is drawn in it, scaled by s
        public const int W = 1100, H = 640, LW = 560;
        static readonly Color Ink = Comic.Ink, Yellow = Comic.Yellow, Paper = Comic.Paper, Red = Comic.Red;
        const string IntroText = "Meanwhile, on your PC... New Marais, built from your own game, is ready.";
        const string IdleText = "Ready when you are. Point at a setting to see what it does; right click goes back.";

        // the page (design pixels): tabs (in rows), the settings' rows, the footer
        const float TabTop = 110, TabH = 22, TabGap = 5, RowH = 23, RX0 = 586, RX1 = 1078, FootY = 610;
        const int MaxRows = 18;
        float RowTop = 180;             // under the tabs (MakeTabs)
        static readonly RectangleF CloseR = new RectangleF(1076, 4, 20, 20), MinR = new RectangleF(1052, 4, 20, 20);
        static readonly RectangleF BurstR = new RectangleF(352, 444, 200, 164);

        readonly LauncherForm form;
        readonly string root;
        readonly float s;
        readonly SettingsIni ini;
        readonly List<LPage> pages = new List<LPage>();
        int pageNo;
        readonly Rectangle leftDev, pageDev;
        readonly LoopPlayer player;
        readonly Font fRow, fCap, fPill, fHead, fLink, fTab, fFoot;
        readonly StringFormat typo;
        readonly System.Windows.Forms.Timer tick;
        Bitmap fg, page, overlay;
        bool fgDirty = true, pageDirty = true;
        Bitmap logo, pEyes, pBeast, pZeke, pTeam;

        // hit areas, set when the page is drawn
        readonly RectangleF[] prevR = new RectangleF[MaxRows];
        RectangleF[] tabR = new RectangleF[0];
        RectangleF linkR, resetR;
        // what the mouse is over or pressing; the keyboard's row
        int hoverRow = -1, keyRow = -1, pressRow = -1, hoverTab = -1;
        bool hoverPrev, hoverBurst, pressBurst, hoverLink, hoverClose, hoverMin, hoverReset;
        string pressOn;                 // "burst", "row", "link", "close", "min", "tab", "reset"
        MouseButtons pressBtn;
        DateTime resetArmed;            // Reset to defaults asks for a second click within 4 s

        string status;                  // caption 2; null = IdleText
        DateTime statusUntil;           // a short message's end
        int artPct = -1;                // the art being extracted
        volatile bool closing;
        bool starting;
        Process playProc;
        DateTime startAt;
        HashSet<int> gamesBefore;
        readonly string hdWhy;
        readonly bool hdPack;

        List<LRow> Rows { get { return pages[pageNo].Rows; } }

        public ComicView(LauncherForm form, string root, float scale)
        {
            this.form = form; this.root = root; s = scale;
            SetStyle(ControlStyles.OptimizedDoubleBuffer | ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint |
                     ControlStyles.Opaque, true);
            SetStyle(ControlStyles.Selectable, false);
            ini = new SettingsIni(root);
            leftDev = new Rectangle(0, 0, Dv(LW), Dv(H));
            pageDev = new Rectangle(Dv(LW), 0, Dv(W) - Dv(LW), Dv(H));
            fRow = Fonts.Px(Fonts.Body, 13f, FontStyle.Regular);
            fCap = Fonts.Px(Fonts.Body, 14.5f, FontStyle.Regular);
            fPill = Fonts.Px(Fonts.Head, 15f, FontStyle.Regular);
            fHead = Fonts.Px(Fonts.Head, 34f, FontStyle.Regular);
            fLink = Fonts.Px(Fonts.Ui, 13f, FontStyle.Regular);
            fTab = Fonts.Px(Fonts.Head, 14f, FontStyle.Regular);
            fFoot = Fonts.Px(Fonts.Ui, 12f, FontStyle.Regular);
            typo = new StringFormat(StringFormat.GenericTypographic);
            typo.FormatFlags |= StringFormatFlags.MeasureTrailingSpaces | StringFormatFlags.NoWrap;
            try { HdCheck.Verdict(root, out hdWhy); } catch (Exception) { hdWhy = ""; }
            try { string hdDir; hdPack = HdCheck.PackFiles(root, out hdDir) > 0; }   // where the game finds it (GitHub #152)
            catch (Exception) { }
            MakePages();
            MakeTabs();
            // PORT_LAUNCHER_PAGE=<n>: open on that page (tests: screenshots of every page)
            { int pn; if (int.TryParse(Environment.GetEnvironmentVariable("PORT_LAUNCHER_PAGE"), out pn) && pn >= 0 && pn < pages.Count) pageNo = pn; }
            try { overlay = Comic.Halftone(leftDev.Width, leftDev.Height, s); } catch (Exception) { overlay = null; }
            player = new LoopPlayer(this, leftDev.Size);
            if (LauncherArt.State(root) != null) LoadArt();
            else player.SetBackdrop(LauncherArt.Pic1(root));
            tick = new System.Windows.Forms.Timer();
            tick.Interval = 500;
            tick.Tick += delegate { Tick(); };
            tick.Start();
        }

        int Dv(float v) { return (int)Math.Round(v * s); }
        PointF L(Point p) { return new PointF(p.X / s, p.Y / s); }

        // ---------------------------------------------------------- the settings: LauncherSettings.cs builds the pages

        LPage Page(string name) { LPage p = new LPage(name); pages.Add(p); return p; }

        static int SliderNext(int cur, int d, int lo, int hi, int step)
        {
            int x = d > 0 ? (int)Math.Floor((cur - lo) / (double)step) * step + lo + step
                          : (int)Math.Ceiling((cur - lo) / (double)step) * step + lo - step;
            return Math.Max(lo, Math.Min(hi, x));
        }

        // The mods folder's mods (a folder with mod.json, or one deeper) that mods.ini does not turn off ("on = 0").
        int ModsOn()
        {
            try
            {
                string dir = Path.Combine(root, "mods");
                if (!Directory.Exists(dir)) return 0;
                HashSet<string> off = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                string ini2 = Path.Combine(root, "mods.ini");
                if (File.Exists(ini2))
                {
                    string sec = null;
                    foreach (string l in File.ReadAllLines(ini2))
                    {
                        string t = l.Trim();
                        if (t.StartsWith("[") && t.EndsWith("]")) { sec = t.Substring(1, t.Length - 2); continue; }
                        int eq = t.IndexOf('=');
                        if (sec != null && eq > 0 && t.Substring(0, eq).Trim() == "on" && t.Substring(eq + 1).Trim() == "0") off.Add(sec);
                    }
                }
                int n = 0;
                foreach (string m in Directory.GetDirectories(dir))
                {
                    string name = Path.GetFileName(m);
                    if (name.StartsWith(".") || off.Contains(name)) continue;
                    if (File.Exists(Path.Combine(m, "mod.json")) || File.Exists(Path.Combine(m, name + "\\mod.json"))) n++;
                }
                return n;
            }
            catch (Exception) { return 0; }
        }

        void OpenMods()
        {
            try
            {
                string dir = Path.Combine(root, "mods");
                Directory.CreateDirectory(dir);
                Process.Start(new ProcessStartInfo("explorer.exe", Util.Arg(dir)) { UseShellExecute = true });
                Say("Mods: put them in this folder; turn them on and off in the game with F2 > Mods.");
            }
            catch (Exception ex) { Say("Could not open the mods folder: " + ex.Message); }
        }

        // ---------------------------------------------------------- the art

        public void Started()
        {
            if (LauncherArt.State(root) != null || !LauncherArt.CanMake(root)) return;
            artPct = 0;
            FgChanged();
            Thread t = new Thread(delegate()
            {
                string st = null;
                try
                {
                    st = LauncherArt.Make(root, delegate(int p) { Post(delegate { if (artPct >= 0 && p != artPct) { artPct = p; FgChanged(); } }); },
                                          delegate { return closing; });
                }
                catch (Exception) { }
                Post(delegate { artPct = -1; if (st != null) LoadArt(); FgChanged(); });
            });
            t.IsBackground = true;
            t.Priority = ThreadPriority.BelowNormal;
            t.Name = "launcher art";
            t.Start();
        }

        // what work\launcher_art has: each missing piece falls back (PIC1.PNG, no panel, the logo as text)
        void LoadArt()
        {
            Swap(ref logo, LauncherArt.Load(LauncherArt.LogoPath(root)));
            Swap(ref pEyes, LauncherArt.Load(LauncherArt.StillPath(root, "eyes")));
            Swap(ref pBeast, LauncherArt.Load(LauncherArt.StillPath(root, "beast")));
            Swap(ref pZeke, LauncherArt.Load(LauncherArt.StillPath(root, "zeke")));
            Swap(ref pTeam, LauncherArt.Load(LauncherArt.StillPath(root, "team")));
            string[] f = LauncherArt.LoopFrames(root);
            if (f.Length >= 12) player.SetFrames(f);
            else
            {
                string team = LauncherArt.StillPath(root, "team");
                player.SetBackdrop(File.Exists(team) ? team : LauncherArt.Pic1(root));
            }
            pageDirty = fgDirty = true;
            Invalidate();
        }

        static void Swap(ref Bitmap field, Bitmap b) { if (field != null) field.Dispose(); field = b; }

        // ---------------------------------------------------------- pacing, closing

        public void Pace()
        {
            if (player == null) return;
            if (starting || form.WindowState == FormWindowState.Minimized) player.SetMode(2);
            else player.SetMode(form.Active ? 0 : 1);
        }

        public void Closing()
        {
            closing = true;
            tick.Stop();
            player.Stop();
        }

        void Post(MethodInvoker m)
        {
            try { if (IsHandleCreated && !IsDisposed) BeginInvoke(m); } catch (Exception) { }
        }

        void Tick()
        {
            if (status != null && statusUntil != DateTime.MinValue && DateTime.Now > statusUntil) { status = null; statusUntil = DateTime.MinValue; FgChanged(); }
            if (resetArmed != DateTime.MinValue && DateTime.Now > resetArmed) { resetArmed = DateTime.MinValue; pageDirty = true; Invalidate(pageDev); }
            if (!starting) return;
            // the game's window comes up: the launcher's work is done
            try
            {
                foreach (Process p in Process.GetProcessesByName("Infamous2Recomp"))
                {
                    bool fresh = !gamesBefore.Contains(p.Id);
                    p.Dispose();
                    if (fresh) { form.Close(); return; }
                }
            }
            catch (Exception) { }
            bool ended = false;
            try { ended = playProc == null || playProc.HasExited; } catch (Exception) { }
            if (ended)
            {
                starting = false;
                Pace();
                Say("The game did not start: its start script ended (its log is in work\\logs). Press PLAY to try again, or Repair / update.", 0);
            }
            else if ((DateTime.Now - startAt).TotalSeconds > 120) form.Close();   // still starting: play.ps1 carries on alone
        }

        // caption 2: a message (seconds = 0: until the next one)
        void Say(string text) { Say(text, 5); }
        void Say(string text, int seconds)
        {
            status = text;
            statusUntil = seconds > 0 ? DateTime.Now.AddSeconds(seconds) : DateTime.MinValue;
            FgChanged();
        }

        // ---------------------------------------------------------- the actions

        // As the desktop shortcut did (tools\shortcut.ps1): powershell -File tools\play.ps1, its window minimized.
        void Play()
        {
            if (starting) return;
            string ps1 = Path.Combine(root, "tools\\play.ps1");
            if (!File.Exists(ps1)) { Say("tools\\play.ps1 is missing here: use Repair / update.", 0); return; }
            gamesBefore = new HashSet<int>();
            try { foreach (Process p in Process.GetProcessesByName("Infamous2Recomp")) { gamesBefore.Add(p.Id); p.Dispose(); } } catch (Exception) { }
            try
            {
                ProcessStartInfo si = new ProcessStartInfo(Util.PowerShellExe(), "-NoProfile -ExecutionPolicy Bypass -File " + Util.Arg(ps1));
                si.UseShellExecute = true;
                si.WindowStyle = ProcessWindowStyle.Minimized;
                si.WorkingDirectory = root;
                playProc = Process.Start(si);
            }
            catch (Exception ex) { Say("Could not start the game: " + ex.Message, 0); return; }
            starting = true;
            startAt = DateTime.Now;
            Pace();
            Say("Here we go! Starting the game...", 0);
        }

        void OpenWizard()
        {
            try
            {
                Process.Start(new ProcessStartInfo(Application.ExecutablePath, "--folder " + Util.Arg(root)) { UseShellExecute = false, WorkingDirectory = root });
                form.Close();
            }
            catch (Exception ex) { Say("Could not open Setup: " + ex.Message); }
        }

        void Changed(int i)
        {
            pageDirty = true;
            Say("Saved: " + Rows[i].Label + " " + Rows[i].Value() + ". The game uses it when it starts.", 4);
            Invalidate(pageDev);
        }

        bool Live(int i) { return i >= 0 && i < Rows.Count && !Rows[i].Heading && !Rows[i].Info && !Rows[i].GameOnly; }

        void Activate(int i, int dir)
        {
            if (!Live(i)) return;
            LRow r = Rows[i];
            if (r.Click != null) { r.Click(); pageDirty = true; Invalidate(pageDev); return; }
            if (r.Step == null) return;
            r.Step(dir);
            Changed(i);
        }

        void ShowPage(int n)
        {
            n = ((n % pages.Count) + pages.Count) % pages.Count;
            if (n == pageNo) return;
            pageNo = n;
            hoverRow = keyRow = pressRow = -1;
            resetArmed = DateTime.MinValue;
            PageAndCaption();
        }

        // Reset to defaults: this page's lines out of settings.ini, after a second click
        void Reset()
        {
            if (resetArmed == DateTime.MinValue || DateTime.Now > resetArmed)
            {
                resetArmed = DateTime.Now.AddSeconds(4);
                Say("Click Reset again to put every " + pages[pageNo].Name + " setting back to its default.", 4);
                pageDirty = true; Invalidate(pageDev);
                return;
            }
            resetArmed = DateTime.MinValue;
            List<string> keys = new List<string>();
            foreach (LRow r in Rows) keys.AddRange(r.Keys);
            if (ini.Remove(keys)) Say(pages[pageNo].Name + ": every setting is back to its default.", 5);
            else Say("Could not write settings.ini (is it read-only?).", 6);
            pageDirty = true; Invalidate(pageDev);
        }

        public bool Key(Keys k)
        {
            int hi = hoverRow >= 0 ? hoverRow : keyRow;
            switch (k)
            {
                case Keys.Escape: form.Close(); return true;
                case Keys.Up: case Keys.Down:
                {
                    int n = Rows.Count, d = k == Keys.Up ? -1 : 1, j = hi < 0 ? (d > 0 ? -1 : n) : hi;
                    for (int t = 0; t < n; t++) { j = ((j + d) % n + n) % n; if (!Rows[j].Heading) break; }
                    keyRow = j; hoverRow = -1; PageAndCaption(); return true;
                }
                case Keys.Tab: case Keys.PageDown: case Keys.Control | Keys.Tab: ShowPage(pageNo + 1); return true;
                case Keys.Shift | Keys.Tab: case Keys.PageUp: case Keys.Control | Keys.Shift | Keys.Tab: ShowPage(pageNo - 1); return true;
                case Keys.Left:
                case Keys.Right:
                    if (hi < 0) return false;
                    if (Live(hi) && Rows[hi].Step != null) { Rows[hi].Step(k == Keys.Left ? -1 : 1); Changed(hi); }
                    return true;
                case Keys.Space:
                case Keys.Enter:
                    if (hi < 0) return false;
                    Activate(hi, 1);
                    return true;
            }
            if (k >= Keys.D1 && k < Keys.D1 + pages.Count) { ShowPage(k - Keys.D1); return true; }
            return false;
        }

        public void Wheel(Point at, int delta)
        {
            if (delta == 0) return;
            PointF p = L(at);
            int d = delta > 0 ? 1 : -1;
            for (int i = 0; i < tabR.Length; i++) if (tabR[i].Contains(p)) { ShowPage(pageNo - d); return; }
            int row = RowAt(p);
            if (Live(row) && Rows[row].Step != null) { Rows[row].Step(d); Changed(row); }
        }

        // ---------------------------------------------------------- the mouse

        RectangleF BurstHit() { return BurstR; }

        int RowAt(PointF p)
        {
            if (p.X < RX0 - 8 || p.X > RX1 + 8) return -1;
            int i = (int)Math.Floor((p.Y - RowTop) / RowH);
            return p.Y >= RowTop && i >= 0 && i < Rows.Count && i < MaxRows && !Rows[i].Heading ? i : -1;
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            Hover(e.Location);
        }

        // what is under the pointer (also at a press and a release: they need no move before them, e.g. a touch)
        void Hover(Point at)
        {
            PointF p = L(at);
            bool burst = false;
            if (p.X < LW) using (GraphicsPath gp = Comic.BurstPath(BurstR, 1f, 0, 0)) burst = gp.IsVisible(p);
            bool link = linkR.Contains(p), cl = CloseR.Contains(p), mn = MinR.Contains(p), rs = resetR.Contains(p);
            int tab = -1;
            for (int i = 0; i < tabR.Length; i++) if (tabR[i].Contains(p)) tab = i;
            int row = RowAt(p);
            bool prev = row >= 0 && prevR[row].Contains(p);
            if (burst != hoverBurst || link != hoverLink) { hoverBurst = burst; hoverLink = link; FgChanged(); }
            if (row != hoverRow || prev != hoverPrev || cl != hoverClose || mn != hoverMin || tab != hoverTab || rs != hoverReset)
            {
                if (row != hoverRow) { hoverRow = row; if (row >= 0) keyRow = -1; fgDirty = true; Invalidate(leftDev); }
                hoverPrev = prev; hoverClose = cl; hoverMin = mn; hoverTab = tab; hoverReset = rs;
                pageDirty = true;
                Invalidate(pageDev);
            }
            Cursor = burst || link || cl || mn || rs || tab >= 0 || Live(row) ? Cursors.Hand : Cursors.Default;
        }

        protected override void OnMouseLeave(EventArgs e)
        {
            base.OnMouseLeave(e);
            if (hoverBurst || hoverLink) { hoverBurst = hoverLink = false; FgChanged(); }
            if (hoverRow >= 0 || hoverClose || hoverMin || hoverTab >= 0 || hoverReset)
            {
                hoverRow = hoverTab = -1; hoverClose = hoverMin = hoverReset = false;
                PageAndCaption();
            }
        }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            Hover(e.Location);
            pressBtn = e.Button;
            pressOn = null;
            if (e.Button == MouseButtons.Left && hoverBurst && !starting) { pressOn = "burst"; pressBurst = true; FgChanged(); return; }
            if (e.Button == MouseButtons.Left && hoverLink) { pressOn = "link"; return; }
            if (e.Button == MouseButtons.Left && hoverClose) { pressOn = "close"; return; }
            if (e.Button == MouseButtons.Left && hoverMin) { pressOn = "min"; return; }
            if (e.Button == MouseButtons.Left && hoverReset) { pressOn = "reset"; return; }
            if (hoverTab >= 0 && (e.Button == MouseButtons.Left || e.Button == MouseButtons.Right)) { pressOn = "tab"; return; }
            if (Live(hoverRow) && (e.Button == MouseButtons.Left || e.Button == MouseButtons.Right))
            {
                pressOn = "row"; pressRow = hoverRow; pageDirty = true; Invalidate(pageDev);
                return;
            }
            if (e.Button == MouseButtons.Left) form.Drag();
        }

        protected override void OnMouseUp(MouseEventArgs e)
        {
            base.OnMouseUp(e);
            Hover(e.Location);
            string on = pressOn;
            pressOn = null;
            if (pressBurst) { pressBurst = false; FgChanged(); }
            int pr = pressRow;
            if (pressRow >= 0) { pressRow = -1; pageDirty = true; Invalidate(pageDev); }
            if (on == "burst" && hoverBurst) Play();
            else if (on == "link" && hoverLink) OpenWizard();
            else if (on == "close" && hoverClose) form.Close();
            else if (on == "min" && hoverMin) form.WindowState = FormWindowState.Minimized;
            else if (on == "reset" && hoverReset) Reset();
            else if (on == "tab" && hoverTab >= 0) ShowPage(hoverTab);
            else if (on == "row" && pr >= 0 && pr == hoverRow)
                Activate(pr, pressBtn == MouseButtons.Right || hoverPrev ? -1 : 1);
        }

        void FgChanged() { fgDirty = true; Invalidate(leftDev); }
        void PageAndCaption() { pageDirty = fgDirty = true; Invalidate(); }

        // ---------------------------------------------------------- painting

        protected override void OnPaintBackground(PaintEventArgs e) { }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.InterpolationMode = InterpolationMode.NearestNeighbor;
            g.PixelOffsetMode = PixelOffsetMode.HighSpeed;
            g.CompositingQuality = CompositingQuality.HighSpeed;
            Rectangle c = e.ClipRectangle;
            if (c.IntersectsWith(leftDev))
            {
                if (!player.Paint(g, leftDev)) using (SolidBrush b = new SolidBrush(Comic.Night)) g.FillRectangle(b, leftDev);
                if (fgDirty || fg == null) BuildFg();
                g.DrawImage(fg, leftDev);
            }
            if (c.IntersectsWith(pageDev))
            {
                if (pageDirty || page == null) BuildPage();
                g.DrawImage(page, pageDev);
            }
        }

        Graphics Layer(ref Bitmap b, Size sz)
        {
            if (b == null) b = new Bitmap(sz.Width, sz.Height, PixelFormat.Format32bppPArgb);
            Graphics g = Graphics.FromImage(b);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.AntiAlias;
            g.InterpolationMode = InterpolationMode.HighQualityBicubic;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.CompositingQuality = CompositingQuality.HighQuality;
            return g;
        }

        // the left side over the video: the logo, the link, the captions, PLAY
        void BuildFg()
        {
            using (Graphics g = Layer(ref fg, leftDev.Size))
            {
                g.Clear(Color.Transparent);
                if (overlay != null)   // the halftone and the vignette
                {
                    g.CompositingMode = CompositingMode.SourceCopy;
                    g.DrawImage(overlay, new Rectangle(0, 0, overlay.Width, overlay.Height));
                    g.CompositingMode = CompositingMode.SourceOver;
                }
                g.ScaleTransform(s, s);
                // the logo (the game's own, cut out at the first start), else its name
                if (logo != null) g.DrawImage(logo, new RectangleF(28, 24, 320, 320f * logo.Height / logo.Width));
                else Comic.TitleText(g, new PointF(30, 28), 64f);
                // Repair / update
                const string lt = "Repair / update";
                SizeF ls = g.MeasureString(lt, fLink, PointF.Empty, typo);
                linkR = new RectangleF(LW - 16 - ls.Width - 4, 10, ls.Width + 8, ls.Height + 8);
                using (SolidBrush lb = new SolidBrush(hoverLink ? Yellow : Color.FromArgb(200, 255, 255, 255)))
                    g.DrawString(lt, fLink, lb, linkR.X + 4, linkR.Y + 4, typo);
                if (hoverLink) using (Pen up = new Pen(Yellow, 1.5f)) g.DrawLine(up, linkR.X + 4, linkR.Bottom - 3, linkR.Right - 4, linkR.Bottom - 3);
                // the captions, from the bottom up
                int hi = hoverRow >= 0 ? hoverRow : keyRow;
                string t1 = hi >= 0 && hi < Rows.Count ? (Rows[hi].HelpNow != null ? Rows[hi].HelpNow() : Rows[hi].Help) : IntroText;
                string t2; int pct = -1;
                if (status != null) { t2 = status; if (starting) pct = 100; }
                else if (artPct >= 0) { t2 = "Inking the comic from your own game: " + artPct + "%"; pct = artPct; }
                else t2 = IdleText;
                const float cw = 318;
                float h2 = Comic.CaptionHeight(g, t2, fCap, cw, pct >= 0), h1 = Comic.CaptionHeight(g, t1, fCap, cw, false);
                float y2 = 620 - h2, y1 = y2 - 6 - h1;
                Comic.Caption(g, 26, y1, cw, h1, -1.5f, Yellow, Ink, t1, fCap, -1, 0);
                Comic.Caption(g, 26, y2, cw, h2, 1f, Color.White, Ink, t2, fCap, pct >= 0 ? pct / 100.0 : -1, 0);
                Comic.Burst(g, BurstR, "PLAY!", hoverBurst, pressBurst || starting, true, false);
            }
            fgDirty = false;
        }

        // the right side: the paper page, its panels, the tabs, the settings, Reset, the window's two buttons
        void BuildPage()
        {
            using (Graphics g = Layer(ref page, pageDev.Size))
            {
                g.ScaleTransform(s, s);
                g.TranslateTransform(-LW, 0);
                using (SolidBrush pb = new SolidBrush(Paper)) g.FillRectangle(pb, LW, 0, W - LW + 1, H);
                using (SolidBrush ib = new SolidBrush(Ink)) g.FillRectangle(ib, LW, 0, 6, H);
                if (pEyes != null || pBeast != null)
                {
                    Comic.Panel(g, pEyes, new Rectangle(588, 12, 236, 90), -2f);
                    Comic.Panel(g, pBeast, new Rectangle(838, 20, 234, 82), 1.5f);
                }
                else using (SolidBrush ib = new SolidBrush(Ink)) g.DrawString("Your settings", fHead, ib, RX0 - 1, 48, typo);
                DrawTabs(g);
                int hi = hoverRow >= 0 ? hoverRow : keyRow;
                for (int i = 0; i < MaxRows; i++) prevR[i] = RectangleF.Empty;
                int shown = Math.Min(Rows.Count, MaxRows);
                for (int i = 0; i < shown; i++) DrawRow(g, i, i == hi);
                DrawFooter(g);
                // a page with few rows gets a panel under them
                float end = RowTop + shown * RowH + 14;
                Bitmap low = pZeke ?? pTeam;
                if (low != null && FootY - 12 - end >= 90)
                    Comic.Panel(g, low, new Rectangle(590, (int)end, 482, (int)Math.Min(170, FootY - 14 - end)), -0.8f);
                // minimize and close
                using (SolidBrush b = new SolidBrush(hoverMin ? Color.FromArgb(70, 70, 70) : Ink)) g.FillRectangle(b, MinR);
                using (Pen wp = new Pen(Color.White, 2f)) g.DrawLine(wp, MinR.X + 5, MinR.Bottom - 6, MinR.Right - 5, MinR.Bottom - 6);
                using (SolidBrush b = new SolidBrush(hoverClose ? Red : Ink)) g.FillRectangle(b, CloseR);
                using (Pen wp = new Pen(Color.White, 2f))
                {
                    g.DrawLine(wp, CloseR.X + 6, CloseR.Y + 6, CloseR.Right - 6, CloseR.Bottom - 6);
                    g.DrawLine(wp, CloseR.Right - 6, CloseR.Y + 6, CloseR.X + 6, CloseR.Bottom - 6);
                }
            }
            pageDirty = false;
        }

        // the pages' tabs: as wide as their names, in rows that fill the page's width (laid out once: RowTop under them)
        void MakeTabs()
        {
            tabR = new RectangleF[pages.Count];
            using (Bitmap b = new Bitmap(1, 1))
            using (Graphics g = Graphics.FromImage(b))
            {
                float avail = RX1 - RX0 + 4, y = TabTop;
                int start = 0;
                while (start < pages.Count)
                {
                    float sum = 0;
                    int end = start;
                    List<float> w = new List<float>();
                    while (end < pages.Count)
                    {
                        float tw = g.MeasureString(pages[end].Name.ToUpperInvariant(), fTab, PointF.Empty, typo).Width + 14;
                        if (end > start && sum + TabGap + tw > avail) break;
                        sum += (end > start ? TabGap : 0) + tw;
                        w.Add(tw);
                        end++;
                    }
                    float extra = (avail - sum) / (end - start), x = RX0 - 4;
                    for (int i = start; i < end; i++)
                    {
                        tabR[i] = new RectangleF(x, y, w[i - start] + extra, TabH);
                        x += tabR[i].Width + TabGap;
                    }
                    start = end;
                    y += TabH + TabGap;
                }
                RowTop = y + 6;
            }
        }

        void DrawTabs(Graphics g)
        {
            for (int i = 0; i < pages.Count; i++)
            {
                RectangleF r = tabR[i];
                if (i == pageNo) r.Offset(0, -1);
                Comic.Tab(g, r, pages[i].Name, fTab, i == pageNo, i == hoverTab && i != pageNo);
            }
        }

        void DrawFooter(Graphics g)
        {
            bool armed = resetArmed != DateTime.MinValue && DateTime.Now <= resetArmed;
            string rt = armed ? "CLICK AGAIN TO RESET" : "RESET PAGE TO DEFAULTS";
            if (pages[pageNo].GameOnly) { resetR = RectangleF.Empty; return; }
            SizeF rs = g.MeasureString(rt, fFoot, PointF.Empty, typo);
            resetR = new RectangleF(RX1 - rs.Width - 14, FootY, rs.Width + 14, rs.Height + 8);
            Color bg = armed ? Red : hoverReset ? Ink : Comic.PaperDeep;
            using (SolidBrush b = new SolidBrush(bg)) g.FillRectangle(b, resetR);
            using (Pen pen = new Pen(Ink, 1.5f)) g.DrawRectangle(pen, resetR.X + 0.75f, resetR.Y + 0.75f, resetR.Width - 1.5f, resetR.Height - 1.5f);
            using (SolidBrush tb = new SolidBrush(armed ? Color.White : hoverReset ? Yellow : Ink))
                g.DrawString(rt, fFoot, tb, resetR.X + 7, resetR.Y + 4, typo);
            using (SolidBrush mb = new SolidBrush(Comic.Muted))
                g.DrawString("Click: next value   Right click: back   Wheel: both", fFoot, mb, RX0, FootY + 4, typo);
        }

        void DrawRow(Graphics g, int i, bool hi)
        {
            LRow r = Rows[i];
            RectangleF rr = new RectangleF(RX0 - 6, RowTop + i * RowH, RX1 - RX0 + 12, RowH);
            float mid = rr.Y + RowH / 2 - 1;
            if (r.Heading)   // "Advanced", "Performance HUD": a sub-heading over a red rule
            {
                string ht = r.Label.ToUpperInvariant();
                SizeF hs = g.MeasureString(ht, fTab, PointF.Empty, typo);
                using (SolidBrush rb = new SolidBrush(Comic.RedInk)) g.DrawString(ht, fTab, rb, RX0, rr.Bottom - hs.Height - 3, typo);
                using (Pen rp = new Pen(Comic.RedInk, 2f)) g.DrawLine(rp, RX0 + hs.Width + 8, rr.Bottom - 9, RX1, rr.Bottom - 9);
                return;
            }
            bool dim = r.GameOnly || (r.Dim != null && r.Dim());
            if (hi) using (SolidBrush hb = new SolidBrush(Color.FromArgb(150, Yellow))) g.FillRectangle(hb, rr.X, rr.Y + 1, rr.Width, rr.Height - 3);
            using (SolidBrush ib = new SolidBrush(dim ? Comic.Muted : Ink))
            {
                string lab = r.Label.ToUpperInvariant();
                SizeF ls = g.MeasureString(lab, fRow, PointF.Empty, typo);
                g.DrawString(lab, fRow, ib, RX0, mid - ls.Height / 2, typo);
            }
            string val = r.Value().ToUpperInvariant();
            SizeF ts = g.MeasureString(val, fPill, PointF.Empty, typo);
            float pw = ts.Width + 18, ph = 21, px = RX1 - 12 - pw, py = mid - ph / 2;
            if (pressRow == i) { px += 1; py += 1; }
            Color pbg = dim ? Color.FromArgb(120, 120, 120) : hi && !r.Info ? Red : Ink;
            Color pfg = hi && !dim ? Color.White : dim ? Color.FromArgb(235, 235, 235) : Yellow;
            using (SolidBrush b = new SolidBrush(pbg)) g.FillRectangle(b, px, py, pw, ph);
            using (SolidBrush b = new SolidBrush(pfg)) g.DrawString(val, fPill, b, px + 9, mid - ts.Height / 2 + (pressRow == i ? 1 : 0), typo);
            float left = px;
            if (hi && r.Step != null && Live(i))
            {
                using (SolidBrush ab = new SolidBrush(hoverPrev ? Red : Ink))
                    g.FillPolygon(ab, new PointF[] { new PointF(left - 6, mid - 6), new PointF(left - 6, mid + 6), new PointF(left - 13, mid) });
                using (SolidBrush ab = new SolidBrush(!hoverPrev && hoverRow == i ? Red : Ink))
                    g.FillPolygon(ab, new PointF[] { new PointF(RX1 - 7, mid - 6), new PointF(RX1 - 7, mid + 6), new PointF(RX1, mid) });
                prevR[i] = new RectangleF(left - 18, rr.Y, 16, RowH);
            }
            using (Pen dash = new Pen(Color.FromArgb(64, 0, 0, 0), 2f))
            {
                dash.DashPattern = new float[] { 3f, 3f };
                g.DrawLine(dash, RX0, rr.Bottom - 1, RX1, rr.Bottom - 1);
            }
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                closing = true;
                tick.Dispose();
                player.Stop();
                Swap(ref fg, null); Swap(ref page, null); Swap(ref overlay, null);
                Swap(ref logo, null); Swap(ref pEyes, null); Swap(ref pBeast, null); Swap(ref pZeke, null); Swap(ref pTeam, null);
                if (playProc != null) playProc.Dispose();
            }
            base.Dispose(disposing);
        }
    }
}
