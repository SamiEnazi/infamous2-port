// SetupWizard.cs -- Setup.exe of the inFAMOUS 2 Windows port (v0.6.0, the slim Setup): one pick, one Install button.
//
// The first screen asks for ONE thing: the player's game, as its folder, a disc image (.iso) or a PSN package (.pkg),
// chosen with a button or dropped on the window (an earlier install's game, or RPCS3's game list, is picked by
// itself). Setup tells which game it is (version, region, disc or PSN). Install then does everything:
//   1. Setup.exe downloaded on its own: the port as one ZIP file from GitHub (no git) into a folder next to Setup.exe
//      (else %LOCALAPPDATA%\inFAMOUS2-port), then Setup.exe copies itself there.
//   2. The checks of tools\setup_common.ps1; a one-line reason only for what the player must fix. Asked only when
//      needed: an encrypted disc image's disc key (.dkey), a PSN copy's license (.rap). Their files are only passed
//      on, by path, to tools\ps3tool.py (a black box).
//   3. tools\setup_build.ps1 -Source <the pick> -Cleanup [-Pgo]: it downloads the port's own tools (the prebuilt
//      engine, clang + lld, an embeddable Python: about 110 MB, tools\slim_assets.json), copies or extracts the game
//      INTO the port's folder (the folder can then be moved or copied anywhere), gets the game's update and the
//      firmware files from Sony's servers (or RPCS3's copies when it has them: RPCS3 is not needed), builds.
//      Its lines "== [n/10] <step>" (12 steps with -Pgo), "  progress: <n>% <what>", "== FAILED: <why>",
//      "  needs: disc-key" / "  needs: rap <id>" drive the bar; "  compile log: <file>" names the log whose
//      "[k/N]" lines to follow, "  player-note: <text>" is shown under the bar for that step, "  pgo: used (...)" /
//      "  pgo: not used: <why>" end the Done line. -Pgo: always passed since 2026-12-07 (the box is gone: the module
//      is compiled with the release's shipped profile, no training run); it never makes Setup fail.
//   4. A big Play button.
// Nothing is installed on Windows; nothing of Microsoft's is downloaded any more (the engine comes prebuilt).
//
// build.cmd compiles it with the C# compiler that ships with Windows (.NET Framework 4.5+, C# 5):
// no $"", no => members, no ?., no nameof, no out var. Non-ASCII text is written as \u escapes.
// The port's scripts run as "powershell -ExecutionPolicy RemoteSigned -File <script>" (Util.PowerShellFile).
//
// Test switches (README.md): --test-build, --rpcs3 <folder>, --no-rpcs3, --disc <folder|.iso|.pkg> (or --game),
// --disc-key <file>, --rap <file>, --folder <folder>, --no-shortcut, --no-cleanup, --no-pgo, --exit-when-done,
// --page done|ask|working|failed; --pgo with --prepare or --update --no-window (they do not train unless asked: the training opens
// the game's window).
// The updater (tools\update_check.ps1, F2 > Update in the game): --update --folder <port folder> [--to v0.6.1]
// = "Update to the latest version" at once, in the window; with --no-window [--dry-run] without one (class Headless).
// The game launcher (Launcher.cs; the desktop shortcut): --launcher [--folder <port folder>]; a folder whose game is not
// built yet gets this wizard instead.

using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;
using System.Windows.Forms;

// The file's version information (Explorer > Properties > Details). The manifest is setup.manifest (build.cmd).
[assembly: AssemblyTitle("inFAMOUS 2 Native PC Port Setup")]
[assembly: AssemblyDescription("Open-source setup of the inFAMOUS 2 Native PC Port: builds the game for Windows from the player's own copy (github.com/SamiEnazi/infamous2-port)")]
[assembly: AssemblyCompany("Sami Enazi")]
[assembly: AssemblyProduct("inFAMOUS 2 Native PC Port (unofficial fan project)")]
[assembly: AssemblyCopyright("Copyright (c) 2026 Sami Enazi. MIT license.")]
[assembly: AssemblyTrademark("inFAMOUS is a trademark of Sony Interactive Entertainment LLC. Not affiliated with Sony or Sucker Punch.")]
[assembly: AssemblyVersion("0.6.4.18")]
[assembly: AssemblyFileVersion("0.6.4.18")]
[assembly: AssemblyInformationalVersion("0.6.4 refresh 18")]

namespace Inf2Setup
{
    // ------------------------------------------------------------------ start

    static class Program
    {
        [STAThread]
        static int Main(string[] args)
        {
            try { Native.SetProcessDPIAware(); } catch (Exception) { }
            // GitHub needs TLS 1.2; an app built without a target framework gets the old default
            try { ServicePointManager.SecurityProtocol |= (SecurityProtocolType)3072; } catch (Exception) { }
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.SetUnhandledExceptionMode(UnhandledExceptionMode.CatchException);
            Application.ThreadException += delegate(object s, ThreadExceptionEventArgs e) { Oops(e.Exception); };
            AppDomain.CurrentDomain.UnhandledException += delegate(object s, UnhandledExceptionEventArgs e) { Oops(e.ExceptionObject as Exception); };

            Opts opt = Opts.Parse(args);
            // RecompLauncher (recomplauncher.json): --prepare and --play, without a window
            if (opt.Prepare || opt.Play) return Headless.Run(opt, Path.GetDirectoryName(Path.GetFullPath(Application.ExecutablePath)));
            // the updater without a window (tests, scripts)
            if (opt.Update && opt.NoWindow) return Headless.Run(opt, Path.GetDirectoryName(Path.GetFullPath(Application.ExecutablePath)));
            Theme.Init(FitScale());
            string exeDir = Path.GetDirectoryName(Path.GetFullPath(Application.ExecutablePath));
            // the desktop shortcut: the launcher for a built game; a folder without one gets the wizard
            if (opt.Launcher && !opt.Update)
            {
                string root = Path.GetFullPath(string.IsNullOrEmpty(opt.Folder) ? exeDir : opt.Folder).TrimEnd('\\');
                if (Util.HasPort(root) && File.Exists(Util.BuiltExe(root))) return Launcher.Run(root, exeDir);
            }
            // --update works on --folder (play.ps1 starts a Setup.exe it built in work\update\setup): that folder's lock
            string lockDir = opt.Update && !string.IsNullOrEmpty(opt.Folder) ? Path.GetFullPath(opt.Folder).TrimEnd('\\') : exeDir;
            bool first;
            // one Setup per folder: two builds in the same folder would trip over each other
            using (Mutex m = new Mutex(true, "inFAMOUS2-port-setup-" + Util.Hash(lockDir.ToLowerInvariant()), out first))
            {
                if (!first)
                {
                    MessageBox.Show("Setup is already open.", MainForm.Title, MessageBoxButtons.OK, MessageBoxIcon.Information);
                    return 3;
                }
                MainForm f = new MainForm(opt, exeDir);
                Application.Run(f);
                return f.ExitCode;
            }
        }

        // The screen's DPI scale, lowered when the window would not fit.
        static float FitScale()
        {
            float s = 1f;
            try { using (Graphics g = Graphics.FromHwnd(IntPtr.Zero)) s = g.DpiX / 96f; } catch (Exception) { }
            s = Util.TestScale(s);
            try
            {
                Rectangle wa = Screen.PrimaryScreen.WorkingArea;
                float fitH = (wa.Height - 16) / (float)(MainForm.BaseH + MainForm.LogH + 40);
                float fitW = (wa.Width - 16) / (float)(MainForm.BaseW + 16);
                s = Math.Min(s, Math.Min(fitH, fitW));
            }
            catch (Exception) { }
            return Math.Max(0.75f, s);
        }

        // (GitHub #169) the whole exception goes to %TEMP%\inFAMOUS2-port-setup-crash.log, and the box says where
        static void Oops(Exception e)
        {
            string file = null;
            try
            {
                file = Path.Combine(Path.GetTempPath(), "inFAMOUS2-port-setup-crash.log");
                File.WriteAllText(file, string.Format("Setup.exe {0} {1:yyyy-MM-dd HH:mm}, Windows {2}\r\n{3}\r\n",
                    Application.ProductVersion, DateTime.Now, Environment.OSVersion.Version, e != null ? e.ToString() : "unknown error"));
            }
            catch (Exception) { file = null; }
            try
            {
                MessageBox.Show("Setup ran into a problem it did not expect:\n\n" + Util.Describe(e) +
                    "\n\nPlease report it on GitHub (SamiEnazi/infamous2-port, Issues) with a screenshot of this message" +
                    (file != null ? " and the text of the file " + file + "." : ".") +
                    "\n\n(Ctrl+C copies this message.)",
                    MainForm.Title, MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
            catch (Exception) { }
        }
    }

    // Command-line switches, for testing (README.md), and RecompLauncher's --prepare / --play (class Headless).
    sealed class Opts
    {
        public bool Prepare, Play, DryRun;
        public List<string> PlayArgs = new List<string>();   // after --play: play.ps1's own options
        public string Page, Disc, Rpcs3, Folder;
        public string DiscKey, Rap;      // --disc-key <file> (an encrypted .iso), --rap <file> (a PSN copy's license)
        public bool TestBuild, NoShortcut, ExitWhenDone, NoCleanup, OnlyCache, TestFailBuild;
        public bool NoRpcs3;             // --no-rpcs3 (or PORT_SETUP_NO_RPCS3=1): RPCS3 is not looked for, nor used
        public bool NoPgo, Pgo;          // the window's "Optimise for this PC" box off; --prepare / --no-window with it
        public bool Update, NoWindow;    // --update [--no-window]: the newest port over --folder (the updater)
        public bool Launcher;            // --launcher: the game launcher (Launcher.cs) for --folder or Setup.exe's folder
        public string To;                // --to v0.5.1: the version the update brings (only shown)

        public static Opts Parse(string[] a)
        {
            Opts o = new Opts();
            o.NoRpcs3 = Environment.GetEnvironmentVariable("PORT_SETUP_NO_RPCS3") == "1";
            for (int i = 0; i < a.Length; i++)
            {
                string k = a[i].ToLowerInvariant();
                string v = i + 1 < a.Length ? a[i + 1] : null;
                // --game=<path> (one argument, flag and file together): how RecompLauncher passes a file that may be
                // left out (an optional input, or the copy under keeps_copy). The value is then not the next argument.
                int eq = k.StartsWith("--", StringComparison.Ordinal) ? k.IndexOf('=') : -1;
                if (eq > 2)
                {
                    v = a[i].Substring(eq + 1);
                    k = k.Substring(0, eq);
                    switch (k)
                    {
                        case "--disc": case "--game": o.Disc = v; break;
                        case "--rpcs3": o.Rpcs3 = v; break;
                        case "--disc-key": o.DiscKey = v; break;
                        case "--rap": o.Rap = v; break;
                        case "--folder": o.Folder = v; break;
                        case "--to": o.To = v; break;
                        case "--page": o.Page = v; break;
                    }
                    continue;
                }
                switch (k)
                {
                    case "--prepare": o.Prepare = true; break;
                    case "--dry-run": o.DryRun = true; break;
                    case "--play":
                        o.Play = true;
                        for (i++; i < a.Length; i++)
                        {
                            if (string.Equals(a[i], "--dry-run", StringComparison.OrdinalIgnoreCase)) o.DryRun = true;
                            else o.PlayArgs.Add(a[i]);
                        }
                        break;
                    case "--page": o.Page = v; i++; break;
                    case "--disc":
                    case "--game": o.Disc = v; i++; break;   // --game: the name launchers and the Recomp Standards use
                    case "--rpcs3": o.Rpcs3 = v; i++; break;
                    case "--disc-key": o.DiscKey = v; i++; break;
                    case "--rap": o.Rap = v; i++; break;
                    case "--no-rpcs3": o.NoRpcs3 = true; break;
                    case "--folder": o.Folder = v; i++; break;
                    case "--test-build": o.TestBuild = true; break;
                    case "--no-shortcut": o.NoShortcut = true; break;
                    case "--exit-when-done": o.ExitWhenDone = true; break;
                    case "--no-cleanup": o.NoCleanup = true; break;
                    case "--only-cache": o.OnlyCache = true; break;
                    case "--test-fail-build": o.TestFailBuild = true; break;
                    case "--no-pgo": o.NoPgo = true; break;
                    case "--pgo": o.Pgo = true; break;
                    case "--update": o.Update = true; break;
                    case "--no-window": o.NoWindow = true; break;
                    case "--to": o.To = v; i++; break;
                    case "--launcher": o.Launcher = true; break;
                }
            }
            return o;
        }
    }

    // ------------------------------------------------------------------ look

    // The "Living comic" look of the launcher (Comic.cs): ink on cream paper, red for the main action, blue ink links.
    // Every colour pair here reads at 4.5:1 or better.
    static class Theme
    {
        public static readonly Color Bg = Comic.Paper;
        public static readonly Color Card = Comic.PaperDeep;
        public static readonly Color CardHi = Color.FromArgb(250, 240, 200);
        public static readonly Color Line = Color.FromArgb(150, 140, 120);
        public static readonly Color Text = Comic.Ink;
        public static readonly Color Dim = Comic.Muted;
        public static readonly Color Accent = Comic.BlueInk;
        public static readonly Color AccentHover = Comic.RedHot;
        public static readonly Color AccentDown = Color.FromArgb(160, 24, 16);
        public static readonly Color AccentHi = Comic.RedInk;
        public static readonly Color SelBg = Comic.Yellow;
        public static readonly Color Good = Comic.GreenInk;
        public static readonly Color Bad = Comic.RedInk;
        public static readonly Color Ink = Comic.Ink;
        public static readonly Color LogBg = Color.FromArgb(22, 20, 18);

        public static float Scale = 1f;
        public static Font Body, Small, Bold, H1, H2, Btn, BtnHuge, Mono;

        // Fonts in pixels times Scale, so text and layout always scale together.
        public static void Init(float scale)
        {
            Scale = scale;
            Body = Px(Fonts.Body, 14f, FontStyle.Regular);
            Small = Px(Fonts.Body, 12.5f, FontStyle.Regular);
            Bold = Px(Fonts.Body, 15f, FontStyle.Bold);
            H1 = Px(Fonts.Head, 34f, FontStyle.Regular);
            H2 = Px(Fonts.Head, 20f, FontStyle.Regular);
            Btn = Px(Fonts.Head, 16f, FontStyle.Regular);
            BtnHuge = Px(Fonts.Head, 30f, FontStyle.Regular);
            Mono = Px(Fonts.Mono, 12f, FontStyle.Regular);
        }

        static Font Px(FontFamily face, float px, FontStyle st) { return Fonts.Px(face, px * Scale, st); }

        public static int S(double v) { return (int)Math.Round(v * Scale); }

        public static GraphicsPath Round(RectangleF r, float radius)
        {
            GraphicsPath p = new GraphicsPath();
            float d = Math.Min(radius * 2, Math.Min(r.Width, r.Height));
            if (d <= 1) { p.AddRectangle(r); return p; }
            p.AddArc(r.X, r.Y, d, d, 180, 90);
            p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
            p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
            p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
            p.CloseFigure();
            return p;
        }

        public static LinkLabel Link(string text, Font f)
        {
            LinkLabel l = new LinkLabel();
            l.Text = text; l.Font = f; l.AutoSize = true; l.UseMnemonic = false;
            l.LinkColor = Accent; l.ActiveLinkColor = AccentHi; l.VisitedLinkColor = Accent;
            l.LinkBehavior = LinkBehavior.HoverUnderline; l.ForeColor = Dim;
            l.BackColor = Bg;
            return l;
        }
    }

    interface IAnimated { bool Animating { get; } }

    // One shared animation clock for the progress bar's shine.
    static class Anim
    {
        public static int Frame;
        static readonly List<Control> live = new List<Control>();

        public static void Add(Control c)
        {
            live.Add(c);
            c.Disposed += delegate { live.Remove(c); };
        }

        public static void Tick()
        {
            Frame++;
            foreach (Control c in live.ToArray())
            {
                IAnimated a = c as IAnimated;
                if (a != null && a.Animating && c.Visible && c.IsHandleCreated) c.Invalidate();
            }
        }
    }

    static class Native
    {
        [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
        [DllImport("dwmapi.dll")] public static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);
        [DllImport("kernel32.dll")] static extern uint SetThreadExecutionState(uint flags);

        // Keep the PC from going to sleep during a long build.
        public static void KeepAwake(bool on)
        {
            try { SetThreadExecutionState(on ? 0x80000001u : 0x80000000u); } catch (Exception) { }
        }

        // A dark title bar to match (Windows 10 1809+ and 11; ignored elsewhere).
        public static void DarkTitle(IntPtr h, Color caption)   // (the comic's: ink)
        {
            try
            {
                int on = 1;
                if (DwmSetWindowAttribute(h, 20, ref on, 4) != 0) DwmSetWindowAttribute(h, 19, ref on, 4);
                int c = caption.R | (caption.G << 8) | (caption.B << 16);
                DwmSetWindowAttribute(h, 35, ref c, 4);
            }
            catch (Exception) { }
        }
    }

    // The icon: embedded by build.cmd (/resource), else tools\setup.ico beside Setup.exe.
    static class Res
    {
        static byte[] ico;

        static byte[] IcoBytes(string dir)
        {
            if (ico != null) return ico;
            try
            {
                using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream("setup.ico"))
                {
                    if (s != null) { MemoryStream m = new MemoryStream(); s.CopyTo(m); ico = m.ToArray(); return ico; }
                }
            }
            catch (Exception) { }
            try
            {
                string p = Path.Combine(dir, "tools\\setup.ico");
                if (File.Exists(p)) ico = File.ReadAllBytes(p);
            }
            catch (Exception) { }
            return ico;
        }

        public static Icon WindowIcon(string dir)
        {
            byte[] b = IcoBytes(dir);
            if (b != null) { try { return new Icon(new MemoryStream(b)); } catch (Exception) { } }
            try { return Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch (Exception) { return null; }
        }

        // The biggest picture in the .ico (the 256 px one is a PNG), for the logo.
        public static Image Logo(string dir)
        {
            byte[] b = IcoBytes(dir);
            if (b == null || b.Length < 22) return null;
            try
            {
                int n = BitConverter.ToUInt16(b, 4), best = -1, bestW = 0;
                for (int i = 0; i < n; i++)
                {
                    int o = 6 + 16 * i;
                    int w = b[o] == 0 ? 256 : b[o];
                    if (w > bestW) { bestW = w; best = o; }
                }
                if (best < 0) return null;
                int size = (int)BitConverter.ToUInt32(b, best + 8), off = (int)BitConverter.ToUInt32(b, best + 12);
                if (b[off] == 0x89 && b[off + 1] == 0x50)
                {
                    using (MemoryStream m = new MemoryStream(b, off, size))
                    using (Image img = Image.FromStream(m))
                        return new Bitmap(img);
                }
                using (Icon ic = new Icon(new MemoryStream(b), bestW, bestW)) return ic.ToBitmap();
            }
            catch (Exception) { return null; }
        }
    }

    // ------------------------------------------------------------------ helpers

    static class Util
    {
        public static readonly string[] Titles = { "BCES01143", "BCES01144", "BCES01229", "BCUS98125", "BCAS20181", "NPUA80638", "NPEA00318" };

        // Re-read PATH from the registry (Machine + User), so the checks see what the PC has now.
        public static void RefreshPath()
        {
            try
            {
                string m = Environment.GetEnvironmentVariable("Path", EnvironmentVariableTarget.Machine) ?? "";
                string u = Environment.GetEnvironmentVariable("Path", EnvironmentVariableTarget.User) ?? "";
                string cur = Environment.GetEnvironmentVariable("Path") ?? "";
                HashSet<string> seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                List<string> parts = new List<string>();
                foreach (string s in (m + ";" + u + ";" + cur).Split(';'))
                {
                    string t = Environment.ExpandEnvironmentVariables(s.Trim());
                    if (t.Length == 0) continue;
                    if (seen.Add(t.TrimEnd('\\'))) parts.Add(t);
                }
                Environment.SetEnvironmentVariable("Path", string.Join(";", parts));
            }
            catch (Exception) { }
        }

        public static string PowerShellExe()
        {
            string p = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "WindowsPowerShell\\v1.0\\powershell.exe");
            return File.Exists(p) ? p : "powershell.exe";
        }

        // PowerShell running one of the port's own scripts: -File (no inline code), under this process's
        // RemoteSigned policy, which also runs them on a PC left at Windows' default (Restricted). The
        // scripts Setup downloads and unpacks itself carry no "downloaded from the internet" mark.
        public static string PowerShellFile(string ps1, bool interactive)
        {
            return "-NoProfile " + (interactive ? "" : "-NonInteractive ") + "-ExecutionPolicy RemoteSigned -File " + Arg(ps1);
        }

        // RemoteSigned refuses a script that carries the mark: a release ZIP downloaded with a browser and
        // unpacked with Explorer. PowerShell's own error says so in words the player can't act on.
        public static bool ScriptBlocked(string stderr)
        {
            return stderr != null && (stderr.Contains("PSSecurityException") || stderr.Contains("UnauthorizedAccess"));
        }

        // The fix the player would do by hand (Properties > Unblock), done for the port's own folder only: the
        // "downloaded from the internet" mark is the file's Zone.Identifier stream. Folders that hold no files
        // from the ZIP (game\ with its links to the player's disc, the build tools, builds, git) are not entered,
        // nor any linked folder. Returns how many files lost the mark.
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool DeleteFileW(string path);
        public static int UnblockTree(string root)
        {
            int n = 0;
            Stack<string> dirs = new Stack<string>();
            dirs.Push(root);
            while (dirs.Count > 0)
            {
                string d = dirs.Pop();
                try
                {
                    foreach (string f in Directory.GetFiles(d))
                        if (DeleteFileW(f + ":Zone.Identifier")) n++;
                    foreach (string sub in Directory.GetDirectories(d))
                    {
                        string name = Path.GetFileName(sub).ToLowerInvariant();
                        if (d == root && (name == "game" || name == "tools-cache" || name == "work" || name == "deps" || name == ".git")) continue;
                        if (name.StartsWith("build")) continue;
                        if ((File.GetAttributes(sub) & FileAttributes.ReparsePoint) != 0) continue;
                        dirs.Push(sub);
                    }
                }
                catch (Exception) { }
            }
            return n;
        }

        public const string BlockedHelp = "Windows marked the port's files as downloaded from the internet, so PowerShell won't run its " +
            "scripts. Right-click the ZIP you downloaded, choose Properties, tick Unblock, press OK and unpack it again " +
            "(or use Setup.exe on its own: it downloads the port itself)";

        // One command-line argument, quoted the way Windows splits them again.
        public static string Arg(string s)
        {
            bool plain = s.Length > 0;
            foreach (char ch in s)
                if (!(ch < 128 && (char.IsLetterOrDigit(ch) || "\\/:._-".IndexOf(ch) >= 0))) { plain = false; break; }
            if (plain) return s;
            StringBuilder b = new StringBuilder("\"");
            int bs = 0;
            foreach (char c in s)
            {
                if (c == '\\') { bs++; continue; }
                if (c == '"') { b.Append('\\', bs * 2 + 1); b.Append('"'); bs = 0; continue; }
                b.Append('\\', bs); bs = 0;
                b.Append(c);
            }
            b.Append('\\', bs * 2);
            b.Append('"');
            return b.ToString();
        }

        // Only Windows' own folders: the build's PATH in the --only-cache test.
        public static string WindowsPath()
        {
            string w = Environment.GetFolderPath(Environment.SpecialFolder.Windows);
            return string.Join(";", new string[] { Path.Combine(w, "System32"), w, Path.Combine(w, "System32\\Wbem"),
                                                   Path.Combine(w, "System32\\WindowsPowerShell\\v1.0") });
        }

        // PORT_SETUP_SCALE=1.25 / 1.5: the window drawn as at that Windows display scaling (tests: screenshots of the
        // layouts at 125% and 150% on any screen); it is still made smaller to fit the screen.
        public static float TestScale(float dpi)
        {
            double v;
            string e = Environment.GetEnvironmentVariable("PORT_SETUP_SCALE");
            return !string.IsNullOrEmpty(e) && double.TryParse(e, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out v) && v >= 0.5 && v <= 4
                ? (float)v : dpi;
        }

        // (GitHub #169) What went wrong, in words that make the next bug report useful. A problem Setup expects (a
        // file, the network, a stop) keeps its own words; anything else is a bug in Setup: its type and where it
        // happened go with it (the top frame, and Setup's own first frame when the top one is inside .NET).
        public static string Describe(Exception ex)
        {
            if (ex == null) return "unknown error";
            if (ex is IOException || ex is UnauthorizedAccessException || ex is WebException || ex is OperationCanceledException) return ex.Message;
            string where = Where(ex);
            return "Setup ran into a bug (" + ex.GetType().Name + (where != null ? " in " + where : "") + "): " + ex.Message.TrimEnd('.', ' ') + ".";
        }

        static string Where(Exception ex)
        {
            try
            {
                StackFrame[] fs = new StackTrace(ex, false).GetFrames();
                if (fs == null) return null;
                string top = null, own = null;
                foreach (StackFrame f in fs)
                {
                    MethodBase m = f.GetMethod();
                    if (m == null) continue;
                    string n = (m.DeclaringType != null ? m.DeclaringType.Name + "." : "") + m.Name;
                    if (top == null) top = n;
                    if (m.DeclaringType != null && m.DeclaringType.Namespace == "Inf2Setup") { own = n; break; }
                }
                return top == null ? null : own == null || own == top ? top : top + ", from " + own;
            }
            catch (Exception) { return null; }
        }

        // The whole exception (type, message, every frame, inner ones too) as log lines, for "Copy log".
        public static string[] TraceLines(Exception ex)
        {
            if (ex == null) return new string[0];
            string[] ls = ex.ToString().Replace("\r", "").Split('\n');
            for (int i = 0; i < ls.Length; i++) ls[i] = "  | " + ls[i].TrimEnd();
            return ls;
        }

        // PORT_SETUP_TEST_THROW=<place>: a NullReferenceException there, to test how Setup reports a bug (README.md).
        public static void TestThrow(string place)
        {
            if (string.Equals(Environment.GetEnvironmentVariable("PORT_SETUP_TEST_THROW"), place, StringComparison.OrdinalIgnoreCase))
            {
                string s = null;
                if (s.Length == 0) return;
            }
        }

        public static bool HasPort(string dir)
        {
            try { return !string.IsNullOrEmpty(dir) && File.Exists(Path.Combine(dir, "tools\\setup_common.ps1")); }
            catch (Exception) { return false; }
        }

        // The port with its engine and port base, folders of the one repository since v0.5.0 (a finished
        // download or a git clone).
        // Directory.Move, tried again for up to 30 s: a virus scanner (or Windows Search) still reading a file that
        // was just unpacked makes the move fail with "Access to the path is denied" for a moment.
        public static void MoveDir(string src, string dst)
        {
            for (int i = 0; ; i++)
            {
                try { Directory.Move(src, dst); return; }
                catch (Exception ex)
                {
                    if (!(ex is IOException || ex is UnauthorizedAccessException) || i >= 60 || Directory.Exists(dst)) throw;
                    Thread.Sleep(500);
                }
            }
        }

        public static bool PortComplete(string dir)
        {
            try
            {
                return HasPort(dir) && File.Exists(Path.Combine(dir, "engine\\CMakeLists.txt")) &&
                       File.Exists(Path.Combine(dir, "base\\infamous2-lle\\CMakeLists.txt"));
            }
            catch (Exception) { return false; }
        }

        public static string BuiltExe(string repo) { return Path.Combine(repo, "work\\port\\build\\Infamous2Recomp.exe"); }

        // (GitHub #40) The game program and its module (Infamous2Game.dll, or the _v2 one of a processor without AVX2)
        // missing or empty: antivirus removed them after the build (tools\port_paths.ps1 Get-MissingGameFiles).
        public static List<string> MissingGameFiles(string repo)
        {
            List<string> gone = new List<string>();
            string b = Path.GetDirectoryName(BuiltExe(repo));
            Func<string, bool> ok = delegate(string n)
            {
                try { FileInfo f = new FileInfo(Path.Combine(b, n)); return f.Exists && f.Length > 0; } catch (Exception) { return false; }
            };
            if (!ok("Infamous2Recomp.exe")) gone.Add("Infamous2Recomp.exe");
            if (!ok("Infamous2Game.dll") && !ok("Infamous2Game_v2.dll")) gone.Add("Infamous2Game.dll");
            return gone;
        }

        // The plain words for it: short (one line under the button) or the steps (a message box)
        public static string MissingGameHelp(string repo, List<string> gone, bool steps)
        {
            string what = string.Join(" and ", gone.ToArray()) + (gone.Count > 1 ? " are" : " is");
            if (!steps)
                return "The game was built, but " + what + " gone from work\\port\\build: most likely your antivirus removed it. " +
                       "Add the port's folder as an exclusion in Windows Security, restore the file from Protection history if it is there, then press Try again.";
            return "The game was built, but " + what + " gone from work\\port\\build in\n" + repo + "\n\n" +
                   "Most likely your antivirus removed it right after Setup made it: a program built on your own PC is new to it.\n\n" +
                   "To fix it:\n" +
                   "1. Windows Security > Virus & threat protection > Manage settings > Exclusions > Add or remove exclusions > " +
                   "Add an exclusion > Folder, and choose the port's folder:\n   " + repo + "\n" +
                   "2. If it was quarantined: Windows Security > Virus & threat protection > Protection history, pick it and choose " +
                   "Restore (or Allow on device).\n" +
                   "3. Run Setup again (Try again): it builds the game again.\n\n" +
                   "Another antivirus (Avast, AVG, Norton, Bitdefender...) has the same kind of exclusion list and quarantine in its own settings.";
        }

        // An install Setup made before, where DefaultTarget would put it (no folder is created here).
        public static string ExistingInstall(string exeDir)
        {
            string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            string sys = Path.GetPathRoot(Environment.GetFolderPath(Environment.SpecialFolder.Windows));
            if (string.IsNullOrEmpty(sys)) sys = "C:\\";
            foreach (string c in new string[] { Path.Combine(exeDir, "inFAMOUS2-port"), Path.Combine(local, "inFAMOUS2-port"), Path.Combine(sys, "inFAMOUS2-port") })
                if (HasPort(c) && CanInstall(c)) return c;
            return null;
        }

        // port-version.txt (written by the download): the port's commit, or null. Since v0.5.0 the engine and
        // the port base are in that commit (engine\, base\); the "toolkit" and "community/..." pin lines of
        // older downloads are only read past.
        public static string ReadPortVersion(string root)
        {
            try
            {
                string f = Path.Combine(root, "port-version.txt");
                if (!File.Exists(f)) return null;
                string v = null;
                foreach (string ln in File.ReadAllLines(f))
                {
                    string[] t = ln.Trim().Split(' ');
                    if (t.Length == 2 && t[0] == "SamiEnazi/infamous2-port") v = t[1];
                }
                return v;
            }
            catch (Exception) { return null; }
        }

        // port-version.txt names the toolkit / port base pins (written by a Setup.exe of v0.4.2 or older, or a
        // release zip before v0.5.0): toolkit\ and community\ then hold only that downloaded source.
        public static bool HadPins(string root)
        {
            try
            {
                string f = Path.Combine(root, "port-version.txt");
                if (!File.Exists(f)) return false;
                foreach (string ln in File.ReadAllLines(f))
                {
                    string[] t = ln.Trim().Split(' ');
                    if (t.Length == 3 && t[0] == "toolkit") return true;
                }
                return false;
            }
            catch (Exception) { return false; }
        }

        // What an update never writes into: the player's folders and files, the build's own folders, the
        // engine and the port base (those are swapped whole), and the toolkit\ and community\ folders of an
        // install from before v0.5.0. game\disc is a junction to the player's disc.
        static readonly string[] KeepTop = { "game", "work", "play", "saves-backup", "tools-cache", "deps", "build", "eboot", "engine", "base", "toolkit", "community" };
        // Pure source inside the port's download, replaced whole on an update (a file deleted upstream must not
        // stay behind: the engine's CMake builds every file it finds in libs\ and runtime\).
        public static readonly string[] SwapTop = { "engine", "base" };
        static readonly string[] KeepFiles = { "input.toml", "config.local.json", "Setup.exe", "port-version.txt", ".zip-source" };

        public static bool Protected(string rel)
        {
            string first = rel.Split('\\')[0];
            foreach (string t in KeepTop) if (string.Equals(first, t, StringComparison.OrdinalIgnoreCase)) return true;
            foreach (string f in KeepFiles) if (string.Equals(rel, f, StringComparison.OrdinalIgnoreCase)) return true;
            return false;
        }

        static bool IsLink(FileSystemInfo i) { return (i.Attributes & FileAttributes.ReparsePoint) != 0; }

        // True when no folder between root (not included) and dir is a link (a junction or a symlink).
        public static bool NoLinkBetween(string root, string dir, Dictionary<string, bool> seen)
        {
            string r = Path.GetFullPath(root).TrimEnd('\\'), d = Path.GetFullPath(dir).TrimEnd('\\');
            List<string> walked = new List<string>();
            bool ok = true;
            while (d.Length > r.Length && d.StartsWith(r + "\\", StringComparison.OrdinalIgnoreCase))
            {
                bool known;
                if (seen.TryGetValue(d, out known)) { ok = known; break; }
                walked.Add(d);
                DirectoryInfo di = new DirectoryInfo(d);
                if (di.Exists && IsLink(di)) { ok = false; break; }
                d = Path.GetDirectoryName(d);
            }
            foreach (string w in walked) seen[w] = ok;
            return ok;
        }

        // The first link at or inside dir (never followed), or null.
        public static string FindLink(string dir)
        {
            DirectoryInfo top = new DirectoryInfo(dir);
            if (!top.Exists) return null;
            if (IsLink(top)) return top.FullName;
            Stack<DirectoryInfo> st = new Stack<DirectoryInfo>();
            st.Push(top);
            while (st.Count > 0)
            {
                foreach (FileSystemInfo e in st.Pop().GetFileSystemInfos())
                {
                    if (IsLink(e)) return e.FullName;
                    DirectoryInfo sub = e as DirectoryInfo;
                    if (sub != null) st.Push(sub);
                }
            }
            return null;
        }

        // Delete a folder Setup made or replaces, and refuse if a link is anywhere inside it.
        public static void DeleteTree(string dir)
        {
            if (!Directory.Exists(dir)) return;
            string link = FindLink(dir);
            if (link != null) throw new IOException("Setup will not delete " + dir + ": it contains a link (" + link + ")");
            foreach (string f in Directory.GetFiles(dir, "*", SearchOption.AllDirectories))
            {
                FileAttributes a = File.GetAttributes(f);
                if ((a & FileAttributes.ReadOnly) != 0) File.SetAttributes(f, a & ~FileAttributes.ReadOnly);
            }
            Directory.Delete(dir, true);
        }

        // Copy a folder's files (links are skipped, never followed); returns how many.
        public static int CopyTree(string src, string dst)
        {
            int n = 0;
            DirectoryInfo top = new DirectoryInfo(src);
            if (!top.Exists || IsLink(top)) return 0;
            Directory.CreateDirectory(dst);
            foreach (FileSystemInfo e in top.GetFileSystemInfos())
            {
                if (IsLink(e)) continue;
                if (e is DirectoryInfo) n += CopyTree(e.FullName, Path.Combine(dst, e.Name));
                else { File.Copy(e.FullName, Path.Combine(dst, e.Name), true); n++; }
            }
            return n;
        }

        // Two files with the same bytes (an update keeps such a file's time: the build files stay valid for it).
        public static bool SameFile(string a, string b)
        {
            try
            {
                FileInfo fa = new FileInfo(a), fb = new FileInfo(b);
                if (!fa.Exists || !fb.Exists || fa.Length != fb.Length) return false;
                using (FileStream x = new FileStream(a, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 1 << 16))
                using (FileStream y = new FileStream(b, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 1 << 16))
                {
                    byte[] p = new byte[1 << 16], q = new byte[1 << 16];
                    while (true)
                    {
                        int n = x.Read(p, 0, p.Length);
                        if (n <= 0) return true;
                        int m = 0;
                        while (m < n) { int r = y.Read(q, m, n - m); if (r <= 0) return false; m += r; }
                        for (int i = 0; i < n; i++) if (p[i] != q[i]) return false;
                    }
                }
            }
            catch (Exception) { return false; }
        }

        // A drive the port can be installed on (v0.6.0: the port's folder holds its own copy of the game, no link out,
        // so any local drive; a network drive is too slow for the build).
        public static bool CanInstall(string path)
        {
            return DriveProblem(path) != "a network drive";
        }
        // null when the drive is fine, else what it is ("exFAT", "FAT32", "a network drive", ...).
        public static string DriveProblem(string path)
        {
            try
            {
                string root = Path.GetPathRoot(Path.GetFullPath(path));
                if (string.IsNullOrEmpty(root) || root.StartsWith("\\\\", StringComparison.Ordinal)) return "a network drive";
                DriveInfo di = new DriveInfo(root);
                if (di.DriveType == DriveType.Network) return "a network drive";
                if (!di.IsReady) return "a drive that is not ready";
                string f = di.DriveFormat;
                if (string.Equals(f, "NTFS", StringComparison.OrdinalIgnoreCase) || string.Equals(f, "ReFS", StringComparison.OrdinalIgnoreCase)) return null;
                return "a " + f + " drive";
            }
            catch (Exception) { return "a drive Setup could not read"; }
        }
        // The log line when a downloaded-alone Setup.exe could not use the folder next to itself
        // because of its drive, or null.
        public static string LinkNote(string exeDir, string target)
        {
            string p = DriveProblem(exeDir);
            if (p == null || string.Equals(Path.GetFullPath(target), Path.GetFullPath(Path.Combine(exeDir, "inFAMOUS2-port")), StringComparison.OrdinalIgnoreCase)) return null;
            return "Setup.exe is on " + p + ": installing into " + target + " instead.";
        }

        // Where a downloaded-alone Setup.exe puts the game: next to itself, else in the user's local
        // app data, else on the system drive; a plain path (build tools dislike other alphabets) with
        // about 15 GB free, on a drive that can hold the game\disc link (CanLink). An earlier download
        // is used again (not one on a drive that cannot link: that install could never finish).
        public static string DefaultTarget(string exeDir)
        {
            string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            string sys = Path.GetPathRoot(Environment.GetFolderPath(Environment.SpecialFolder.Windows));
            if (string.IsNullOrEmpty(sys)) sys = "C:\\";
            string[] cands = { Path.Combine(exeDir, "inFAMOUS2-port"), Path.Combine(local, "inFAMOUS2-port"), Path.Combine(sys, "inFAMOUS2-port") };
            foreach (string c in cands) if (HasPort(c) && CanInstall(c)) return c;
            foreach (string c in cands)
            {
                try
                {
                    if (!IsAscii(c)) continue;
                    if (!CanInstall(c)) continue;
                    if (Directory.Exists(c) && !EmptyDir(c)) continue;
                    DriveInfo di = new DriveInfo(Path.GetPathRoot(c));
                    if (!di.IsReady || di.AvailableFreeSpace < (20L << 30)) continue;   // the game's copy (~9 GB) and the build
                    string parent = Path.GetDirectoryName(c);
                    Directory.CreateDirectory(parent);
                    string probe = Path.Combine(parent, ".inf2-setup-probe");
                    File.WriteAllText(probe, "");
                    File.Delete(probe);
                    return c;
                }
                catch (Exception) { }
            }
            return cands[1];
        }

        // config.local.json is written by setup_build.ps1 (it keeps "rpcs3").
        public static string ReadConfig(string repo, string key)
        {
            try
            {
                string f = Path.Combine(repo, "config.local.json");
                if (!File.Exists(f)) return null;
                Dictionary<string, object> d = new JavaScriptSerializer().DeserializeObject(File.ReadAllText(f)) as Dictionary<string, object>;
                object v;
                if (d != null && d.TryGetValue(key, out v) && v is string) return (string)v;
            }
            catch (Exception) { }
            return null;
        }

        static bool IsRpcs3(string d)
        {
            try { return !string.IsNullOrEmpty(d) && File.Exists(Path.Combine(d, "rpcs3.exe")); } catch (Exception) { return false; }
        }

        // rpcs3.exe in dir or one folder below it (or two, for the top of a drive)
        static string Look(string dir, int depth, Stopwatch sw)
        {
            if (sw.ElapsedMilliseconds > 6000 || string.IsNullOrEmpty(dir)) return null;
            try
            {
                if (!Directory.Exists(dir)) return null;
                if (IsRpcs3(dir)) return dir;
                if (depth == 0) return null;
                foreach (string sub in Directory.GetDirectories(dir))
                {
                    string n = Path.GetFileName(sub);
                    if (n.StartsWith("$") || n.Equals("Windows", StringComparison.OrdinalIgnoreCase) ||
                        n.Equals("System Volume Information", StringComparison.OrdinalIgnoreCase) ||
                        n.Equals("ProgramData", StringComparison.OrdinalIgnoreCase) || n.Equals("Users", StringComparison.OrdinalIgnoreCase))
                        continue;
                    string r = Look(sub, depth - 1, sw);
                    if (r != null) return r;
                }
            }
            catch (Exception) { }
            return null;
        }

        // RPCS3 is portable: the saved choice, a running RPCS3, next to Setup.exe, the user's folders,
        // Program Files, the top of each drive. A few seconds at most.
        public static string FindRpcs3(string exeDir, string repo)
        {
            if (repo != null) { string c = ReadConfig(repo, "rpcs3"); if (IsRpcs3(c)) return c; }
            try
            {
                foreach (Process p in Process.GetProcessesByName("rpcs3"))
                {
                    try { string d = Path.GetDirectoryName(p.MainModule.FileName); if (IsRpcs3(d)) return d; } catch (Exception) { }
                }
            }
            catch (Exception) { }
            Stopwatch sw = Stopwatch.StartNew();
            string home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            List<string> one = new List<string>();
            one.Add(exeDir);
            try { one.Add(Path.GetDirectoryName(exeDir)); } catch (Exception) { }
            foreach (string sub in new string[] { "Desktop", "Downloads", "Documents", "" }) one.Add(Path.Combine(home, sub));
            one.Add(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles));
            one.Add(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86));
            foreach (string d in one) { string r = Look(d, 1, sw); if (r != null) return r; }
            List<string> roots = new List<string>();
            try
            {
                foreach (DriveInfo di in DriveInfo.GetDrives())
                    if (di.DriveType == DriveType.Fixed && di.IsReady) roots.Add(di.RootDirectory.FullName);
            }
            catch (Exception) { }
            roots.Sort(delegate(string a, string b) { return string.Compare(a, b, StringComparison.OrdinalIgnoreCase); });
            foreach (string d in roots) { string r = Look(d, 2, sw); if (r != null) return r; }
            return null;
        }

        // A game folder: a disc copy (PS3_GAME\PARAM.SFO) or a digital (PSN) one, which has no PS3_GAME: its title folder
        // (NPUA80638, NPEA00318) holds PARAM.SFO and USRDIR\EBOOT.BIN, in RPCS3's dev_hdd0\game or wherever the player
        // copied it (GitHub #40: Setup only took the disc layout).
        public static bool IsDisc(string d)
        {
            try { return !string.IsNullOrEmpty(d) && (File.Exists(Path.Combine(d, "PS3_GAME\\PARAM.SFO")) || IsDigital(d)); } catch (Exception) { return false; }
        }

        public static bool IsDigital(string d)
        {
            try
            {
                if (string.IsNullOrEmpty(d) || !File.Exists(Path.Combine(d, "USRDIR\\EBOOT.BIN"))) return false;
                string id = SfoTitleId(Path.Combine(d, "PARAM.SFO"));
                return id != null && id.StartsWith("NP", StringComparison.Ordinal);
            }
            catch (Exception) { return false; }
        }

        // Why a folder is not a game, for a message: a PSN title folder (it has USRDIR\EBOOT.BIN) whose PARAM.SFO is
        // missing, empty or another game's gets its own sentence, anything else the general one.
        public static string NotGameWhy(string d)
        {
            string gen = "no PS3_GAME folder in it, and not a PSN game folder (PARAM.SFO + USRDIR\\EBOOT.BIN)";
            try
            {
                if (string.IsNullOrEmpty(d) || !File.Exists(Path.Combine(d, "USRDIR\\EBOOT.BIN"))) return gen;
                string id = SfoTitleId(Path.Combine(d, "PARAM.SFO"));
                if (id == null) return "it looks like a PSN game folder (it has USRDIR\\EBOOT.BIN) but its PARAM.SFO is missing or not readable: copy the whole folder from RPCS3's dev_hdd0\\game again";
                return "its PARAM.SFO is for " + id + ", not for the PSN version of inFAMOUS 2 (NPUA80638 / NPEA00318)";
            }
            catch (Exception) { return gen; }
        }

        // PARAM.SFO's TITLE_ID, or null (the format: tools\setup_common.ps1 Read-Sfo)
        public static string SfoTitleId(string sfo)
        {
            try
            {
                if (!File.Exists(sfo)) return null;
                byte[] b = File.ReadAllBytes(sfo);
                if (b.Length < 20 || b[1] != 0x50 || b[2] != 0x53 || b[3] != 0x46) return null;
                int keys = BitConverter.ToInt32(b, 8), data = BitConverter.ToInt32(b, 12), n = BitConverter.ToInt32(b, 16);
                for (int i = 0; i < n && 20 + 16 * i + 16 <= b.Length; i++)
                {
                    int e = 20 + 16 * i, k = keys + BitConverter.ToUInt16(b, e), end = k;
                    while (end < b.Length && b[end] != 0) end++;
                    if (Encoding.ASCII.GetString(b, k, end - k) != "TITLE_ID") continue;
                    int len = BitConverter.ToInt32(b, e + 4), off = data + BitConverter.ToInt32(b, e + 12);
                    if (off < 0 || off + len > b.Length) return null;
                    return Encoding.UTF8.GetString(b, off, len).TrimEnd('\0');
                }
            }
            catch (Exception) { }
            return null;
        }

        // One of RPCS3's PS3 folders (dev_hdd0, dev_flash): where config\vfs.yml puts it (RPCS3 lets the player
        // move them), else <RPCS3>\<name>. null when rpcs3 is not RPCS3's folder.
        public static string Rpcs3Dir(string rpcs3, string name)
        {
            if (!IsRpcs3(rpcs3)) return null;
            string dir = Path.Combine(rpcs3, name);
            try
            {
                foreach (string y in new string[] { Path.Combine(rpcs3, "config\\vfs.yml"), Path.Combine(rpcs3, "vfs.yml") })
                {
                    if (!File.Exists(y)) continue;
                    string emu = "", val = null;
                    foreach (string raw in File.ReadAllLines(y))
                    {
                        int c = raw.IndexOf(": ", StringComparison.Ordinal);
                        if (c <= 0) continue;
                        string k = raw.Substring(0, c).Trim().Trim('"'), v = raw.Substring(c + 2).Trim().Trim('"');
                        if (k == "$(EmulatorDir)") emu = v;
                        else if (k.Trim('/') == name) val = v;
                    }
                    if (!string.IsNullOrEmpty(val))
                    {
                        string v = val.Replace("$(EmulatorDir)", emu.Length > 0 ? emu : rpcs3 + "\\").Replace('/', '\\').TrimEnd('\\');
                        if (!Path.IsPathRooted(v)) v = Path.Combine(rpcs3, v);
                        if (Directory.Exists(v)) dir = v;
                    }
                    break;
                }
            }
            catch (Exception) { }
            return dir;
        }

        // RPCS3's folder when the game folder is in one (...\dev_hdd0\game\<ID>): for a PSN copy, that RPCS3 has its
        // license, so Setup uses it to unlock the game's code. Else null.
        public static string Rpcs3OfGame(string disc)
        {
            try
            {
                string d = Path.GetFullPath(disc).TrimEnd('\\'), g = Path.GetDirectoryName(d), h = Path.GetDirectoryName(g);
                if (string.Equals(Path.GetFileName(g), "game", StringComparison.OrdinalIgnoreCase) &&
                    string.Equals(Path.GetFileName(h), "dev_hdd0", StringComparison.OrdinalIgnoreCase))
                {
                    string r = Path.GetDirectoryName(h);
                    if (IsRpcs3(r)) return r;
                }
            }
            catch (Exception) { }
            return null;
        }

        // The disc folder from RPCS3's game list: config\games.yml, lines like "BCES01143: <folder>/".
        public static string DetectDisc(string rpcs3)
        {
            try
            {
                if (string.IsNullOrEmpty(rpcs3)) return null;
                string yml = Path.Combine(rpcs3, "config\\games.yml");
                Dictionary<string, string> map = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                foreach (string raw in File.Exists(yml) ? File.ReadAllLines(yml) : new string[0])
                {
                    int c = raw.IndexOf(':');
                    if (c <= 0) continue;
                    string key = raw.Substring(0, c).Trim().Trim('"', '\'');
                    string val = raw.Substring(c + 1).Trim().Trim('"', '\'');
                    if (val.Length == 0) continue;
                    if (val.StartsWith("$(EmulatorDir)", StringComparison.OrdinalIgnoreCase)) val = Path.Combine(rpcs3, val.Substring(14).TrimStart('/', '\\'));
                    val = val.Replace('/', '\\').TrimEnd('\\');
                    if (!Path.IsPathRooted(val)) val = Path.Combine(rpcs3, val);
                    map[key] = val;
                }
                foreach (string id in Titles)
                {
                    string v;
                    if (map.TryGetValue(id, out v) && IsDisc(v)) return v;
                }
            }
            catch (Exception) { }
            try
            {
                string hdd = Rpcs3Dir(rpcs3, "dev_hdd0");
                if (hdd != null)
                    foreach (string id in Titles)
                        if (id.StartsWith("NP", StringComparison.Ordinal) && IsDigital(Path.Combine(hdd, "game\\" + id))) return Path.Combine(hdd, "game\\" + id);
            }
            catch (Exception) { }
            return null;
        }

        // Forgiving game-folder pick: the PS3_GAME folder itself, the folder one level above the disc or the PSN title
        // folder (e.g. RPCS3's dev_hdd0\game), or RPCS3's own folder.
        public static string NormalizeDisc(string p)
        {
            if (string.IsNullOrEmpty(p)) return p;
            try
            {
                p = p.TrimEnd('\\');
                if (string.Equals(Path.GetFileName(p), "PS3_GAME", StringComparison.OrdinalIgnoreCase)) return Path.GetDirectoryName(p);
                if (IsDisc(p)) return p;
                foreach (string id in Titles)
                    if (IsDisc(Path.Combine(p, id))) return Path.Combine(p, id);
                string hdd = Rpcs3Dir(p, "dev_hdd0");
                if (hdd != null)
                    foreach (string id in Titles)
                        if (IsDigital(Path.Combine(hdd, "game\\" + id))) return Path.Combine(hdd, "game\\" + id);
                foreach (string d in Directory.GetDirectories(p))
                    if (IsDisc(d)) return d;
            }
            catch (Exception) { }
            return p;
        }

        // The one pick: a game folder (IsDisc), or a disc image / PSN package file
        public static bool IsSource(string p)
        {
            try
            {
                if (string.IsNullOrEmpty(p)) return false;
                if (Directory.Exists(p)) return IsDisc(p);
                string x = Path.GetExtension(p).ToLowerInvariant();
                return File.Exists(p) && (x == ".iso" || x == ".pkg");
            }
            catch (Exception) { return false; }
        }

        public static bool IsAscii(string s)
        {
            foreach (char ch in s) if (ch > 126) return false;
            return true;
        }

        public static bool SamePath(string a, string b)
        {
            try { return string.Equals(Path.GetFullPath(a).TrimEnd('\\'), Path.GetFullPath(b).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase); }
            catch (Exception) { return false; }
        }

        public static bool EmptyDir(string d)
        {
            try { using (IEnumerator<string> en = Directory.EnumerateFileSystemEntries(d).GetEnumerator()) return !en.MoveNext(); }
            catch (Exception) { return false; }
        }

        public static void OpenUrl(string url)
        {
            try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); } catch (Exception) { }
        }

        public static void KillTree(int pid)
        {
            try
            {
                ProcessStartInfo si = new ProcessStartInfo("taskkill.exe", "/T /F /PID " + pid);
                si.UseShellExecute = false; si.CreateNoWindow = true;
                using (Process p = Process.Start(si)) p.WaitForExit(15000);
            }
            catch (Exception) { }
        }

        public static string Hash(string s)
        {
            uint h = 2166136261;
            foreach (char c in s) { h ^= c; h *= 16777619; }
            return h.ToString("x8");
        }

        // "[k/N] ..." as ninja prints it (N > 10, so cmake's "[0/2] Re-checking" is skipped).
        public static bool Ninja(string t, out int k, out int n)
        {
            k = n = 0;
            if (t.Length < 5 || t[0] != '[') return false;
            int i = 1;
            while (i < t.Length && char.IsDigit(t[i])) k = k * 10 + (t[i++] - '0');
            if (i == 1 || i >= t.Length || t[i] != '/') return false;
            int s = ++i;
            while (i < t.Length && char.IsDigit(t[i])) n = n * 10 + (t[i++] - '0');
            return i > s && i < t.Length && t[i] == ']' && n > 10 && k <= n;
        }

        // "... 45% ..." -> 45, else -1
        public static int Percent(string t)
        {
            int p = t.IndexOf('%');
            if (p < 1) return -1;
            int s = p;
            while (s > 0 && char.IsDigit(t[s - 1])) s--;
            int v;
            return p > s && int.TryParse(t.Substring(s, p - s), out v) ? v : -1;
        }

        // Run a hidden program and collect its output (used for the checks).
        public static int Capture(string file, string args, string dir, int timeoutMs, out string stdout, out string stderr)
        {
            ProcessStartInfo si = new ProcessStartInfo(file, args);
            si.UseShellExecute = false; si.CreateNoWindow = true;
            si.RedirectStandardOutput = true; si.RedirectStandardError = true; si.RedirectStandardInput = true;
            si.StandardOutputEncoding = Encoding.UTF8; si.StandardErrorEncoding = Encoding.UTF8;
            if (dir != null && Directory.Exists(dir)) si.WorkingDirectory = dir;
            using (Process p = Process.Start(si))
            {
                try { p.StandardInput.Close(); } catch (Exception) { }
                string o = "", e = "";
                Thread to = new Thread(delegate() { try { o = p.StandardOutput.ReadToEnd(); } catch (Exception) { } });
                Thread te = new Thread(delegate() { try { e = p.StandardError.ReadToEnd(); } catch (Exception) { } });
                to.IsBackground = true; te.IsBackground = true;
                to.Start(); te.Start();
                if (!p.WaitForExit(timeoutMs))
                {
                    KillTree(p.Id);
                    to.Join(3000); te.Join(3000);
                    stdout = o; stderr = "it did not answer within " + (timeoutMs / 1000) + " seconds";
                    return -1;
                }
                to.Join(10000); te.Join(10000);
                stdout = o; stderr = e;
                return p.ExitCode;
            }
        }
    }

    // ------------------------------------------------------------------ the one pick

    // What the player picked, told in one line before anything is downloaded: a game folder (disc or PSN), a disc
    // image (.iso: its PARAM.SFO read with a small ISO 9660 reader, the same as tools\game_source.py's), a PSN
    // package (.pkg: the content id in its header). Setup's scripts check it again, properly.
    // (hdtex) "HD texture pack" (a separate download, never made on the player's PC): what this PC can do with it, the same rule as the game's menu
    // (engine/libs/video/rsx_hdtex.c rsx_hdtex_verdict): video memory (2x textures take ~4x), free disk (~3 GB), cores.
    // A sign, never a block. Video memory from the display adapters' driver keys (qwMemorySize: 64-bit, unlike WMI's).
    static class HdCheck
    {
        public static int Verdict(string folder, out string text)
        {
            long vram = 0; string name = "";
            try
            {
                using (var cls = Microsoft.Win32.Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}"))
                    if (cls != null)
                        foreach (string sub in cls.GetSubKeyNames())
                        {
                            if (sub.Length != 4) continue;
                            using (var k = cls.OpenSubKey(sub))
                            {
                                if (k == null) continue;
                                long m = 0;
                                object q = k.GetValue("HardwareInformation.qwMemorySize");
                                if (q is long) m = (long)q;
                                else
                                {
                                    object d = k.GetValue("HardwareInformation.MemorySize");
                                    if (d is int) m = (uint)(int)d;
                                    else if (d is byte[] && ((byte[])d).Length >= 4) m = BitConverter.ToUInt32((byte[])d, 0);
                                }
                                if (m > vram) { vram = m; name = (k.GetValue("DriverDesc") as string) ?? ""; }
                            }
                        }
            }
            catch (Exception) { }
            double gb = vram / 1073741824.0;
            bool integrated = vram > 0 && (vram < (2L << 30) || (name.IndexOf("Intel", StringComparison.OrdinalIgnoreCase) >= 0 &&
                                                               name.IndexOf("Arc", StringComparison.OrdinalIgnoreCase) < 0));
            int v = 2;
            if (vram == 0) { v = 1; text = "could not read this PC's video memory: try it and see"; }
            else if (integrated || gb < 4.0) { v = 0; text = string.Format("not recommended here: {0}{1:0.#} GB of video memory", integrated ? "shared graphics, " : "", gb); }
            else if (gb < 6.0) { v = 1; text = string.Format("this PC can, with limits ({0:0.#} GB of video memory)", gb); }
            else text = string.Format("this PC can handle it ({0:0.#} GB of video memory)", gb);
            try
            {
                string root = Path.GetPathRoot(Path.GetFullPath(string.IsNullOrEmpty(folder) ? "." : folder));
                long free = new DriveInfo(root).AvailableFreeSpace;
                if (free < (3L << 30)) { if (v > 1) v = 1; text += string.Format("; only {0:0.#} GB free on {1}", free / 1073741824.0, root.TrimEnd('\\')); }
            }
            catch (Exception) { }
            return v;
        }

        // (GitHub #152 #166) the pack's .hd3 files where the game looks for them (rsx_hdtex.c hd_init_locked):
        // <port>\hdtex, then the zip's own hdtex folder one level deeper, Windows' "Extract All" folder, one folder above
        // the port. The count and the folder found (else <port>\hdtex).
        public static int PackFiles(string repo, out string folder)
        {
            folder = repo == null ? null : Path.Combine(repo, "hdtex");
            if (repo == null) return 0;
            string[] dirs = { "hdtex", "hdtex\\hdtex", "inFAMOUS2-port-HD-textures\\hdtex", "hdtex\\inFAMOUS2-port-HD-textures\\hdtex", "..\\hdtex" };
            foreach (string d in dirs)
            {
                try
                {
                    string p = Path.GetFullPath(Path.Combine(repo, d));
                    if (!Directory.Exists(p)) continue;
                    int n = Directory.GetFiles(p, "*.hd3").Length;
                    if (n > 0) { folder = p; return n; }
                }
                catch (Exception) { }
            }
            return 0;
        }

        // a pack file: <16 hex digits>.hd3 (a texture) or .skp (one the pack leaves out)
        static bool IsPackFile(string name)
        {
            if (name == null || name.Length != 20) return false;
            if (!name.EndsWith(".hd3", StringComparison.OrdinalIgnoreCase) && !name.EndsWith(".skp", StringComparison.OrdinalIgnoreCase)) return false;
            for (int i = 0; i < 16; i++) if (!Uri.IsHexDigit(name[i])) return false;
            return true;
        }

        // (GitHub #166) "Add its zip": the HD pack's zip unpacked into <port>\hdtex, flat. Only the pack's files are
        // taken, by file name (no path inside the zip is used), each written as .part and renamed, so a stopped run
        // leaves no half file and the next run skips what is already there. On a worker thread: progress (0..1) and
        // the end (null = done, else what went wrong) come back through the callbacks.
        public static void AddZip(string zip, string repo, Action<double> progress, Action<string> done)
        {
            ThreadPool.QueueUserWorkItem(delegate
            {
                string err = null;
                try
                {
                    string dest = Path.Combine(repo, "hdtex");
                    using (ZipArchive za = ZipFile.OpenRead(zip))
                    {
                        List<ZipArchiveEntry> take = new List<ZipArchiveEntry>();
                        long bytes = 0, need = 0;
                        foreach (ZipArchiveEntry e in za.Entries)
                        {
                            if (!IsPackFile(e.Name)) continue;
                            take.Add(e); bytes += e.Length;
                            FileInfo fi = new FileInfo(Path.Combine(dest, e.Name));
                            if (!(fi.Exists && fi.Length == e.Length)) need += e.Length;
                        }
                        if (take.Count == 0) throw new IOException(Path.GetFileName(zip) + " has no HD textures in it (.hd3 files): is it the HD texture pack's zip?");
                        string root = Path.GetPathRoot(Path.GetFullPath(repo));
                        long free = new DriveInfo(root).AvailableFreeSpace;
                        if (free < need + (256L << 20))
                            throw new IOException(string.Format("the pack needs {0:0.0} GB free on {1}, there is {2:0.0} GB", need / 1073741824.0, root.TrimEnd('\\'), free / 1073741824.0));
                        Directory.CreateDirectory(dest);
                        long got = 0; int shown = -1;
                        foreach (ZipArchiveEntry e in take)
                        {
                            string outPath = Path.Combine(dest, e.Name);
                            FileInfo fi = new FileInfo(outPath);
                            if (!(fi.Exists && fi.Length == e.Length))
                            {
                                string part = outPath + ".part";
                                e.ExtractToFile(part, true);
                                if (File.Exists(outPath)) File.Delete(outPath);
                                File.Move(part, outPath);
                            }
                            got += e.Length;
                            int pct = bytes > 0 ? (int)(got * 100 / bytes) : 100;
                            if (pct != shown) { shown = pct; progress(pct / 100.0); }
                        }
                    }
                }
                catch (Exception ex) { err = ex.Message; }
                done(err);
            });
        }

        // settings.ini: PS3_HDTEX=1 / 0, kept with the player's other lines
        public static bool Saved(string repo) { return IniOn(repo, "PS3_HDTEX", false); }
        public static void Save(string repo, bool on) { IniSet(repo, "PS3_HDTEX", on); }

        // a KEY=1 / KEY=0 line of settings.ini (unset = def), kept with the player's other lines
        public static bool IniOn(string repo, string key, bool def)
        {
            try
            {
                if (repo == null) return def;
                string p = Path.Combine(repo, "settings.ini");
                if (!File.Exists(p)) return def;
                foreach (string l in File.ReadAllLines(p))
                    if (l.StartsWith(key + "=", StringComparison.Ordinal)) return l.Length > key.Length + 1 && l[key.Length + 1] != '0';
            }
            catch (Exception) { }
            return def;
        }
        public static void IniSet(string repo, string key, bool on)
        {
            if (repo == null) return;
            try
            {
                string p = Path.Combine(repo, "settings.ini");
                var lines = File.Exists(p) ? new List<string>(File.ReadAllLines(p)) : new List<string>();
                bool done = false;
                for (int i = 0; i < lines.Count; i++)
                    if (lines[i].StartsWith(key + "=", StringComparison.Ordinal)) { lines[i] = key + "=" + (on ? "1" : "0"); done = true; }
                if (!done) lines.Add(key + "=" + (on ? "1" : "0"));
                File.WriteAllLines(p, lines.ToArray());
            }
            catch (Exception) { }
        }
    }

    sealed class Pick
    {
        public string Path, Kind = "", Title = "", Text = "";
        public bool Ok, Encrypted;
    }

    static class GameSniff
    {
        static string Where(string id)
        {
            switch (id)
            {
                case "BCES01143": case "BCES01144": return "Europe disc";
                case "BCES01229": return "Turkey disc";
                case "BCUS98125": return "USA disc";
                case "BCAS20181": return "Asia disc";
                case "NPUA80638": return "USA, PSN";
                case "NPEA00318": return "Europe, PSN";
            }
            return null;
        }

        // a PARAM.SFO value, or null
        public static string Sfo(byte[] b, string key)
        {
            try
            {
                if (b == null || b.Length < 20 || b[1] != 0x50 || b[2] != 0x53 || b[3] != 0x46) return null;
                int keys = BitConverter.ToInt32(b, 8), data = BitConverter.ToInt32(b, 12), n = BitConverter.ToInt32(b, 16);
                for (int i = 0; i < n && 20 + 16 * i + 16 <= b.Length; i++)
                {
                    int e = 20 + 16 * i, k = keys + BitConverter.ToUInt16(b, e), end = k;
                    while (end < b.Length && b[end] != 0) end++;
                    if (Encoding.ASCII.GetString(b, k, end - k) != key) continue;
                    int len = BitConverter.ToInt32(b, e + 4), off = data + BitConverter.ToInt32(b, e + 12);
                    if (off < 0 || off + len > b.Length) return null;
                    return Encoding.UTF8.GetString(b, off, len).TrimEnd('\0');
                }
            }
            catch (Exception) { }
            return null;
        }

        static byte[] Read(FileStream f, long off, int n)
        {
            byte[] b = new byte[n];
            f.Seek(off, SeekOrigin.Begin);
            int got = 0, r;
            while (got < n && (r = f.Read(b, got, n - got)) > 0) got += r;
            if (got == n) return b;
            byte[] c = new byte[got];
            Array.Copy(b, c, got);
            return c;
        }

        // the first bytes of rel ("PS3_GAME/PARAM.SFO") in an ISO 9660 image (its Joliet names when it has them), or null
        public static byte[] IsoHead(string iso, string rel, int max)
        {
            using (FileStream f = new FileStream(iso, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            {
                long lba = -1, size = 0;
                bool joliet = false;
                for (int s = 16; s < 64; s++)
                {
                    byte[] d = Read(f, s * 2048L, 2048);
                    if (d.Length < 2048 || Encoding.ASCII.GetString(d, 1, 5) != "CD001" || d[0] == 255) break;
                    if (d[0] == 1 && lba < 0) { lba = BitConverter.ToUInt32(d, 158); size = BitConverter.ToUInt32(d, 166); }
                    else if (d[0] == 2 && d[88] == 0x25 && d[89] == 0x2F && (d[90] == 0x40 || d[90] == 0x43 || d[90] == 0x45))
                    { lba = BitConverter.ToUInt32(d, 158); size = BitConverter.ToUInt32(d, 166); joliet = true; }
                }
                if (lba < 0) return null;
                string[] parts = rel.Split('/');
                bool dir = true;
                for (int i = 0; i < parts.Length; i++)
                {
                    if (!dir) return null;
                    byte[] data = Read(f, lba * 2048L, (int)Math.Min(size, 4 << 20));
                    int pos = 0;
                    bool hit = false;
                    while (pos < data.Length)
                    {
                        int ln = data[pos];
                        if (ln == 0) { pos = (pos / 2048 + 1) * 2048; continue; }
                        if (pos + 33 > data.Length) break;
                        int nl = data[pos + 32];
                        string name = joliet ? Encoding.BigEndianUnicode.GetString(data, pos + 33, nl) : Encoding.ASCII.GetString(data, pos + 33, nl);
                        int sc = name.IndexOf(';');
                        if (sc >= 0) name = name.Substring(0, sc);
                        name = name.TrimEnd('.');
                        if (string.Equals(name, parts[i], StringComparison.OrdinalIgnoreCase))
                        {
                            lba = BitConverter.ToUInt32(data, pos + 2); size = BitConverter.ToUInt32(data, pos + 10);
                            dir = (data[pos + 25] & 2) != 0;
                            hit = true;
                            break;
                        }
                        pos += ln;
                    }
                    if (!hit) return null;
                }
                if (dir) return null;
                return Read(f, lba * 2048L, (int)Math.Min(size, max));
            }
        }

        static Pick Told(Pick p, byte[] sfo, string kind)
        {
            p.Title = Sfo(sfo, "TITLE_ID") ?? "";
            string where = Where(p.Title), name = Sfo(sfo, "TITLE") ?? "", ver = Sfo(sfo, "APP_VER") ?? "";
            if (where == null) { p.Text = "That is " + (name.Length > 0 ? name : "another game") + " [" + p.Title + "], not inFAMOUS 2."; return p; }
            p.Ok = true;
            p.Text = (name.Length > 0 ? name : "inFAMOUS 2") + " \u00b7 " + where + " " + p.Title + (ver.Length > 0 ? " " + ver : "") + " \u00b7 " + kind;
            return p;
        }

        public static Pick Look(string path)
        {
            Pick p = new Pick();
            p.Path = path;
            try
            {
                if (string.IsNullOrEmpty(path)) { p.Text = ""; return p; }
                if (Directory.Exists(path))
                {
                    string d = Util.NormalizeDisc(path);
                    p.Path = d; p.Kind = "folder";
                    if (!Util.IsDisc(d))
                    {
                        string iso = null;
                        try
                        {
                            foreach (string f in Directory.GetFiles(path))
                            {
                                string x = System.IO.Path.GetExtension(f).ToLowerInvariant();
                                if (x == ".iso" || x == ".pkg") { iso = f; break; }
                            }
                        }
                        catch (Exception) { }
                        if (iso != null) return Look(iso);
                        p.Text = "No game in that folder: " + Util.NotGameWhy(d) + ".";
                        return p;
                    }
                    bool psn = Util.IsDigital(d);
                    string sfo = File.Exists(System.IO.Path.Combine(d, "PS3_GAME\\PARAM.SFO")) ? System.IO.Path.Combine(d, "PS3_GAME\\PARAM.SFO") : System.IO.Path.Combine(d, "PARAM.SFO");
                    return Told(p, File.ReadAllBytes(sfo), psn ? "the PSN version's folder" : "a game folder");
                }
                if (!File.Exists(path)) { p.Text = "That file or folder is not there."; return p; }
                byte[] h = new byte[0x60];
                using (FileStream f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) f.Read(h, 0, h.Length);
                if (h[0] == 0x7F && h[1] == (byte)'P' && h[2] == (byte)'K' && h[3] == (byte)'G')
                {
                    p.Kind = "pkg"; p.Encrypted = true;
                    string cid = Encoding.ASCII.GetString(h, 0x30, 0x24).TrimEnd('\0');
                    p.Title = cid.Length >= 16 ? cid.Substring(7, 9) : "";
                    string where = Where(p.Title);
                    if (where == null) { p.Text = "That package is " + cid + ", not inFAMOUS 2."; return p; }
                    if (p.Title.StartsWith("BC", StringComparison.Ordinal)) { p.Text = "That is an update or DLC package of the disc version, not the game. Choose your game instead: Setup gets the updates by itself, and takes DLC from RPCS3 (install the package there) or from the port's dlc folder."; return p; }
                    p.Ok = true;
                    p.Text = "inFAMOUS 2 \u00b7 " + where + " " + p.Title + " \u00b7 a .pkg package (your license, the .rap file, is asked for if it is not beside it)";
                    return p;
                }
                p.Kind = "iso";
                byte[] s = IsoHead(path, "PS3_GAME/PARAM.SFO", 65536);
                if (s == null) { p.Text = "That is not a PS3 game disc image (no PS3_GAME\\PARAM.SFO in it)."; return p; }
                byte[] core = IsoHead(path, "PS3_GAME/USRDIR/cache/psarc/core.psarc", 4);
                p.Encrypted = Sfo(s, "TITLE_ID") == null || (core != null && Encoding.ASCII.GetString(core) != "PSAR");
                if (Sfo(s, "TITLE_ID") == null) { p.Ok = true; p.Text = "An encrypted disc image: its disc key (a .dkey or .ird file) is asked for if it is not beside the image"; return p; }
                Told(p, s, p.Encrypted ? "an encrypted disc image (its disc key, a .dkey or .ird file, is asked for if it is not beside the image)" : "a disc image");
            }
            catch (Exception ex) { p.Text = "Setup can't read that: " + ex.Message; }
            return p;
        }
    }

    // ------------------------------------------------------------------ the checks

    sealed class Row
    {
        public bool? Ok;
        public string Name = "", Detail = "";
    }

    static class Checker
    {
        // The last Run could not start the scripts because Windows marked them as downloaded (error = BlockedHelp).
        public static volatile bool Blocked;

        // Files Setup unblocked itself (the ZIP was unpacked with Explorer): said once in the log.
        public static volatile int Unblocked;

        // Get-SetupChecks of tools\setup_common.ps1, as JSON (tools\setup_checks.ps1), in a hidden PowerShell.
        // Scripts refused for the "downloaded" mark: the port folder is unblocked and the checks run once more.
        public static List<Row> Run(string repo, string disc, string rpcs3, out string error) { return Run(repo, disc, rpcs3, null, null, out error); }

        public static List<Row> Run(string repo, string disc, string rpcs3, string discKey, string rap, out string error)
        {
            List<Row> rows = RunOnce(repo, disc, rpcs3, discKey, rap, out error);
            if (Blocked)
            {
                int n = Util.UnblockTree(repo);
                if (n > 0) { Unblocked += n; rows = RunOnce(repo, disc, rpcs3, discKey, rap, out error); }
            }
            return rows;
        }

        static List<Row> RunOnce(string repo, string disc, string rpcs3, string discKey, string rap, out string error)
        {
            error = null;
            Blocked = false;
            Trace = null;
            List<Row> rows = new List<Row>();
            try
            {
                string checks = Path.Combine(repo, "tools\\setup_checks.ps1");
                if (!File.Exists(checks)) { error = "tools\\setup_checks.ps1 is missing in " + repo; return rows; }
                string so, se;
                // no -Rpcs3 without one: Windows PowerShell 5.1 drops an empty argument after -File ("Missing an argument")
                int code = Util.Capture(Util.PowerShellExe(), Util.PowerShellFile(checks, false) + " -Disc " + Util.Arg(disc ?? "") +
                                        (string.IsNullOrEmpty(rpcs3) ? "" : " -Rpcs3 " + Util.Arg(rpcs3)) +
                                        (string.IsNullOrEmpty(discKey) ? "" : " -DiscKey " + Util.Arg(discKey)) +
                                        (string.IsNullOrEmpty(rap) ? "" : " -Rap " + Util.Arg(rap)), repo, 180000, out so, out se);
                int a = so.IndexOf('['), b = so.IndexOf('{');
                int start = a >= 0 && (b < 0 || a < b) ? a : b;
                if (start < 0)
                {
                    if (Util.ScriptBlocked(se)) { Blocked = true; error = Util.BlockedHelp; return rows; }
                    string first = (se ?? "").Trim();
                    int nl = first.IndexOf('\n');
                    if (nl > 0) first = first.Substring(0, nl).Trim();
                    error = first.Length > 0 ? first : "PowerShell gave no answer (exit code " + code + ")";
                    return rows;
                }
                object o = new JavaScriptSerializer().DeserializeObject(so.Substring(start));
                object[] arr = o as object[];
                if (arr == null && o is Dictionary<string, object>) arr = new object[] { o };
                if (arr == null) { error = "the checker's answer could not be read"; return rows; }
                foreach (object x in arr)
                {
                    Dictionary<string, object> d = x as Dictionary<string, object>;
                    if (d == null) continue;
                    Row r = new Row();
                    object v;
                    if (d.TryGetValue("Ok", out v) && v is bool) r.Ok = (bool)v;
                    r.Name = Str(d, "Name");
                    r.Detail = Str(d, "Detail");
                    rows.Add(r);
                }
            }
            catch (Exception ex) { error = Util.Describe(ex); Trace = Util.TraceLines(ex); }
            return rows;
        }

        // the last RunOnce's exception, whole, for the log (GitHub #169)
        public static volatile string[] Trace;

        static string Str(Dictionary<string, object> d, string k)
        {
            object v;
            if (!d.TryGetValue(k, out v) || v == null) return "";
            object[] arr = v as object[];
            if (arr != null)
            {
                List<string> parts = new List<string>();
                foreach (object p in arr) parts.Add(Convert.ToString(p));
                return string.Join(" ", parts);
            }
            return Convert.ToString(v);
        }
    }

    // ------------------------------------------------------------------ running work

    // Work running in the background; its output lines are queued for the UI timer.
    interface IJob
    {
        ConcurrentQueue<string> Lines { get; }
        bool Exited { get; }
        int ExitCode { get; }
        void Kill();
    }

    // A hidden program, read on background threads (the window never waits). A segment ended by a
    // lone \r (a progress meter) is dropped: the scripts print whole lines.
    sealed class Job : IJob
    {
        readonly ConcurrentQueue<string> lines = new ConcurrentQueue<string>();
        volatile bool exited;
        int exitCode = -1;
        Process proc;

        public ConcurrentQueue<string> Lines { get { return lines; } }
        public bool Exited { get { return exited; } }
        public int ExitCode { get { return exitCode; } }

        public void Start(string file, string args, string dir, IDictionary<string, string> env)
        {
            ProcessStartInfo si = new ProcessStartInfo(file, args);
            si.UseShellExecute = false; si.CreateNoWindow = true;
            si.RedirectStandardOutput = true; si.RedirectStandardError = true; si.RedirectStandardInput = true;
            si.StandardOutputEncoding = Encoding.UTF8; si.StandardErrorEncoding = Encoding.UTF8;
            if (dir != null && Directory.Exists(dir)) si.WorkingDirectory = dir;
            if (env != null) foreach (KeyValuePair<string, string> kv in env) si.EnvironmentVariables[kv.Key] = kv.Value;
            proc = Process.Start(si);
            try { proc.StandardInput.Close(); } catch (Exception) { }   // nothing may wait for typed input
            Thread a = Pump(proc.StandardOutput), b = Pump(proc.StandardError);
            Thread w = new Thread(delegate()
            {
                a.Join(); b.Join();
                try { proc.WaitForExit(); exitCode = proc.ExitCode; } catch (Exception) { exitCode = -1; }
                exited = true;
            });
            w.IsBackground = true;
            w.Start();
        }

        Thread Pump(StreamReader r)
        {
            Thread t = new Thread(delegate()
            {
                char[] buf = new char[8192];
                StringBuilder sb = new StringBuilder();
                bool cr = false;
                try
                {
                    int n;
                    while ((n = r.Read(buf, 0, buf.Length)) > 0)
                    {
                        for (int i = 0; i < n; i++)
                        {
                            char c = buf[i];
                            if (cr)
                            {
                                cr = false;
                                if (c == '\n') { lines.Enqueue(sb.ToString()); sb.Length = 0; continue; }
                                sb.Length = 0;                       // "\r" alone: a meter redrawing itself
                            }
                            if (c == '\r') cr = true;
                            else if (c == '\n') { lines.Enqueue(sb.ToString()); sb.Length = 0; }
                            else sb.Append(c);
                        }
                    }
                }
                catch (Exception) { }
                if (sb.Length > 0) lines.Enqueue(sb.ToString());
            });
            t.IsBackground = true;
            t.Start();
            return t;
        }

        public void Kill()
        {
            try { if (proc != null && !proc.HasExited) Util.KillTree(proc.Id); } catch (Exception) { }
        }
    }

    // The port as one ZIP file from GitHub, no git: the port at the newest commit of main, with the
    // engine (engine\) and the port base (base\) in it (since v0.5.0; before, they were two more
    // downloads at the commits main pinned). It is unpacked next to its place and moved in when
    // complete, so a stopped download never leaves a half folder that looks whole. Lines:
    // "== [n/2] ...", "progress: <n>% ...", "error: <why>".
    sealed class PortDownload : IJob
    {
        const string Repo = "SamiEnazi/infamous2-port";
        readonly ConcurrentQueue<string> lines = new ConcurrentQueue<string>();
        volatile bool exited, cancel;
        int exitCode = -1;
        readonly string target;
        readonly bool update;           // the port is there already: the newest code over it, in place
        long doneBytes;
        const long TotalGuess = 40L << 20;      // the ZIP file (GitHub sends no size; v0.5.0's is about 40 MB)

        public PortDownload(string target, bool update) { this.target = target; this.update = update; }

        public ConcurrentQueue<string> Lines { get { return lines; } }
        public bool Exited { get { return exited; } }
        public int ExitCode { get { return exitCode; } }
        public void Kill() { cancel = true; }

        public void Start()
        {
            Thread t = new Thread(Run);
            t.IsBackground = true;
            t.Start();
        }

        void Say(string s) { lines.Enqueue(s); }

        void Run()
        {
            try
            {
                if (update) Util.TestThrow("update");
                Say("== [1/2] asking GitHub for the newest version");
                string commit = Sha(Api("repos/" + Repo + "/commits/main"));
                Say("  port " + commit + " (with its engine and port base)");
                string have = update ? Util.ReadPortVersion(target) : null;
                bool pinned = update && Util.HadPins(target);   // (before port-version.txt is written again)
                if (have == commit && Util.PortComplete(target))
                {
                    if (pinned) DropOldLayout(true);
                    Say("  already the newest version: nothing to download");
                    Say("progress: 100% up to date");
                }
                else
                {
                    string temp = Path.Combine(Path.GetTempPath(), "inFAMOUS2-setup-download");
                    Directory.CreateDirectory(temp);
                    Part(2, "the port", Repo, commit, target, temp);
                    File.WriteAllText(Path.Combine(target, "port-version.txt"),
                        "Downloaded by Setup.exe " + DateTime.Now.ToString("yyyy-MM-dd HH:mm") + "\r\n" + Repo + " " + commit + "\r\n");
                    DropOldLayout(pinned);
                    try { Util.DeleteTree(temp); } catch (Exception) { }
                    Say("progress: 100% downloaded");
                }
                exitCode = 0;
            }
            catch (Exception ex)
            {
                // (GitHub #169) the whole exception in the log first ("Copy log"), then its short form as the reason
                if (!cancel) foreach (string l in Util.TraceLines(ex)) Say(l);
                Say("error: " + (cancel ? "stopped" : Util.Describe(ex)));
                exitCode = 1;
            }
            exited = true;
        }

        // One part: the ZIP of repo at sha, unpacked into dest. Skipped when dest already has it.
        void Part(int step, string what, string repo, string sha, string dest, string temp)
        {
            Say("== [" + step + "/2] downloading " + what);
            string mark = Path.Combine(dest, ".zip-source");
            if (File.Exists(mark) && File.ReadAllText(mark).Trim() == repo + " " + sha) { Say("  " + what + ": already there"); return; }
            string zip = Path.Combine(temp, repo.Replace('/', '-') + ".zip");
            Download(Site("PORT_SETUP_CODELOAD", "https://codeload.github.com") + "/" + repo + "/zip/" + sha, zip, what);
            Say("progress: " + Pct() + "% unpacking " + what);
            string tmp = dest.TrimEnd('\\') + ".unzip";
            Util.DeleteTree(tmp);
            string tmpFull = Path.GetFullPath(tmp).TrimEnd('\\') + "\\";
            using (ZipArchive za = ZipFile.OpenRead(zip))
            {
                foreach (ZipArchiveEntry e in za.Entries)
                {
                    if (cancel) throw new OperationCanceledException();
                    string name = e.FullName.Replace('/', '\\');
                    int cut = name.IndexOf('\\');
                    if (cut < 0) continue;
                    name = name.Substring(cut + 1);                 // without the archive's top folder
                    if (name.Length == 0) continue;
                    string outPath = Path.GetFullPath(Path.Combine(tmp, name));
                    if (!outPath.StartsWith(tmpFull, StringComparison.OrdinalIgnoreCase)) throw new IOException("a bad path in the ZIP file: " + e.FullName);
                    if (name.EndsWith("\\")) { Directory.CreateDirectory(outPath); continue; }
                    Directory.CreateDirectory(Path.GetDirectoryName(outPath));
                    e.ExtractToFile(outPath, true);
                }
            }
            File.WriteAllText(Path.Combine(tmp, ".zip-source"), repo + " " + sha);
            if (Directory.Exists(dest) && !Util.EmptyDir(dest))
            {
                if (!update) throw new IOException(dest + " is not empty");
                if (Util.SamePath(dest, target))
                {
                    // the engine and the port base: pure source, swapped whole; then the port's own files over the old ones
                    foreach (string s in Util.SwapTop)
                    {
                        string fresh = Path.Combine(tmp, s), have = Path.Combine(dest, s);
                        if (!Directory.Exists(fresh)) continue;
                        if (Directory.Exists(have) && !Util.EmptyDir(have)) Swap(fresh, have);
                        else
                        {
                            if (Directory.Exists(have)) Directory.Delete(have);
                            Util.MoveDir(fresh, have);
                        }
                        Say("  " + s + "\\: replaced whole");
                    }
                    MergeInto(tmp, dest);
                }
                else Swap(tmp, dest);
                File.Delete(zip);
                Say("  " + what + ": " + repo + " " + sha.Substring(0, 7));
                return;
            }
            if (Directory.Exists(dest)) Directory.Delete(dest);             // empty
            Directory.CreateDirectory(Path.GetDirectoryName(dest.TrimEnd('\\')));
            Util.MoveDir(tmp, dest);
            File.Delete(zip);
            Say("  " + what + ": " + repo + " " + sha.Substring(0, 7));
        }

        // The new port files over the old install, in place: each overwritten or added, nothing deleted,
        // never into the player's own folders (game\, work\, ...) and never through a link. The ".zip-source"
        // mark goes last, so a stopped update is done again next time.
        void MergeInto(string tmp, string dest)
        {
            string top = Path.GetFullPath(tmp).TrimEnd('\\');
            Dictionary<string, bool> seen = new Dictionary<string, bool>(StringComparer.OrdinalIgnoreCase);
            int n = 0, skipped = 0, same = 0;
            DateTime now = DateTime.UtcNow;
            foreach (string f in Directory.GetFiles(top, "*", SearchOption.AllDirectories))
            {
                if (cancel) throw new OperationCanceledException();
                string rel = f.Substring(top.Length + 1);
                if (Util.Protected(rel)) { skipped++; continue; }
                string dst = Path.Combine(dest, rel);
                string dir = Path.GetDirectoryName(dst);
                if (!Util.NoLinkBetween(dest, dir, seen)) { skipped++; Say("  kept as is (a link on the way): " + rel); continue; }
                Directory.CreateDirectory(dir);
                if (File.Exists(dst))
                {
                    FileAttributes a = File.GetAttributes(dst);
                    if ((a & FileAttributes.ReparsePoint) != 0) { skipped++; continue; }
                    if (Util.SameFile(f, dst)) { same++; continue; }   // unchanged: keeps its time
                    if ((a & FileAttributes.ReadOnly) != 0) File.SetAttributes(dst, a & ~FileAttributes.ReadOnly);
                }
                File.Copy(f, dst, true);
                // newer than anything built from the old file (the ZIP's time is the commit's, maybe older)
                File.SetLastWriteTimeUtc(dst, now);
                n++;
            }
            File.Copy(Path.Combine(top, ".zip-source"), Path.Combine(dest, ".zip-source"), true);
            Util.DeleteTree(top);
            Say("  " + n + " files updated in place, " + same + " unchanged, nothing deleted" + (skipped > 1 ? " (" + (skipped - 1) + " left alone)" : ""));
        }

        // Pure source, replaced whole: set aside first (nothing is lost if a move fails), then deleted;
        // never when a link (a junction or a symlink) is anywhere inside it.
        void Swap(string tmp, string dest)
        {
            string link = Util.FindLink(dest);
            if (link != null) throw new IOException("Setup will not replace " + dest + ": it contains a link (" + link + ")");
            Retime(tmp, dest);
            string old = dest.TrimEnd('\\') + ".old";
            Util.DeleteTree(old);
            Util.MoveDir(dest, old);
            Util.MoveDir(tmp, dest);
            try { Util.DeleteTree(old); } catch (Exception ex) { Say("  could not delete " + old + ": " + ex.Message); }
        }

        // toolkit\ and community\erikomis-infamous2-recomp\: the engine and the port base of an install from before
        // v0.5.0, or what a Setup.exe of v0.4.2 or older still downloads (the public repository keeps their two
        // pins for it). The port builds from engine\ and base\, so they are only left-overs: deleted when a
        // Setup download made them (their .zip-source mark) or the install's port-version.txt pinned them
        // (pinned: an older Setup.exe or a release zip), never with a link inside; else kept. Empty ones (the
        // placeholders a ZIP of the repository has for the pins) go too.
        void DropOldLayout(bool pinned)
        {
            string[] old = { "toolkit", "community\\erikomis-infamous2-recomp" };
            foreach (string o in old)
            {
                string d = Path.Combine(target, o);
                if (!Directory.Exists(d)) continue;
                try
                {
                    if (Util.EmptyDir(d)) { Directory.Delete(d); continue; }
                    if (!pinned && !File.Exists(Path.Combine(d, ".zip-source"))) { Say("  " + o + "\\ kept (not made by Setup): the port no longer uses it"); continue; }
                    Util.DeleteTree(d);
                    Say("  " + o + "\\ (before v0.5.0; the port now builds from engine\\ and base\\): deleted");
                }
                catch (Exception ex) { Say("  could not delete " + d + " (" + ex.Message + "): the port no longer uses it"); }
            }
            string cm = Path.Combine(target, "community");
            try { if (Directory.Exists(cm) && Util.EmptyDir(cm)) Directory.Delete(cm); } catch (Exception) { }
        }

        // Before a new tree replaces the old one: an unchanged file gets its old time back, a changed or new one
        // gets now (a ZIP's times are the commit's, maybe older than a build made from the old file). The build
        // files Setup keeps (tools\setup_cleanup.ps1 -KeepBuildCache) then recompile only what changed.
        void Retime(string fresh, string old)
        {
            string top = Path.GetFullPath(fresh).TrimEnd('\\');
            DateTime now = DateTime.UtcNow;
            int same = 0, changed = 0;
            foreach (string f in Directory.GetFiles(top, "*", SearchOption.AllDirectories))
            {
                if (cancel) throw new OperationCanceledException();
                string o = Path.Combine(old, f.Substring(top.Length + 1));
                try
                {
                    if (Util.SameFile(f, o)) { File.SetLastWriteTimeUtc(f, File.GetLastWriteTimeUtc(o)); same++; }
                    else { File.SetLastWriteTimeUtc(f, now); changed++; }
                }
                catch (Exception) { }
            }
            Say("  " + changed + " files new or changed, " + same + " unchanged");
        }

        int Pct() { return (int)Math.Min(99, 100 * doneBytes / TotalGuess); }

        // GitHub, or a stand-in for tests (PORT_SETUP_API, PORT_SETUP_CODELOAD: e.g. http://127.0.0.1:8765)
        static string Site(string env, string github)
        {
            string v = Environment.GetEnvironmentVariable(env);
            return string.IsNullOrEmpty(v) ? github : v.TrimEnd('/');
        }

        // direct: without the system's proxy (the second try after .NET itself failed, not the network: GitHub #169)
        HttpWebRequest Request(string url, bool direct)
        {
            HttpWebRequest r = (HttpWebRequest)WebRequest.Create(url);
            if (direct) r.Proxy = null;
            r.UserAgent = "inFAMOUS2-port-setup";
            r.Timeout = 60000; r.ReadWriteTimeout = 120000;
            return r;
        }

        // GitHub's API (no sign-in: 60 questions an hour per network, Setup asks 1)
        string Api(string path)
        {
            bool direct = false;
            for (int attempt = 1; ; attempt++)
            {
                try
                {
                    Util.TestThrow("api");
                    HttpWebRequest r = Request(Site("PORT_SETUP_API", "https://api.github.com") + "/" + path, direct);
                    r.Accept = "application/vnd.github+json";
                    using (WebResponse resp = r.GetResponse())
                    using (Stream rs = resp.GetResponseStream())
                    {
                        if (rs == null) throw new IOException("GitHub sent an empty answer");
                        using (StreamReader sr = new StreamReader(rs, Encoding.UTF8)) return sr.ReadToEnd();
                    }
                }
                catch (WebException ex)
                {
                    HttpWebResponse hr = ex.Response as HttpWebResponse;
                    if (hr != null && (int)hr.StatusCode == 403)
                        throw new IOException("GitHub is limiting questions from this network right now. Wait a few minutes, then press Try again.");
                    if (attempt == 2 || cancel) throw new IOException("could not reach GitHub (" + ex.Message + "). Check the internet connection.");
                    Say("  GitHub: " + ex.Message + " -- trying once more");
                    Thread.Sleep(3000);
                }
                catch (IOException) { throw; }
                catch (Exception ex)
                {
                    // not the network's answer but .NET failing on the way (a broken proxy setting, a program that
                    // filters connections): said with its type and stack, then tried once more without the proxy
                    foreach (string l in Util.TraceLines(ex)) Say(l);
                    if (attempt == 2 || cancel) throw new IOException("could not reach GitHub (" + Util.Describe(ex) + ") Check the internet connection, and any VPN, proxy or web filter.", ex);
                    Say("  GitHub: " + Util.Describe(ex) + " -- trying once more, without the proxy");
                    direct = true;
                    Thread.Sleep(3000);
                }
            }
        }

        static string Sha(string json)
        {
            Dictionary<string, object> d = new JavaScriptSerializer().DeserializeObject(json) as Dictionary<string, object>;
            object v;
            if (d == null || !d.TryGetValue("sha", out v) || !(v is string) || ((string)v).Length < 7) throw new IOException("GitHub's answer has no commit");
            return (string)v;
        }

        void Download(string url, string path, string what)
        {
            long start = doneBytes;
            bool direct = false;
            for (int attempt = 1; ; attempt++)
            {
                try
                {
                    doneBytes = start;
                    HttpWebRequest r = Request(url, direct);
                    using (WebResponse resp = r.GetResponse())
                    using (Stream s = resp.GetResponseStream())
                    using (FileStream f = File.Create(path))
                    {
                        byte[] buf = new byte[1 << 16];
                        int n;
                        long got = 0;
                        DateTime last = DateTime.MinValue;
                        while ((n = s.Read(buf, 0, buf.Length)) > 0)
                        {
                            if (cancel) throw new OperationCanceledException();
                            f.Write(buf, 0, n);
                            got += n; doneBytes += n;
                            if ((DateTime.Now - last).TotalMilliseconds > 400)
                            {
                                last = DateTime.Now;
                                Say(string.Format("progress: {0}% downloading {1} ({2:0.0} MB)", Pct(), what, got / 1048576.0));
                            }
                        }
                    }
                    return;
                }
                catch (OperationCanceledException) { throw; }
                catch (Exception ex)
                {
                    bool bug = !(ex is IOException || ex is WebException || ex is UnauthorizedAccessException);
                    if (bug) { foreach (string l in Util.TraceLines(ex)) Say(l); direct = true; }   // as in Api
                    if (attempt == 2 || cancel) throw new IOException("downloading " + what + " failed (" + Util.Describe(ex) + "). Check the internet connection.", ex);
                    Say("  " + what + ": " + Util.Describe(ex) + " -- trying once more" + (bug ? ", without the proxy" : ""));
                    Thread.Sleep(3000);
                }
            }
        }
    }

    // Before Setup builds over an existing install: the player's saves, input.toml, config.local.json, settings.ini
    // and the game as it is now (the engine + SDL3.dll, or an older one's SDL2.dll + the game module), copied to saves-backup\setup-<time> in the
    // port's own folder (v0.6.0: nothing outside it). The newest 3 of these are kept. Afterwards, built or not, the
    // saves are copied back, and the old game too if the new one was not built.
    sealed class SaveBackup
    {
        public readonly string Dir;
        public readonly int Files;
        readonly string repo;
        readonly DateTime takenUtc;
        static readonly string[] GameFiles = { "Infamous2Recomp.exe", "SDL3.dll", "SDL2.dll", "Infamous2Game.dll", "Infamous2Game_v2.dll", "nvngx_dlss.dll" };   // _v2: a processor without AVX2

        static string SaveDir(string repo) { return Path.Combine(repo, "game\\gamedata\\dev_hdd0\\home\\00000001\\savedata"); }
        static string BuildDir(string repo) { return Path.Combine(repo, "work\\port\\build"); }

        public static string Root(string repo)
        {
            return Path.Combine(repo, "saves-backup");
        }

        public SaveBackup(string repo)
        {
            this.repo = repo;
            takenUtc = DateTime.UtcNow;
            string root = Root(repo), name = "setup-" + DateTime.Now.ToString("yyyyMMdd-HHmmss");
            Dir = Path.Combine(root, name);
            for (int i = 2; Directory.Exists(Dir); i++) Dir = Path.Combine(root, name + "-" + i);
            Directory.CreateDirectory(Dir);
            Files = Util.CopyTree(SaveDir(repo), Path.Combine(Dir, "savedata"));
            foreach (string f in new string[] { "input.toml", "config.local.json", "settings.ini", "mods.ini", "spots.ini" })
            {
                string p = Path.Combine(repo, f);
                if (File.Exists(p)) { File.Copy(p, Path.Combine(Dir, f), true); Files++; }
            }
            foreach (string f in GameFiles)
            {
                string p = Path.Combine(BuildDir(repo), f);
                if (!File.Exists(p)) continue;
                Directory.CreateDirectory(Path.Combine(Dir, "game"));
                File.Copy(p, Path.Combine(Dir, "game\\" + f), true);
            }
            // the newest 3 of Setup's backups stay (play.ps1's own, saves-backup\<time>, are its business)
            List<string> all = new List<string>(Directory.GetDirectories(root, "setup-*"));
            all.Sort(StringComparer.OrdinalIgnoreCase);
            for (int i = 0; i < all.Count - 3; i++) { try { Util.DeleteTree(all[i]); } catch (Exception) { } }
        }

        // The new game was not built: the old one goes back (when it changed or went missing).
        public string RestoreGame()
        {
            int n = 0;
            foreach (string f in GameFiles)
            {
                string b = Path.Combine(Dir, "game\\" + f), live = Path.Combine(BuildDir(repo), f);
                if (!File.Exists(b)) continue;
                FileInfo bi = new FileInfo(b), li = new FileInfo(live);
                if (li.Exists && li.Length == bi.Length && li.LastWriteTimeUtc == bi.LastWriteTimeUtc) continue;
                Directory.CreateDirectory(BuildDir(repo));
                File.Copy(b, live, true);
                n++;
            }
            return n > 0 ? "the previous game is back (" + n + " file(s) from " + Path.Combine(Dir, "game") + ")" : "the previous game was not touched";
        }

        // The new game is built: the backup's copy of the old one is not needed.
        public void DropGame()
        {
            try { Util.DeleteTree(Path.Combine(Dir, "game")); } catch (Exception) { }
        }

        // The saves back over game\...\savedata: missing ones added, older ones overwritten with the backup.
        // A save written after the backup (the game played meanwhile) is newer and stays.
        public string Reapply()
        {
            string src = Path.Combine(Dir, "savedata"), dst = SaveDir(repo);
            int added = 0, back = 0, newer = 0;
            if (Directory.Exists(src))
            {
                foreach (string f in Directory.GetFiles(src, "*", SearchOption.AllDirectories))
                {
                    string rel = f.Substring(src.Length + 1), to = Path.Combine(dst, rel);
                    FileInfo ti = new FileInfo(to);
                    if (ti.Exists && ti.LastWriteTimeUtc > takenUtc) { newer++; continue; }
                    Directory.CreateDirectory(Path.GetDirectoryName(to));
                    if (ti.Exists && (ti.Attributes & FileAttributes.ReadOnly) != 0) File.SetAttributes(to, ti.Attributes & ~FileAttributes.ReadOnly);
                    File.Copy(f, to, true);
                    if (ti.Exists) back++; else added++;
                }
            }
            foreach (string f in new string[] { "input.toml", "config.local.json", "settings.ini", "mods.ini", "spots.ini" })
            {
                string b = Path.Combine(Dir, f), live = Path.Combine(repo, f);
                if (File.Exists(b) && !File.Exists(live)) { File.Copy(b, live); added++; }
            }
            return "saves reapplied from " + Dir + ": " + added + " added, " + back + " overwritten" + (newer > 0 ? ", " + newer + " newer kept" : "");
        }
    }

    // ------------------------------------------------------------------ RecompLauncher: no window

    // recomplauncher.json starts Setup.exe in two ways. Only these switches come here; the window is untouched.
    //   Setup.exe --prepare --disc <game folder> (or --game) [--rpcs3 <folder>] [--dry-run]
    //     Easy Setup's "prepare" step: Install's checks and tools\setup_build.ps1 -AcceptMsvcLicense -Cleanup
    //     (the setup screen's label says that it accepts Microsoft's license), plus -NoShortcut (the launcher
    //     is the shortcut), without "Optimise for this PC" (its training run opens the game's window, and each
    //     launcher install is a new folder, so there is no earlier training to reuse): --pgo adds -Pgo
    //     (12 steps; the same exit codes and progress lines, "Training the build on your PC" while it plays).
    //     RPCS3 is optional, found the way Install finds it (--no-rpcs3: not used). No window: "progress <0..1> <text>" lines on stdout, the
    //     whole log in play\setup.log. --dry-run stops before the build (nothing is written but the log).
    //     The launcher's forms --game=<path> / --rap=<file> / --disc-key=<file> work too; no --game = the folder's own
    //     game\disc (keeps_copy); built already from this version, copy and options = "progress 1 Already built"; a wrong
    //     pick = "wrong-input <id> <reason>" before the stop (README.md).
    //   Setup.exe --play [play.ps1's options]
    //     Play: tools\play.ps1 without a console window (-Fullscreen added in Big Picture mode). Its lines go
    //     to play\launcher.log with the end of the session's stderr.log; ends with the game's own exit code.
    // Both put themselves and everything they start in a job that ends with them: when the launcher stops
    // Setup.exe, the build or the game stops too. recomplauncher.json's "exit_codes" explains each code.
    static class Headless
    {
        public const int Busy = 69, NoPort = 70, NotGameFolder = 71, NotThisGame = 72, NoRpcs3 = 73, NoFirmware = 74,
                         NoUpdate = 75, Rpcs3Open = 76, PcCannot = 77, BadDrive = 78, BuildFailed = 79,
                         NotBuilt = 80, PlayFailed = 82, ScriptsBlocked = 83, NeedsDiscKey = 84, NeedsLicense = 85;

        static StreamWriter stdout, stderr, log;
        static double lastFrac;

        public static int Run(Opts opt, string exeDir)
        {
            try
            {
                StayWithMe();
                return opt.Update ? Update(opt, exeDir) : opt.Prepare ? Prepare(opt, exeDir) : Play(opt, exeDir);
            }
            catch (Exception ex)
            {
                Write(ref stderr, true, "Setup.exe: " + Util.Describe(ex));
                Log("== stopped: " + ex);
                return opt.Prepare || opt.Update ? BuildFailed : PlayFailed;
            }
            finally
            {
                Native.KeepAwake(false);
                if (log != null) { try { log.Dispose(); } catch (Exception) { } log = null; }
            }
        }

        // stdout / stderr: the pipes the launcher reads (Stream.Null when nobody does)
        static void Write(ref StreamWriter w, bool err, string line)
        {
            try
            {
                if (w == null)
                {
                    w = new StreamWriter(err ? Console.OpenStandardError() : Console.OpenStandardOutput(), new UTF8Encoding(false));
                    w.AutoFlush = true;
                }
                w.WriteLine(line);
            }
            catch (Exception) { }
        }

        static void Say(string line) { Write(ref stdout, false, line); }

        static void Progress(double f, string text)
        {
            lastFrac = Math.Max(0, Math.Min(1, f));
            Say("progress " + lastFrac.ToString("0.000", System.Globalization.CultureInfo.InvariantCulture) + " " + text);
        }

        static void OpenLog(string path)
        {
            try
            {
                Directory.CreateDirectory(Path.GetDirectoryName(path));
                log = new StreamWriter(new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.ReadWrite), new UTF8Encoding(false));
                log.AutoFlush = true;
            }
            catch (Exception) { log = null; }
        }

        static void Log(string line)
        {
            if (log != null) { try { log.WriteLine(line); } catch (Exception) { } }
        }

        // The reason in the log, as the step's last line and on stderr; the code for the launcher.
        static int Stop(int code, string reason)
        {
            Log("== stopped (exit code " + code + "): " + reason);
            Progress(lastFrac, "Stopped: " + reason);
            Write(ref stderr, true, reason);
            return code;
        }

        // ---------------------------------------------------------- --prepare

        static int Prepare(Opts opt, string dir)
        {
            if (log == null) OpenLog(Path.Combine(dir, "play\\setup.log"));   // (--update --no-window: its own log goes on)
            Log(string.Format("Setup.exe --prepare{0} {1:yyyy-MM-dd HH:mm}, Windows {2}", opt.DryRun ? " --dry-run" : "", DateTime.Now, Environment.OSVersion.Version));
            // RecompLauncher installs each release as a new zip: no build files are kept for updates (setup_build.ps1)
            if (!opt.Update) Environment.SetEnvironmentVariable("PORT_BUILD_CACHE", "0");
            Progress(0, "Checking your PC and your game");
            bool first;
            using (Mutex m = new Mutex(true, "inFAMOUS2-port-setup-" + Util.Hash(dir.ToLowerInvariant()), out first))
            {
                if (!first) return Stop(Busy, "Setup is already running in " + dir);
                if (!Util.PortComplete(dir)) return Stop(NoPort, "the port's files are not next to Setup.exe in " + dir);
                // No copy given: the one this folder keeps (game\disc: the build copies the game in), as --update does.
                // RecompLauncher runs the step that way (keeps_copy) when the player's own copy is gone.
                string own = Path.Combine(dir, "game\\disc");
                bool fromOwn = string.IsNullOrEmpty(opt.Disc) && Util.IsDisc(own);
                if (fromOwn) { opt.Disc = own; Log("no --game: the game this folder keeps (" + own + ")"); }
                // the one pick: a game folder, a disc image (.iso) or a PSN package (.pkg)
                string disc = !string.IsNullOrEmpty(opt.Disc) && File.Exists(opt.Disc) ? Path.GetFullPath(opt.Disc) : Util.NormalizeDisc(opt.Disc);
                if (!Util.IsSource(disc)) return Wrong("game", NotGameFolder, "no game in " + (opt.Disc ?? "(no --game given)") + ": " + Util.NotGameWhy(disc) + " (or give an .iso or a .pkg file)");
                // Built already, from this version of the port, this copy and these options: nothing to do. A launcher runs
                // this step again after every update of the port and whenever an option changes (RecompLauncher's rule).
                string with = BuiltWith(fromOwn ? null : disc, opt.Pgo);
                if (!opt.DryRun && AlreadyBuilt(dir, with))
                {
                    Log("== already built from this version, this copy and these options (" + BuiltStamp(dir) + "): nothing to do");
                    Say("progress 1 Already built");
                    return 0;
                }
                // RPCS3 is optional: its update and firmware files are copied when it has them, else Sony's servers. A PSN
                // copy inside an RPCS3 folder: that RPCS3 holds its license (GitHub #40)
                string rpcs3 = opt.NoRpcs3 ? null : string.IsNullOrEmpty(opt.Rpcs3) ? (Util.Rpcs3OfGame(disc) ?? Util.FindRpcs3(dir, dir)) : opt.Rpcs3;
                if (rpcs3 != null && !File.Exists(Path.Combine(rpcs3, "rpcs3.exe"))) rpcs3 = null;
                Log("RPCS3: " + (rpcs3 ?? "not used (the game's update and the firmware files come from Sony's servers)"));
                Log("game: " + disc);
                string err;
                int before = Checker.Unblocked;
                List<Row> rows = Checker.Run(dir, disc, rpcs3, opt.DiscKey, opt.Rap, out err);
                if (Checker.Unblocked > before) Log("unblocked " + (Checker.Unblocked - before) + " files Windows had marked as downloaded");
                if (err != null) return Stop(Checker.Blocked ? ScriptsBlocked : BuildFailed, "the checks could not run: " + err);
                foreach (Row r in rows) Log(string.Format("  {0,-5} {1}: {2}", r.Ok == true ? "ok" : r.Ok == false ? "MISS" : "note", r.Name, r.Detail));
                foreach (Row r in rows)
                {
                    if (r.Ok != false) continue;
                    if (r.Name == "Disc key")
                        return Wrong("disckey", NeedsDiscKey, r.Detail + (ByLauncher() ? ". Choose the disc's .dkey or .ird file in the disc key row, then set up again"
                                                                                       : ": give it with --disc-key <file>"));
                    if (r.Name == "License (.rap)")
                        return Wrong("rap", NeedsLicense, r.Detail + (ByLauncher() ? ". Choose your .rap license file in the license row, then set up again"
                                                                                  : ": give it with --rap <file>"));
                    int code = CheckCode(r.Name);
                    if (code == NotGameFolder || code == NotThisGame) return Wrong("game", code, r.Name + ": " + r.Detail);
                    return Stop(code, r.Name + ": " + r.Detail);
                }
                string cmd = Util.PowerShellFile(Path.Combine(dir, "tools\\setup_build.ps1"), false) +
                             " -Source " + Util.Arg(disc) + (rpcs3 != null ? " -Rpcs3 " + Util.Arg(rpcs3) : "") +
                             (string.IsNullOrEmpty(opt.DiscKey) ? "" : " -DiscKey " + Util.Arg(opt.DiscKey)) +
                             (string.IsNullOrEmpty(opt.Rap) ? "" : " -Rap " + Util.Arg(opt.Rap)) +
                             " -NoShortcut -NoAsk -Cleanup" + (opt.Pgo ? " -Pgo" : "");
                Log("optimise for this PC: " + (opt.Pgo ? "yes (--pgo)" : "no"));
                if (opt.DryRun)
                {
                    Log("dry run, nothing built. The build would be: powershell " + cmd);
                    Progress(1, "Dry run: the checks passed, nothing was built");
                    return 0;
                }
                return Build(dir, cmd, with);
            }
        }

        // Started by RecompLauncher (it sets RECOMPLAUNCHER=1 for the game and its setup step)
        public static bool ByLauncher() { return Environment.GetEnvironmentVariable("RECOMPLAUNCHER") == "1"; }

        // A file the player picked is wrong: "wrong-input <id> <reason>" sends RecompLauncher's Easy Setup back to that
        // row (the ids are recomplauncher.json's inputs: game, rap, disckey). Other launchers show it as a plain line.
        static int Wrong(string id, int code, string reason)
        {
            Say("wrong-input " + id + " " + reason);
            return Stop(code, reason);
        }

        // what a build was made from (work\launcher-built-with.txt): the copy (null = the one this folder keeps, which
        // matches any) and "Optimise for this PC"
        static string BuiltWith(string source, bool pgo)
        {
            return "source=" + (source == null ? "" : Path.GetFullPath(source).TrimEnd('\\').ToLowerInvariant()) + "\npgo=" + (pgo ? "1" : "0");
        }

        static string BuiltWithFile(string dir) { return Path.Combine(dir, "work\\launcher-built-with.txt"); }

        // The game is built, from the port version now in the folder (port-version.txt = work\launcher-built.txt), from
        // this copy (or the one the folder keeps) and with the same options. Both stamps are written only after a build
        // that worked, and removed before one starts (Build), so a build cut short never counts.
        static bool AlreadyBuilt(string dir, string with)
        {
            try
            {
                string pv = Path.Combine(dir, "port-version.txt"), st = BuiltStamp(dir), wf = BuiltWithFile(dir);
                if (!File.Exists(Util.BuiltExe(dir)) || !File.Exists(pv) || !File.Exists(st) || !File.Exists(wf)) return false;
                if (VersionLines(pv) != VersionLines(st)) return false;
                string[] had = File.ReadAllText(wf).Replace("\r", "").Trim().Split('\n'), now = with.Split('\n');
                if (had.Length != 2 || had[1] != now[1]) return false;               // pgo
                return now[0] == "source=" || had[0] == now[0];                      // the folder's own copy, or the same one
            }
            catch (Exception) { return false; }
        }

        // A MISS row of the checks (tools\setup_common.ps1 Get-SetupChecks) -> its exit code.
        static int CheckCode(string n)
        {
            if (n == "64-bit Windows" || n == "Processor" || n == "Vulkan graphics driver") return PcCannot;
            if (n == "Game disc folder" || n == "Game (digital)" || n == "Game folder" || n == "Game disc image" || n == "Game package (PSN)" || n == "Game files") return NotGameFolder;
            if (n.StartsWith("Game disc", StringComparison.Ordinal)) return NotThisGame;
            if (n == "Port folder's drive" || n == "Game folder's drive") return BadDrive;
            if (n.StartsWith("RPCS3", StringComparison.Ordinal)) return NoRpcs3;
            if (n == "PS3 firmware in RPCS3") return NoFirmware;
            if (n.StartsWith("Game update", StringComparison.Ordinal) || n.StartsWith("Digital game", StringComparison.Ordinal) || n == "License in RPCS3") return NoUpdate;
            if (n == "Disc key") return NeedsDiscKey;
            if (n == "License (.rap)") return NeedsLicense;
            return BuildFailed;
        }

        static int Build(string dir, string cmd, string with)
        {
            // the stamps go first: a build cut short (the launcher ends this step's whole process tree) never looks finished
            foreach (string f in new string[] { BuiltStamp(dir), BuiltWithFile(dir) })
                try { if (File.Exists(f)) File.Delete(f); } catch (Exception) { }
            // over an existing game: the saves and the game as it is backed up first, as Install does
            SaveBackup backup = null;
            if (File.Exists(Util.BuiltExe(dir)))
            {
                try { backup = new SaveBackup(dir); Log("saves backed up to " + backup.Dir + " (" + backup.Files + " files, and the game as it is)"); }
                catch (Exception ex) { Log("== " + ex); return Stop(BuildFailed, "Setup could not back up your saves (" + Util.Describe(ex) + "), so it changed nothing"); }
            }
            Util.RefreshPath();
            Native.KeepAwake(true);
            Log("> setup_build.ps1");
            Job j = new Job();
            j.Start(Util.PowerShellExe(), cmd, dir, null);
            BuildProgress p = new BuildProgress(dir);
            string lastKey = null;
            DateTime lastAt = DateTime.MinValue;
            double shown = 0;
            while (true)
            {
                string ln;
                while (j.Lines.TryDequeue(out ln)) { Log(ln); p.Line(ln); }
                p.TailCompileLog();
                string key = p.Key();
                if (key != lastKey || (DateTime.Now - lastAt).TotalMilliseconds >= 1000)
                {
                    // never backwards: step 2 counts Python's own download, then all the other tools from 0%
                    shown = Math.Max(shown, p.Fraction());
                    Progress(shown, p.Text());
                    lastKey = key; lastAt = DateTime.Now;
                }
                if (j.Exited && j.Lines.IsEmpty) break;
                Thread.Sleep(250);
            }
            Log("[exit code " + j.ExitCode + "]");
            // (GitHub #40) the game program and its module there and not empty (antivirus may remove them)
            List<string> gone = Util.MissingGameFiles(dir);
            bool built = j.ExitCode == 0 && p.SawDone && gone.Count == 0;
            if ((j.ExitCode == 0 && p.SawDone) || (p.FailReason != null && p.FailReason.StartsWith("antivirus:", StringComparison.Ordinal)))
                if (gone.Count > 0) p.FailReason = Util.MissingGameHelp(dir, gone, false);
            if (backup != null)
            {
                try { if (built) backup.DropGame(); else Log(backup.RestoreGame()); }
                catch (Exception ex) { Log("could not put the previous game back from " + backup.Dir + ": " + ex.Message); }
                try { Log(backup.Reapply()); }
                catch (Exception ex) { Log("could not reapply the saves from " + backup.Dir + ": " + ex.Message); }
            }
            if (!built) return Stop(BuildFailed, "the build stopped: " + (p.FailReason ?? "exit code " + j.ExitCode));
            // which port version this game was built from (--play notes it when an update brought another)
            try
            {
                string pv = Path.Combine(dir, "port-version.txt"), st = BuiltStamp(dir);
                if (File.Exists(pv)) File.Copy(pv, st, true);
                else if (File.Exists(st)) File.Delete(st);
                File.WriteAllText(BuiltWithFile(dir), with + "\n");
            }
            catch (Exception) { }
            Log("== ready to play");
            Progress(1, "Ready to play");
            return 0;
        }

        static string BuiltStamp(string dir) { return Path.Combine(dir, "work\\launcher-built.txt"); }

        // setup_build.ps1's lines -> how far it is and one line for the player. The weights are the window's
        // (MainForm.StepWeight / StepWeightPgo, SubNames, SubWeight): 10 steps, or 12 with -Pgo (--pgo).
        sealed class BuildProgress
        {
            // (v0.6.0) step 2 = the port's tools (110 MB), step 3 = the game copied in + Sony's update and firmware (433 MB)
            static readonly double[] StepWeight = { 0, 1, 4, 25, 1, 0, 0, 1, 66, 1, 1 };
            static readonly double[] StepWeightPgo = { 0, 1, 3, 17, 1, 0, 0, 1, 30, 25, 20, 1, 1 };
            static readonly string[] StepText = { "", "Checking your PC and your game", "Downloading the port's tools",
                "Copying your game in; getting its update and the firmware files", "Unlocking your game", "Getting ready",
                "Getting ready", "Making the shortcut's icon from your copy",
                "Translating and compiling the game (about 10 minutes)", "Almost done", "Cleaning up" };
            static readonly string[] StepTextPgo = { "", "Checking your PC and your game", "Downloading the port's tools",
                "Copying your game in; getting its update and the firmware files", "Unlocking your game", "Getting ready",
                "Getting ready", "Making the shortcut's icon from your copy",
                "Translating the game and compiling a training build", "Training the build on your PC (the game plays by itself, sound off)",
                "Compiling the game, optimised for this PC", "Almost done", "Cleaning up" };
            static readonly string[] SubNames = { "inputs", "port", "firmware", "ppu", "spu", "jobs", "compile" };
            static readonly double[] SubWeight = { 1, 1, 8, 46, 1, 11, 32 };
            static readonly string[] SubText = { "reading your game", "the port's code", "the firmware modules",
                "translating the game's code", "the SPU programs", "the SPU jobs", "compiling" };
            const int CompileStep = 8, PgoSteps = 12, FinalCompileStep = 10;

            int step, steps = 10, sub = -1, ninjaDone, ninjaTotal;
            double frac;
            string scriptText = "", detail = "", compileLog;
            long compilePos = -1;
            readonly string repo;
            public string FailReason;
            public bool SawDone;

            public BuildProgress(string dir) { repo = dir; compileLog = Path.Combine(dir, "work\\logs\\compile.log"); }

            bool Pgo() { return steps == PgoSteps; }
            double[] Weights() { return Pgo() ? StepWeightPgo : StepWeight; }
            bool Known() { return steps + 1 == Weights().Length; }
            // a step whose "[compile]" line and ninja lines in the compile log move the bar
            bool Compiling(int st) { return st == CompileStep || (Pgo() && st == FinalCompileStep); }

            public void Line(string line)
            {
                string t = line.Trim();
                int k, n;
                if (t.StartsWith("== [", StringComparison.Ordinal))
                {
                    int slash = t.IndexOf('/'), close = t.IndexOf(']');
                    if (slash > 4 && int.TryParse(t.Substring(4, slash - 4), out n)) step = n;
                    if (slash > 0 && close > slash && int.TryParse(t.Substring(slash + 1, close - slash - 1), out n)) steps = n;
                    scriptText = close > 0 ? t.Substring(close + 1).Trim() : t;
                    int so = scriptText.LastIndexOf("   (", StringComparison.Ordinal);
                    if (so > 0) scriptText = scriptText.Substring(0, so).Trim();
                    frac = 0; sub = -1; ninjaTotal = 0; detail = "";
                }
                else if (t.StartsWith("== FAILED:", StringComparison.Ordinal)) FailReason = t.Substring(10).Trim();
                else if (t.StartsWith("== done", StringComparison.Ordinal)) SawDone = true;
                else if (t.StartsWith("progress:", StringComparison.Ordinal))
                {
                    int pct = Util.Percent(t);
                    if (pct >= 0) frac = pct / 100.0;
                    detail = t.Substring(9).Trim();
                }
                else if (t.StartsWith("compile log:", StringComparison.Ordinal))
                {
                    string rel = t.Substring(12).Trim();
                    if (rel.Length > 0) { compileLog = Path.Combine(repo, rel); compilePos = -1; }
                }
                else if (Compiling(step) && t.Length > 2 && t[0] == '[' && t[t.Length - 1] == ']' &&
                         Array.IndexOf(SubNames, t.Substring(1, t.Length - 2)) >= 0)
                {
                    sub = Array.IndexOf(SubNames, t.Substring(1, t.Length - 2));
                    if (sub == SubNames.Length - 1)
                    {
                        ninjaTotal = 0;
                        try { compilePos = File.Exists(compileLog) ? new FileInfo(compileLog).Length : 0; } catch (Exception) { compilePos = 0; }
                    }
                }
                else if (Util.Ninja(t, out k, out n)) frac = k / (double)n;
            }

            // ninja's [k/N] lines in the compile log (the compile writes there, not to setup_build's output)
            public void TailCompileLog()
            {
                if (!Compiling(step) || sub != SubNames.Length - 1 || compilePos < 0) return;
                try
                {
                    using (FileStream fs = new FileStream(compileLog, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                    {
                        if (fs.Length < compilePos) compilePos = 0;
                        if (fs.Length == compilePos) return;
                        fs.Seek(compilePos, SeekOrigin.Begin);
                        int want = (int)Math.Min(fs.Length - compilePos, 8 << 20), got = 0, r;
                        byte[] buf = new byte[want];
                        while (got < want && (r = fs.Read(buf, got, want - got)) > 0) got += r;
                        int last = got > 0 ? Array.LastIndexOf(buf, (byte)'\n', got - 1) : -1;
                        if (last < 0) { if (got == (8 << 20)) compilePos += got; return; }
                        int start = 0;
                        for (int i = 0; i <= last; i++)
                        {
                            if (buf[i] != '\n') continue;
                            int s0 = start;
                            while (s0 < i && buf[s0] == ' ') s0++;   // (build_module.py's "  [k/N] <file>" lines)
                            if (buf[s0] == '[' && i - s0 > 4)
                            {
                                int k, n;
                                if (Util.Ninja(Encoding.ASCII.GetString(buf, s0, Math.Min(32, i - s0)), out k, out n)) { ninjaDone = k; ninjaTotal = n; }
                            }
                            start = i + 1;
                        }
                        compilePos += last + 1;
                    }
                }
                catch (Exception) { }
            }

            public double Fraction()
            {
                if (step < 1) return 0;
                if (!Known()) return Math.Min(1, (step - 1 + Math.Min(1, frac)) / Math.Max(1, steps));
                double[] w = Weights();
                int st = Math.Min(step, steps);
                double done = 0;
                for (int i = 1; i < st; i++) done += w[i];
                double f = frac;
                if (Pgo() && st == FinalCompileStep)
                    f = sub == SubNames.Length - 1 && ninjaTotal > 0 ? ninjaDone / (double)ninjaTotal : 0;   // only "[compile]" here
                else if (st == CompileStep)
                {
                    f = 0;
                    if (sub >= 0)
                    {
                        for (int i = 0; i < sub; i++) f += SubWeight[i];
                        if (sub == SubNames.Length - 1 && ninjaTotal > 0) f += SubWeight[sub] * ninjaDone / (double)ninjaTotal;
                        f /= 100.0;
                    }
                }
                return (done + w[st] * Math.Min(1, f)) / 100.0;
            }

            public string Text()
            {
                if (step < 1) return "Getting ready";
                string[] tx = Pgo() ? StepTextPgo : StepText;
                string head = Known() && step < tx.Length ? tx[step] : scriptText;
                // with -Pgo, steps 8-10 say what they do this time (an update may compile with the last training)
                if (Known() && Pgo() && step >= CompileStep && step <= FinalCompileStep && scriptText.Length > 0)
                    head = char.ToUpperInvariant(scriptText[0]) + scriptText.Substring(1);
                if (Compiling(step) && sub >= 0)
                    return head + ": " + SubText[sub] + (sub == SubNames.Length - 1 && ninjaTotal > 0 ? " " + ninjaDone + " of " + ninjaTotal : "");
                return detail.Length > 0 ? head + ": " + detail : head;
            }

            // changes when the step or what it says changes (a new line is printed at once then)
            public string Key() { return step + "/" + sub + "/" + detail; }
        }

        // ---------------------------------------------------------- --update --no-window

        // Setup.exe --update --no-window --folder <port folder> [--disc <game folder>] [--rpcs3 <folder>] [--dry-run]
        //   What the window's "Update to the latest version" does, without the window (tests, scripts): the newest
        //   port over the folder in place (the player's files untouched; unchanged files keep their times, so kept
        //   build files rebuild only what changed), then the build as --prepare does it (saves backed up first and
        //   reapplied). The game folder: --disc, else game\disc (the link Setup made). --dry-run downloads and
        //   checks, then stops before the build. Log: play\update.log. Exit codes as --prepare's.
        static int Update(Opts opt, string exeDir)
        {
            string dir = Path.GetFullPath(string.IsNullOrEmpty(opt.Folder) ? exeDir : opt.Folder).TrimEnd('\\');
            OpenLog(Path.Combine(dir, "play\\update.log"));
            Log(string.Format("Setup.exe --update --no-window{0} {1:yyyy-MM-dd HH:mm}, Windows {2}{3}", opt.DryRun ? " --dry-run" : "",
                              DateTime.Now, Environment.OSVersion.Version, string.IsNullOrEmpty(opt.To) ? "" : ", to " + opt.To));
            Progress(0, "Getting the newest version");
            if (!Util.HasPort(dir)) return Stop(NoPort, "there is no port in " + dir + " to update");
            if (Directory.Exists(Path.Combine(dir, ".git")) || File.Exists(Path.Combine(dir, ".git")))
                return Stop(NoPort, "a git clone: git pull gets the newest code");
            bool first;
            using (Mutex m = new Mutex(true, "inFAMOUS2-port-setup-" + Util.Hash(dir.ToLowerInvariant()), out first))
            {
                if (!first) return Stop(Busy, "Setup is already running in " + dir);
                PortDownload d = new PortDownload(dir, true);
                d.Start();
                string err = null;
                while (true)
                {
                    string ln;
                    while (d.Lines.TryDequeue(out ln))
                    {
                        Log(ln);
                        if (ln.StartsWith("error:", StringComparison.Ordinal)) err = ln.Substring(6).Trim();
                        else if (ln.StartsWith("progress:", StringComparison.Ordinal))
                        {
                            int pct = Util.Percent(ln);
                            if (pct >= 0) Progress(0.02 * pct / 100.0, "Getting the newest version: " + ln.Substring(9).Trim());
                        }
                    }
                    if (d.Exited && d.Lines.IsEmpty) break;
                    Thread.Sleep(100);
                }
                if (d.ExitCode != 0 || !Util.PortComplete(dir)) return Stop(BuildFailed, "the download stopped: " + (err ?? "exit code " + d.ExitCode));
            }
            if (string.IsNullOrEmpty(opt.Disc) && Util.IsDisc(Path.Combine(dir, "game\\disc"))) opt.Disc = Path.Combine(dir, "game\\disc");
            return Prepare(opt, dir);   // (--dry-run: it stops before the build)
        }

        // ---------------------------------------------------------- --play

        static int Play(Opts opt, string exeDir)
        {
            string repo = Util.HasPort(exeDir) ? exeDir : Util.ExistingInstall(exeDir);
            if (repo == null) return Stop(NoPort, "the port's files are not next to Setup.exe in " + exeDir);
            string ps1 = Path.Combine(repo, "tools\\play.ps1");
            if (!File.Exists(ps1)) return Stop(NoPort, "tools\\play.ps1 is missing in " + repo);
            OpenLog(Path.Combine(repo, "play\\launcher.log"));
            Log(string.Format("Setup.exe --play {0:yyyy-MM-dd HH:mm}, Windows {1}, launcher {2} ({3})", DateTime.Now, Environment.OSVersion.Version,
                              Environment.GetEnvironmentVariable("RECOMPLAUNCHER_VERSION") ?? "-", Environment.GetEnvironmentVariable("RECOMPLAUNCHER_MODE") ?? "-"));
            // RecompLauncher updates this copy from the releases itself: play.ps1 then asks GitHub nothing (update_check.ps1)
            Environment.SetEnvironmentVariable("PS3_PORT_LAUNCHER", "recomplauncher");
            List<string> goneNow = Util.MissingGameFiles(repo);
            if (goneNow.Count > 0)   // (GitHub #40) built once (Setup's stamp), gone now: antivirus, most likely
                return Stop(NotBuilt, File.Exists(BuiltStamp(repo)) ? Util.MissingGameHelp(repo, goneNow, false)
                                                                    : "the game is not built yet (" + Util.BuiltExe(repo) + ")");
            // an update of the port arrived after this game was built: it still plays, the log says so
            try
            {
                string pv = Path.Combine(repo, "port-version.txt"), st = BuiltStamp(repo);
                if (File.Exists(pv) && File.Exists(st) && VersionLines(pv) != VersionLines(st))
                    Log("note: this game was built from an older version of the port than the one installed now (" + st + " vs " + pv +
                        "): setting it up again builds the new one");
            }
            catch (Exception) { }
            StringBuilder a = new StringBuilder(Util.PowerShellFile(ps1, true));
            bool fs = false;
            foreach (string s in opt.PlayArgs) if (string.Equals(s, "-Fullscreen", StringComparison.OrdinalIgnoreCase)) fs = true;
            if (!fs && string.Equals(Environment.GetEnvironmentVariable("RECOMPLAUNCHER_MODE"), "bigpicture", StringComparison.OrdinalIgnoreCase)) a.Append(" -Fullscreen");
            foreach (string s in opt.PlayArgs) a.Append(' ').Append(Arg(s));
            Log("> powershell " + a);
            if (opt.DryRun) { Log("dry run: the game was not started"); Say("dry run: powershell " + a); return 0; }

            Job j = new Job();
            try { j.Start(Util.PowerShellExe(), a.ToString(), repo, null); }
            catch (Exception ex) { return Stop(PlayFailed, "could not start PowerShell: " + ex.Message); }
            int code = 0;
            bool sawExit = false;
            string session = null;
            while (true)
            {
                string ln;
                while (j.Lines.TryDequeue(out ln))
                {
                    Log(ln);
                    Say(ln);
                    // play.ps1's last line: "Exited (code 0x<hex>) after <n> min. Logs: <session folder>"
                    int e = ln.IndexOf("Exited (code 0x", StringComparison.Ordinal);
                    if (e < 0) continue;
                    int h = e + 15, end = ln.IndexOf(')', h);
                    uint v;
                    if (end > h && uint.TryParse(ln.Substring(h, end - h), System.Globalization.NumberStyles.HexNumber, null, out v)) { code = unchecked((int)v); sawExit = true; }
                    int lg = ln.IndexOf("Logs: ", StringComparison.Ordinal);
                    if (lg > 0) session = ln.Substring(lg + 6).Trim();
                }
                if (j.Exited && j.Lines.IsEmpty) break;
                Thread.Sleep(200);
            }
            Log("[play.ps1 exit code " + j.ExitCode + "]");
            if (session != null) LogTail(Path.Combine(session, "stderr.log"), 150);
            if (sawExit) { Log("the game's exit code: " + code); return code; }
            return j.ExitCode == 0 ? 0 : Stop(PlayFailed, "play.ps1 ended with exit code " + j.ExitCode + " (see play\\launcher.log)");
        }

        // port-version.txt without its first line ("Downloaded by Setup.exe <time>" or the release's own)
        static string VersionLines(string path)
        {
            string[] l = File.ReadAllLines(path);
            return l.Length > 1 ? string.Join("\n", l, 1, l.Length - 1).Trim() : "";
        }

        // The last lines of the session's own log, for the crash report the launcher sends with launcher.log.
        static void LogTail(string path, int lines)
        {
            try
            {
                if (!File.Exists(path)) return;
                using (FileStream f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                {
                    long from = Math.Max(0, f.Length - (256 << 10));
                    f.Seek(from, SeekOrigin.Begin);
                    string[] all = new StreamReader(f, Encoding.UTF8).ReadToEnd().Split('\n');
                    int s = Math.Max(from > 0 ? 1 : 0, all.Length - lines);
                    Log("---- the end of " + path);
                    for (int i = s; i < all.Length; i++) Log(all[i].TrimEnd('\r'));
                }
            }
            catch (Exception) { }
        }

        static string Arg(string s) { return Util.Arg(s); }

        // ---------------------------------------------------------- a job that ends with Setup.exe

        [StructLayout(LayoutKind.Sequential)]
        struct BasicLimits
        {
            public long PerProcessUserTimeLimit, PerJobUserTimeLimit;
            public uint LimitFlags;
            public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize;
            public uint ActiveProcessLimit;
            public UIntPtr Affinity;
            public uint PriorityClass, SchedulingClass;
        }
        [StructLayout(LayoutKind.Sequential)]
        struct ExtendedLimits
        {
            public BasicLimits Basic;
            public ulong ReadOps, WriteOps, OtherOps, ReadBytes, WriteBytes, OtherBytes;   // IO_COUNTERS
            public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
        }
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr CreateJobObject(IntPtr attributes, string name);
        [DllImport("kernel32.dll")] static extern bool SetInformationJobObject(IntPtr job, int infoClass, ref ExtendedLimits info, int size);
        [DllImport("kernel32.dll")] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
        [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
        static IntPtr job;   // held until Setup.exe ends: then Windows ends everything in it

        static void StayWithMe()
        {
            try
            {
                job = CreateJobObject(IntPtr.Zero, null);
                if (job == IntPtr.Zero) return;
                ExtendedLimits l = new ExtendedLimits();
                l.Basic.LimitFlags = 0x2000;   // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
                if (SetInformationJobObject(job, 9, ref l, Marshal.SizeOf(typeof(ExtendedLimits))))   // JobObjectExtendedLimitInformation
                    AssignProcessToJobObject(job, GetCurrentProcess());
            }
            catch (Exception) { }
        }
    }

    // ------------------------------------------------------------------ controls

    enum Kind { Primary, Secondary }

    // A big friendly rounded button that stays a real Button (keyboard, Enter, screen readers).
    class FlatBtn : Button
    {
        readonly Kind kind;
        bool hover, down;

        public FlatBtn(string text, Kind k, Font font)
        {
            kind = k; Text = text; Font = font;
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                     ControlStyles.ResizeRedraw, true);
            FlatStyle = FlatStyle.Flat; FlatAppearance.BorderSize = 0; UseVisualStyleBackColor = false;
            UseMnemonic = false; Cursor = Cursors.Hand; ForeColor = Theme.Text;
        }

        protected override void OnMouseEnter(EventArgs e) { hover = true; Invalidate(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { hover = false; down = false; Invalidate(); base.OnMouseLeave(e); }
        protected override void OnMouseDown(MouseEventArgs e) { if (e.Button == MouseButtons.Left) { down = true; Invalidate(); } base.OnMouseDown(e); }
        protected override void OnMouseUp(MouseEventArgs e) { down = false; Invalidate(); base.OnMouseUp(e); }
        protected override void OnEnabledChanged(EventArgs e) { Invalidate(); base.OnEnabledChanged(e); }
        protected override void OnTextChanged(EventArgs e) { Invalidate(); base.OnTextChanged(e); }
        protected override void OnGotFocus(EventArgs e) { Invalidate(); base.OnGotFocus(e); }
        protected override void OnLostFocus(EventArgs e) { Invalidate(); base.OnLostFocus(e); }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Parent != null ? Parent.BackColor : Theme.Bg);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            bool cue = Focused && ShowFocusCues && Enabled;
            float k = Theme.Scale, sh = kind == Kind.Primary ? 4 * k : 3 * k, off = down ? sh * 0.6f : 0;
            RectangleF r = new RectangleF(1 + off, 1 + off, Width - 2 - sh, Height - 2 - sh);
            Color fill, fore;
            if (kind == Kind.Primary)
            {
                fill = !Enabled ? Color.FromArgb(170, 160, 150) : down ? Theme.AccentDown : hover ? Comic.RedHot : Comic.Red;
                fore = Color.White;
            }
            else
            {
                fill = !Enabled ? Color.FromArgb(120, 120, 120) : down ? Theme.AccentDown : hover ? Comic.Red : Comic.Ink;
                fore = hover && Enabled ? Color.White : Comic.Yellow;
            }
            using (SolidBrush ib = new SolidBrush(Comic.Ink)) g.FillRectangle(ib, 1 + sh, 1 + sh, r.Width, r.Height);
            using (SolidBrush b = new SolidBrush(fill)) g.FillRectangle(b, r);
            using (Pen pen = new Pen(Comic.Ink, Math.Max(1.5f, 2.5f * k))) g.DrawRectangle(pen, r.X + 1.25f * k, r.Y + 1.25f * k, r.Width - 2.5f * k, r.Height - 2.5f * k);
            if (cue)
                using (Pen pen = new Pen(Comic.Yellow, Math.Max(1f, 1.5f * k)) { DashStyle = DashStyle.Dash })
                    g.DrawRectangle(pen, r.X + 5 * k, r.Y + 5 * k, r.Width - 10 * k, r.Height - 10 * k);
            TextRenderer.DrawText(g, Text.ToUpperInvariant(), Font, Rectangle.Round(r), fore,
                TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
        }
    }

    class Bar : Control, IAnimated
    {
        double frac;
        bool running;

        public Bar()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            SetStyle(ControlStyles.Selectable, false);
            TabStop = false;
            Anim.Add(this);
        }

        public double Value
        {
            get { return frac; }
            set
            {
                double v = Math.Max(0, Math.Min(1, value));
                if (Math.Abs(v - frac) > 0.0005) { frac = v; Invalidate(); }
            }
        }
        public bool Running { get { return running; } set { bool c = running != value; running = value; Invalidate(); if (c && RunningChanged != null) RunningChanged(this, EventArgs.Empty); } }
        public bool Animating { get { return running; } }
        public event EventHandler RunningChanged;

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Color.White);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            float k = Theme.Scale;
            g.ScaleTransform(k, k);
            RectangleF r = new RectangleF(1.5f, 1.5f, Width / k - 3, Height / k - 3);
            float phase = running ? Anim.Frame * 0.8f : 0;
            Comic.Bar(g, r, frac, phase);
            if (running && frac < 0.01)
            {
                // nothing done yet: a short block gliding along the track
                float bw = r.Width / 5, x = (Anim.Frame * 6f) % (r.Width + bw) - bw;
                RectangleF br = RectangleF.Intersect(new RectangleF(r.X + x, r.Y + 1.5f, bw, r.Height - 3), r);
                if (br.Width > 1) using (SolidBrush b = new SolidBrush(Comic.Blue)) g.FillRectangle(b, br);
            }
        }
    }

    // The logo, drawn smooth at any size.
    class Logo : Control
    {
        readonly Image img;

        public Logo(Image img)
        {
            this.img = img;
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer, true);
            SetStyle(ControlStyles.Selectable, false);
            TabStop = false;
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            e.Graphics.Clear(Theme.Bg);
            if (img == null) return;
            e.Graphics.InterpolationMode = InterpolationMode.HighQualityBicubic;
            e.Graphics.PixelOffsetMode = PixelOffsetMode.HighQuality;
            e.Graphics.DrawImage(img, ClientRectangle);
        }
    }

    // The one question Setup may ask: "Where is RPCS3?" / "Where is your inFAMOUS 2 game folder?"
    sealed class AskDialog : Form
    {
        public string Result;
        readonly bool rpcs3;
        readonly Label msg;

        public AskDialog(bool askRpcs3, string why, Icon icon)
        {
            rpcs3 = askRpcs3;
            Text = MainForm.Title;
            Icon = icon;
            AutoScaleMode = AutoScaleMode.None;
            FormBorderStyle = FormBorderStyle.FixedDialog;
            MaximizeBox = false; MinimizeBox = false; ShowInTaskbar = false;
            StartPosition = FormStartPosition.CenterParent;
            BackColor = Theme.Bg; ForeColor = Theme.Text; Font = Theme.Body;
            ClientSize = new Size(Theme.S(480), Theme.S(210));
            int w = ClientSize.Width - Theme.S(56);
            Label t = L(askRpcs3 ? "Where is RPCS3?" : "Where is your inFAMOUS 2 game folder?", Theme.H2, Theme.Text, Theme.S(26), w, Theme.S(30));
            Label s = L(why, Theme.Body, Theme.Dim, Theme.S(64), w, Theme.S(44));
            msg = L("", Theme.Small, Theme.Bad, Theme.S(110), w, Theme.S(22));
            FlatBtn browse = new FlatBtn("Browse...", Kind.Primary, Theme.Btn);
            browse.Size = new Size(Theme.S(150), Theme.S(42));
            browse.Location = new Point(Theme.S(28), Theme.S(146));
            FlatBtn cancel = new FlatBtn("Cancel", Kind.Secondary, Theme.Btn);
            cancel.Size = new Size(Theme.S(110), Theme.S(42));
            cancel.Location = new Point(browse.Right + Theme.S(12), browse.Top);
            Controls.AddRange(new Control[] { t, s, msg, browse, cancel });
            browse.Click += delegate { Browse(); };
            cancel.Click += delegate { DialogResult = DialogResult.Cancel; Close(); };
            AcceptButton = browse; CancelButton = cancel;
        }

        static Label L(string text, Font f, Color c, int y, int w, int h)
        {
            Label l = new Label();
            l.AutoSize = false; l.UseMnemonic = false; l.Font = f; l.ForeColor = c; l.Text = text;
            l.Location = new Point(Theme.S(28), y); l.Size = new Size(w, h);
            return l;
        }

        protected override void OnHandleCreated(EventArgs e) { base.OnHandleCreated(e); Native.DarkTitle(Handle, Comic.Ink); }

        void Browse()
        {
            string pick = null;
            if (rpcs3)
            {
                using (OpenFileDialog d = new OpenFileDialog())
                {
                    d.Title = "Find rpcs3.exe";
                    d.Filter = "RPCS3 (rpcs3.exe)|rpcs3.exe|Programs (*.exe)|*.exe";
                    if (d.ShowDialog(this) == DialogResult.OK) pick = Path.GetDirectoryName(d.FileName);
                }
                if (pick == null) return;
                if (!File.Exists(Path.Combine(pick, "rpcs3.exe"))) { msg.Text = "That folder has no rpcs3.exe."; return; }
            }
            else
            {
                using (FolderBrowserDialog d = new FolderBrowserDialog())
                {
                    d.Description = "Choose your inFAMOUS 2 game folder: the one that holds PS3_GAME, or for the PSN version its NPUA80638 / NPEA00318 folder.";
                    d.ShowNewFolderButton = false;
                    if (d.ShowDialog(this) == DialogResult.OK) pick = Util.NormalizeDisc(d.SelectedPath);
                }
                if (pick == null) return;
                if (!Util.IsDisc(pick)) { msg.Text = "No game there: " + Util.NotGameWhy(pick) + "."; return; }
            }
            Result = pick;
            DialogResult = DialogResult.OK;
            Close();
        }
    }

    // ------------------------------------------------------------------ the window

    sealed class MainForm : Form
    {
        public const string Title = "inFAMOUS 2 PC port - Setup";
        // the launcher's frame (Comic.cs, Launcher.cs): the art on the left, the paper page on the right (design px)
        public const int BaseW = 1100, BaseH = 640, LogH = 200, SideW = 600;
        const string IssuesUrl = "https://github.com/SamiEnazi/infamous2-port/issues/new";
        const string Intro = "Builds the game from your copy in about 15 minutes. Nothing is installed on Windows.";

        enum State { Start, Working, Failed, Done }
        enum JobKind { None, Download, Build }

        readonly Opts opt;
        readonly string exeDir;
        string repo, target, rpcs3, disc;
        string discKey, rap;             // asked for only when needed: an encrypted .iso's disc key, a PSN copy's license
        Pick pick;                       // the one pick (a game folder, an .iso, a .pkg)
        string needFile, progWhat;       // the build's "  needs: ..." line; what its last "progress:" line was about
        SaveBackup backup;               // set while Setup builds over an existing install
        bool updating, gitClone;
        string setupLog;
        string foundRpcs3;               // looked up in the background at start
        volatile bool searching;
        public int ExitCode;

        readonly BurstBtn big;
        readonly Bar bar;
        readonly CaptionBox status, line;   // on the art: the work's step (with the bar), the narration / the trouble
        readonly ComicSide side;
        readonly Label pickLine;
        readonly ComicTag pickHead, optHead;
        readonly FlatBtn pickFolder, pickFile;
        // the player's own art (LauncherArt): the left side's picture, the logo, the page's panels; never shipped
        Bitmap artBack, artLogo, artEyes, artBeast, artZeke;
        string artFrom;                  // the game folder the art came (or is coming) from
        string artDisk;                  // the install whose work\launcher_art is shown
        bool artBusy;
        volatile bool artStop;
        readonly LinkLabel license, details, copyLog, again;
        readonly CheckBox pgoBox;        // "Optimise for this PC": setup_build.ps1 -Pgo
        readonly Label pgoNote;
        readonly CheckBox hdBox;         // (hdtex) "HD texture pack": PS3_HDTEX in settings.ini
        readonly Label hdNote;
        readonly LinkLabel hdPack;       // (GitHub #166) the pack itself: found (where), or "Download it" / "Add its zip"
        string hdZip;                    //   a pack zip given before the port is installed: added when the install ends
        bool hdBusy; int hdPct;          //   its zip being unpacked
        const string HdUrl = "https://github.com/SamiEnazi/infamous2-port#hd-texture-pack-support";
        readonly CheckBox dcBox;        // (privacy) "Show what I'm playing on Discord": PS3_DISCORD in settings.ini
        readonly CheckBox upBox;         // (privacy) "Check GitHub for updates": PS3_UPDATE_CHECK in settings.ini
        readonly TextBox logBox;
        readonly System.Windows.Forms.Timer pump, anim;
        bool showLog, forceClose;
        State state;

        IJob job;
        JobKind jobKind;
        StreamWriter logFile;
        readonly List<string> log = new List<string>();
        bool logDirty;
        // progress, from the job's lines
        int jStep, jSteps = 1, bSub = -1, ninjaDone, ninjaTotal;
        double jFrac, shownFrac;
        string failReason, compileLog, playerNote, pgoWhy;
        bool sawDone, pgoUsed;
        long compilePos = -1;

        static int S(double v) { return Theme.S(v); }

        public MainForm(Opts o, string dir)
        {
            opt = o; exeDir = dir;
            // Setup.exe in the port's folder, or downloaded on its own next to an earlier install; else
            // Install gets the port first
            repo = Util.HasPort(dir) ? dir : Util.ExistingInstall(dir);
            // --update --folder <port>: that folder (play.ps1 starts a Setup.exe it built in work\update\setup)
            if (o.Update && !string.IsNullOrEmpty(o.Folder) && Util.HasPort(o.Folder)) repo = Path.GetFullPath(o.Folder).TrimEnd('\\');
            // --folder <folder> names the install: it wins over a port folder Setup.exe happens to sit in
            else if (!string.IsNullOrEmpty(o.Folder)) repo = Util.HasPort(o.Folder) ? Path.GetFullPath(o.Folder).TrimEnd('\\') : null;
            ExitCode = o.TestBuild ? 2 : 0;
            discKey = o.DiscKey; rap = o.Rap;

            Text = Title;
            Icon = Res.WindowIcon(dir);
            AutoScaleMode = AutoScaleMode.None;
            FormBorderStyle = FormBorderStyle.FixedSingle;
            MaximizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;
            BackColor = Theme.Bg; ForeColor = Theme.Text; Font = Theme.Body;
            ClientSize = new Size(S(BaseW), S(BaseH));
            int cw = ClientSize.Width;

            float k = Theme.Scale;
            // the left side: the art, the captions, the burst
            side = new ComicSide(k);
            side.Bounds = new Rectangle(0, 0, S(SideW), S(BaseH));
            line = new CaptionBox(k, Comic.Yellow, -1.5f);
            line.Width = S(350);
            line.Text = Intro;
            status = new CaptionBox(k, Color.White, 1f);
            status.Width = S(350);
            bar = new Bar();
            status.Hold(bar);
            line.Resized += delegate { PlaceCaptions(); };
            status.Resized += delegate { PlaceCaptions(); };
            line.VisibleChanged += delegate { PlaceCaptions(); };
            status.VisibleChanged += delegate { PlaceCaptions(); };
            big = new BurstBtn(k);
            big.Text = "Install";
            big.Bounds = new Rectangle(S(366), S(420), S(228), S(206));
            big.Name = "install";
            big.Click += delegate { OnBig(); };
            side.Controls.AddRange(new Control[] { line, status, big });

            // the page: the one pick (the game's folder, a disc image or a PSN package; a button each, or dropped on the
            // window), then the options
            const int px0 = SideW + 30, pw0 = BaseW - SideW - 66;
            pickHead = SectionTag("Your game", px0 + 4, 132);
            pickLine = new Label();
            pickLine.AutoSize = false; pickLine.UseMnemonic = false; pickLine.Font = Theme.Body; pickLine.ForeColor = Theme.Text;
            pickLine.Text = "Drop its folder, its .iso or its .pkg file on this window, or choose it:";
            pickLine.Bounds = new Rectangle(S(px0 + 16), S(170), S(pw0 - 32), S(62));
            pickFolder = new FlatBtn("Choose a folder", Kind.Secondary, Theme.Btn);
            pickFolder.Bounds = new Rectangle(S(px0 + 16), S(238), S(176), S(38));
            pickFile = new FlatBtn("Choose an .iso or .pkg", Kind.Secondary, Theme.Btn);
            pickFile.Bounds = new Rectangle(S(px0 + 204), S(238), S(220), S(38));
            pickFolder.Click += delegate { ChooseFolder(); };
            pickFile.Click += delegate { ChooseFile(); };
            optHead = SectionTag("Options", px0 + 4, 306);
            // (no license to accept any more: nothing of Microsoft's is downloaded)
            license = Theme.Link("Downloads about 110 MB of the port's tools from GitHub, and your game's update from Sony", Theme.Small);
            license.LinkArea = new LinkArea(0, 0);
            license.AutoSize = false;
            license.Bounds = new Rectangle(S(px0), S(560), S(pw0), S(40));
            license.TextAlign = ContentAlignment.TopCenter;

            // "Optimise for this PC" (profile-guided optimisation trained here): on unless it was turned
            // off for this folder before (work\setup-no-pgo) or --no-pgo
            pgoBox = new ComicCheck();
            pgoBox.Text = "Optimise for this PC";
            pgoBox.Font = Theme.Body; pgoBox.ForeColor = Theme.Text; pgoBox.BackColor = Theme.Bg;
            pgoBox.FlatStyle = FlatStyle.Flat;
            pgoBox.FlatAppearance.BorderColor = Theme.Dim;
            pgoBox.FlatAppearance.CheckedBackColor = Theme.Bg;
            pgoBox.FlatAppearance.MouseOverBackColor = Theme.Bg;
            pgoBox.FlatAppearance.MouseDownBackColor = Theme.Bg;
            pgoBox.AutoSize = true; pgoBox.UseMnemonic = false; pgoBox.Cursor = Cursors.Hand;
            pgoBox.Checked = !o.NoPgo && !(repo != null && File.Exists(NoPgoMark(repo)));
            pgoNote = new Label();
            pgoNote.AutoSize = true; pgoNote.UseMnemonic = false; pgoNote.Font = Theme.Small; pgoNote.ForeColor = Theme.Dim;
            // (2026-12-07) no box any more: the game module is always compiled with the release's profile (trained once on
            // the port's PC, shipped with the engine), so nothing plays by itself here and there is nothing to choose
            pgoNote.Text = "Optimised build: always on, nothing plays by itself during Setup";
            pgoBox.Location = new Point(S(px0 + 14), S(332));
            pgoNote.Location = new Point(S(px0 + 14), S(340));

            // (hdtex) "HD texture pack": use the pack in <port>\hdtex (a separate download); the sign says what this PC can do
            hdBox = new ComicCheck();
            hdBox.Text = "Use the HD texture pack";
            hdBox.Font = Theme.Body; hdBox.ForeColor = Theme.Text; hdBox.BackColor = Theme.Bg;
            hdBox.FlatStyle = FlatStyle.Flat;
            hdBox.FlatAppearance.BorderColor = Theme.Dim;
            hdBox.FlatAppearance.CheckedBackColor = Theme.Bg;
            hdBox.FlatAppearance.MouseOverBackColor = Theme.Bg;
            hdBox.FlatAppearance.MouseDownBackColor = Theme.Bg;
            hdBox.AutoSize = true; hdBox.UseMnemonic = false; hdBox.Cursor = Cursors.Hand;
            hdBox.Checked = HdCheck.Saved(repo);
            string hdWhy;
            int hdV = HdCheck.Verdict(repo ?? dir, out hdWhy);
            hdNote = new Label();
            hdNote.AutoSize = true; hdNote.UseMnemonic = false; hdNote.Font = Theme.Small;
            hdNote.ForeColor = hdV == 2 ? Comic.GreenInk : hdV == 1 ? Comic.AmberInk : Comic.RedInk;
            hdNote.Text = (hdV == 2 ? "\u2713 " : hdV == 1 ? "\u26A0 " : "\u2717 ") + hdWhy;
            hdBox.Location = new Point(S(px0 + 14), S(390));
            hdNote.AutoSize = false;
            hdNote.Bounds = new Rectangle(S(px0 + 46), S(416), S(pw0 - 60), S(22));
            hdNote.Click += delegate { hdBox.Checked = !hdBox.Checked; };
            // (GitHub #166) the switch shows on an existing install too (the Done page): saved at once there
            hdBox.CheckedChanged += delegate { if (state != State.Working && repo != null && Util.HasPort(repo)) HdCheck.Save(repo, hdBox.Checked); };
            // (GitHub #152 #166) the pack is a separate download: where it was found, or how to get it in
            hdPack = Theme.Link("", Theme.Small);
            hdPack.AutoSize = false;
            hdPack.Bounds = new Rectangle(S(px0 + 46), S(440), S(pw0 - 60), S(40));
            hdPack.LinkClicked += delegate (object s, LinkLabelLinkClickedEventArgs e)
            {
                string what = e.Link.LinkData as string;
                if (what == "get") Util.OpenUrl(HdUrl);
                else if (what == "add") ChooseHdZip();
            };
            HdShow();

            // (privacy; the code signing policy in README.md) the only two things the game sends out by itself, said
            // here with their switches before anything is installed (F2 -> About / Update change them later):
            // Discord Rich Presence (libs/misc/ps3_discord.c: the Discord app on this PC shows the game, the karma and
            // the time played) and the update check (tools/update_check.ps1: asks GitHub for the newest release).
            dcBox = PrivacyBox("Show what I'm playing on Discord", HdCheck.IniOn(repo, "PS3_DISCORD", true));
            upBox = PrivacyBox("Check GitHub for updates", HdCheck.IniOn(repo, "PS3_UPDATE_CHECK", true));
            dcBox.Location = new Point(S(px0 + 14), S(488));
            upBox.Location = new Point(S(px0 + 14), S(516));

            details = Theme.Link("Details", Theme.Small);
            details.Location = new Point(S(px0), S(BaseH) - S(30));
            details.LinkClicked += delegate { ToggleLog(); };
            copyLog = Theme.Link("Copy log", Theme.Small);
            copyLog.Location = new Point(details.Left + TextRenderer.MeasureText("Hide details", Theme.Small).Width + S(16), details.Top);
            copyLog.LinkClicked += delegate { CopyLog(); };
            copyLog.Visible = false;
            again = Theme.Link("Update to the latest version", Theme.Small);
            again.Location = new Point(cw - S(30) - again.PreferredWidth, details.Top);
            again.LinkClicked += delegate { Install(); };
            again.Visible = false;

            logBox = new TextBox();
            logBox.Multiline = true; logBox.ReadOnly = true; logBox.ScrollBars = ScrollBars.Vertical; logBox.WordWrap = true;
            logBox.BorderStyle = BorderStyle.None;
            logBox.BackColor = Theme.LogBg; logBox.ForeColor = Color.FromArgb(190, 200, 215); logBox.Font = Theme.Mono;
            logBox.Location = new Point(S(14), S(BaseH) + S(10));
            logBox.Size = new Size(cw - S(28), S(LogH) - S(24));

            Controls.AddRange(new Control[] { side, pickHead, pickLine, pickFolder, pickFile, optHead, pgoBox, pgoNote, hdBox, hdNote, hdPack, dcBox, upBox, license, details, copyLog, again, logBox });
            AcceptButton = big;
            // dropped anywhere on the window (each control takes it, not only the bare form; the art's too)
            AllowDrop = true;
            DragEnter += OnDragEnter; DragDrop += OnDragDrop;
            Droppable(Controls);
            SetStyle(ControlStyles.OptimizedDoubleBuffer | ControlStyles.AllPaintingInWmPaint | ControlStyles.ResizeRedraw, true);
            line.Fit(); status.Fit();
            PlaceCaptions();

            pump = new System.Windows.Forms.Timer();
            pump.Interval = 200;
            pump.Tick += delegate { OnPump(); };
            pump.Start();
            anim = new System.Windows.Forms.Timer();
            anim.Interval = 40;
            anim.Tick += delegate { Anim.Tick(); };
            anim.Start();
        }

        // a section's yellow tag on the page (design px)
        ComicTag SectionTag(string text, int x, int y)
        {
            ComicTag l = new ComicTag();
            l.Dpi = Theme.Scale; l.Font = Theme.H2; l.ForeColor = Comic.Ink; l.BackColor = Comic.Yellow;
            l.Text = text.ToUpperInvariant();
            l.Location = new Point(S(x), S(y));
            return l;
        }

        void Droppable(Control.ControlCollection cs)
        {
            foreach (Control c in cs)
            {
                if (c == logBox) continue;
                c.AllowDrop = true; c.DragEnter += OnDragEnter; c.DragDrop += OnDragDrop;
                Droppable(c.Controls);
            }
        }

        // the captions from the bottom of the art up: the work's (white, with the bar), then the narration's
        void PlaceCaptions()
        {
            if (side == null || line == null || status == null) return;
            int bottom = S(BaseH - 8);
            if (status.Visible && status.Height > 0) { status.Location = new Point(S(22), bottom - status.Height); bottom = status.Top + S(6); }
            line.Location = new Point(S(22), bottom - line.Height);
            side.Invalidate(true);
        }

        // The page's comic panels: an ink frame with a hard shadow around each group of controls that shows, and the
        // art's stills when there are some (none before the player's game is known).
        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            if (showLog) using (SolidBrush lb = new SolidBrush(Theme.LogBg)) g.FillRectangle(lb, 0, S(BaseH), ClientSize.Width, ClientSize.Height - S(BaseH));
            using (SolidBrush ib = new SolidBrush(Comic.Ink)) g.FillRectangle(ib, S(SideW), 0, S(6), S(BaseH));
            Frame(g, pickHead, pickLine, pickFolder, pickFile);
            Frame(g, optHead, pgoBox, pgoNote, hdBox, hdNote, hdPack, dcBox, upBox);
            GraphicsState st = g.Save();
            g.ScaleTransform(Theme.Scale, Theme.Scale);
            if (artEyes != null || artBeast != null)
            {
                Comic.Panel(g, artEyes, new Rectangle(SideW + 26, 14, 214, 100), -2f);
                Comic.Panel(g, artBeast, new Rectangle(SideW + 256, 24, 214, 90), 1.5f);
            }
            else
            {
                using (Font f = Fonts.Px(Fonts.Head, 30f, FontStyle.Regular))
                using (SolidBrush ib = new SolidBrush(Comic.Ink))
                    g.DrawString(state == State.Done ? "Ready to play" : state == State.Working ? "Building your game" : "Built from your own game",
                                 f, ib, SideW + 30, 44, StringFormat.GenericTypographic);
            }
            if (state == State.Working && artZeke != null) Comic.Panel(g, artZeke, new Rectangle(SideW + 30, 316, 436, 200), -1f);
            if (state == State.Done && artZeke != null) Comic.Panel(g, artZeke, new Rectangle(SideW + 30, 352, 436, 196), -1f);
            g.Restore(st);
        }

        void Frame(Graphics g, Control head, params Control[] cs)
        {
            Rectangle u = Rectangle.Empty;
            foreach (Control c in cs) if (c.Visible) u = u.IsEmpty ? c.Bounds : Rectangle.Union(u, c.Bounds);
            if (u.IsEmpty) return;
            int x0 = S(SideW + 30), x1 = ClientSize.Width - S(30);
            Rectangle r = new Rectangle(x0, (head.Visible ? head.Top + head.Height / 2 : u.Top - S(16)), x1 - x0, 0);
            r.Height = u.Bottom + S(14) - r.Y;
            float k = Theme.Scale;
            using (SolidBrush ib = new SolidBrush(Comic.Ink)) g.FillRectangle(ib, r.X + 5 * k, r.Y + 5 * k, r.Width, r.Height);
            using (SolidBrush pb = new SolidBrush(Theme.Bg)) g.FillRectangle(pb, r);
            using (Pen pen = new Pen(Comic.Ink, 3 * k)) g.DrawRectangle(pen, r.X + 1.5f * k, r.Y + 1.5f * k, r.Width - 3 * k, r.Height - 3 * k);
        }

        protected override void OnHandleCreated(EventArgs e)
        {
            base.OnHandleCreated(e);
            Native.DarkTitle(Handle, Comic.Ink);
        }

        protected override void OnShown(EventArgs e)
        {
            base.OnShown(e);
            bool built = repo != null && File.Exists(Util.BuiltExe(repo));
            if (opt.Page == "done" || (built && !opt.TestBuild)) SetState(State.Done);
            else SetState(State.Start);
            if (opt.Page == "done") return;
            // --page working | failed: those screens with made-up text, for screenshots (nothing runs)
            if (opt.Page == "working")
            {
                SetState(State.Working);
                status.Text = "Step 8 of 10: Recompiling the city";
                bar.Value = 0.42;
                line.Text = "compile: 1,204 of 2,980 files · about 9 min left";
                line.Visible = true;
                UpdateArt();
                return;
            }
            if (opt.Page == "failed") { Fail("The download stopped. Check the internet connection, then press Try again."); UpdateArt(); return; }
            if (opt.Page == "ask") { Ask(false, "Show Setup your inFAMOUS 2 game folder: the one that holds PS3_GAME."); return; }
            // the pick: given (--disc), an install's own game (game\\disc), else RPCS3's game list when it finds one
            string pre = opt.Disc;
            if (pre == null && repo != null && Util.IsDisc(Path.Combine(repo, "game\\disc"))) pre = Path.Combine(repo, "game\\disc");
            if (pre != null) SetPick(pre);
            UpdateArt();
            // look for RPCS3 now (optional: its game list finds the game, and its files save a download)
            if (opt.Rpcs3 == null && !opt.NoRpcs3)
            {
                searching = true;
                string d = exeDir, r = repo;
                ThreadPool.QueueUserWorkItem(delegate
                {
                    foundRpcs3 = Util.FindRpcs3(d, r);
                    string g = foundRpcs3 != null ? Util.DetectDisc(foundRpcs3) : null;
                    searching = false;
                    if (g != null) Post(delegate { if (pick == null && state == State.Start) SetPick(g); });
                });
            }
            if (opt.TestBuild) Install();
            // --update (F2 > Update in the game): "Update to the latest version", at once
            else if (opt.Update && repo != null) Install();
        }

        // ---------------------------------------------------------- the screen

        void SetState(State s)
        {
            state = s;
            bool work = s == State.Working;
            big.Visible = !work;
            big.Text = s == State.Done ? "Play" : s == State.Failed ? "Try again" : repo != null && Util.HasPort(repo) ? "Update" : "Install";
            bar.Visible = work;
            bar.Running = work;
            status.Visible = work || s == State.Done;
            if (s == State.Done) { status.Text = ""; status.Visible = false; }
            line.Visible = s != State.Working;
            if (s == State.Start) { line.Text = Intro; line.ForeColor = Theme.Dim; }
            if (s == State.Done)
            {
                line.Text = (pgoUsed ? "Ready to play, optimised." : "Ready to play.") + PgoLine() +
                            (gitClone ? " (A git clone: git pull gets the newest code.)" : "");
                line.ForeColor = Theme.Dim;
            }
            license.Visible = s == State.Start || s == State.Failed;
            pgoBox.Visible = false;   // (2026-12-07) always on: no box
            pgoNote.Visible = s == State.Start || s == State.Failed;
            hdBox.Visible = hdNote.Visible = hdPack.Visible = !work;   // (GitHub #166) on an existing install's page too
            HdShow();
            dcBox.Visible = upBox.Visible = s == State.Start || s == State.Failed;
            pickHead.Visible = pickLine.Visible = s != State.Done;
            pickFolder.Visible = pickFile.Visible = s == State.Start || s == State.Failed;
            optHead.Visible = !work;
            optHead.Text = s == State.Done ? "HD TEXTURE PACK" : "OPTIONS";
            // the Done page has only the HD pack's rows: up under the panels
            int up = s == State.Done ? S(174) : 0;
            optHead.Top = S(306) - up; hdBox.Top = S(390) - up - S(32); hdNote.Top = S(416) - up - S(32); hdPack.Top = S(440) - up - S(32);
            if (s != State.Done) { hdBox.Top = S(390); hdNote.Top = S(416); hdPack.Top = S(440); }
            copyLog.Visible = s == State.Failed;
            again.Visible = s == State.Done && !opt.TestBuild;
            Text = Title;
            if (s == State.Done) UpdateArt();
            PlaceCaptions();
            Invalidate();
            if (!work && big.Visible) big.Focus();
        }

        void Status(string s) { status.Text = s; }

        // ---------------------------------------------------------- the one pick

        void SetPick(string path)
        {
            if (state == State.Working) return;
            Pick p = GameSniff.Look(path);
            if (pick == null || !Util.SamePath(pick.Path, p.Path)) { discKey = opt.DiscKey; rap = opt.Rap; }   // another game: asked again
            pick = p;
            pickLine.Text = p.Text.Length > 0 ? p.Text : "Drop its folder, its .iso or its .pkg file on this window, or choose it:";
            pickLine.ForeColor = p.Ok ? Theme.Text : Theme.Bad;
            disc = p.Ok ? p.Path : null;
            if (p.Ok && state == State.Failed && failReason == null) SetState(State.Start);
            UpdateArt();
        }

        // ---------------------------------------------------------- the art, from the player's own game (LauncherArt)

        // The best art there is now, and its making in the background when it can be made: an install's
        // work\launcher_art (made once, the launcher's too), else the picked game folder read in place: PIC1.PNG at
        // once, the cutscene stills and the logo in about 20 s (into the install's work\launcher_art when the port is
        // there, else kept in memory only). A disc image or a package has none until it is built.
        void UpdateArt()
        {
            if (artBusy || IsDisposed) return;
            bool port = repo != null && Util.HasPort(repo);
            if (port && LauncherArt.State(repo) != null)
            {
                if (!Util.SamePath(artDisk ?? "", repo)) LoadDiskArt();
                return;
            }
            string src = pick != null && pick.Ok ? LauncherArt.GameDirOf(pick.Path) : null;
            // an install's own game, but not while the build may be copying it in
            if (src == null && port && state != State.Working && Util.IsDisc(Path.Combine(repo, "game\\disc"))) src = LauncherArt.GameDir(repo);
            if (src == null) return;
            bool fresh = !Util.SamePath(src, artFrom ?? "");
            if (fresh && artEyes == null)
            {
                Bitmap pic = LauncherArt.Load(LauncherArt.Pic1In(src));
                if (pic != null) { Keep(ref artBack, pic); side.SetArt(artBack, artLogo); }
            }
            bool toDisk = port;
            if (!LauncherArt.CanMakeIn(src)) { artFrom = src; return; }
            if (!fresh && !toDisk) return;   // made in memory already; no port folder to keep it in yet
            artFrom = src;
            artBusy = true;
            string root = toDisk ? repo : null;
            Thread t = new Thread(delegate()
            {
                Dictionary<string, Bitmap> mem = null;
                string st = null;
                try
                {
                    if (root != null) st = LauncherArt.Make(root, src, delegate(int p) { }, delegate { return artStop; });
                    else mem = LauncherArt.StillsInMemory(src, delegate { return artStop; });
                }
                catch (Exception) { }
                Post(delegate
                {
                    artBusy = false;
                    if (root != null && st != null) LoadDiskArt();
                    else if (mem != null) UseArt(Got(mem, "team"), Got(mem, "logo"), Got(mem, "eyes"), Got(mem, "beast"), Got(mem, "zeke"));
                    if (!artStop) UpdateArt();   // the port may have come meanwhile: the art into its work\launcher_art
                });
            });
            t.IsBackground = true;
            t.Priority = ThreadPriority.BelowNormal;
            t.Name = "setup art";
            t.Start();
        }

        static Bitmap Got(Dictionary<string, Bitmap> d, string k) { Bitmap b; return d.TryGetValue(k, out b) ? b : null; }

        void LoadDiskArt()
        {
            string team = LauncherArt.StillPath(repo, "team");
            Bitmap back = LauncherArt.Load(File.Exists(team) ? team : LauncherArt.Pic1(repo));
            UseArt(back, LauncherArt.Load(LauncherArt.LogoPath(repo)), LauncherArt.Load(LauncherArt.StillPath(repo, "eyes")),
                   LauncherArt.Load(LauncherArt.StillPath(repo, "beast")), LauncherArt.Load(LauncherArt.StillPath(repo, "zeke")));
            artFrom = LauncherArt.GameDir(repo);
            artDisk = repo;
        }

        // each missing piece keeps what was there (the picture: PIC1.PNG)
        void UseArt(Bitmap back, Bitmap logo, Bitmap eyes, Bitmap beast, Bitmap zeke)
        {
            if (back != null) Keep(ref artBack, back);
            if (logo != null) Keep(ref artLogo, logo);
            if (eyes != null) Keep(ref artEyes, eyes);
            if (beast != null) Keep(ref artBeast, beast);
            if (zeke != null) Keep(ref artZeke, zeke);
            side.SetArt(artBack, artLogo);
            Invalidate();
        }

        void Keep(ref Bitmap field, Bitmap b)
        {
            Bitmap old = field;
            field = b;
            if (old != null && old != b)
            {
                side.SetArt(artBack, artLogo);   // the side lets go of it first
                old.Dispose();
            }
        }

        void ChooseFolder()
        {
            using (FolderBrowserDialog d = new FolderBrowserDialog())
            {
                d.Description = "Choose your inFAMOUS 2 game folder: the one that holds PS3_GAME, or for the PSN version its NPUA80638 / NPEA00318 folder.";
                d.ShowNewFolderButton = false;
                if (d.ShowDialog(this) == DialogResult.OK) SetPick(d.SelectedPath);
            }
        }

        void ChooseFile()
        {
            using (OpenFileDialog d = new OpenFileDialog())
            {
                d.Title = "Choose your inFAMOUS 2 disc image or PSN package";
                d.Filter = "Disc image or PSN package (*.iso;*.pkg)|*.iso;*.pkg|All files (*.*)|*.*";
                if (d.ShowDialog(this) == DialogResult.OK) SetPick(d.FileName);
            }
        }

        void OnDragEnter(object sender, DragEventArgs e)
        {
            e.Effect = state != State.Working && e.Data.GetDataPresent(DataFormats.FileDrop) ? DragDropEffects.Copy : DragDropEffects.None;
        }

        void OnDragDrop(object sender, DragEventArgs e)
        {
            string[] f = e.Data.GetData(DataFormats.FileDrop) as string[];
            if (f == null || f.Length == 0) return;
            if (f[0].EndsWith(".zip", StringComparison.OrdinalIgnoreCase) && File.Exists(f[0])) { AddHd(f[0]); return; }   // the HD pack's zip
            SetPick(f[0]);
        }

        // ---------------------------------------------------------- (GitHub #152 #166) the HD texture pack

        // The line under the switch: the pack found (and where: the folder the game reads), being added, waiting for
        // the install, or not there ("Download it", "Add its zip").
        void HdShow()
        {
            if (hdPack == null) return;
            string folder;
            int n = HdCheck.PackFiles(repo, out folder);
            string text, get = null, add = null;
            if (hdBusy) text = string.Format("Adding the HD pack to {0}... {1}%", Path.Combine(repo, "hdtex"), hdPct);
            else if (n > 0)
            {
                text = string.Format("HD pack installed: {0} textures in {1}", n, folder);
                if (TextRenderer.MeasureText(text, Theme.Small).Width > hdPack.Width * 2 - S(20)) text = string.Format("HD pack installed: {0} textures", n);
            }
            else if (hdZip != null) text = "The HD pack (" + Path.GetFileName(hdZip) + ") is added when the install ends.";
            else
            {
                get = "Download it"; add = "add its zip";
                text = "The HD pack is a separate download (about 900 MB): " + get + ", then " + add + " (or drop it here).";
            }
            hdPack.Text = text;
            hdPack.Links.Clear();
            if (get != null) hdPack.Links.Add(text.IndexOf(get, StringComparison.Ordinal), get.Length, "get");
            if (add != null) hdPack.Links.Add(text.IndexOf(add, StringComparison.Ordinal), add.Length, "add");
            if (get == null && add == null) hdPack.LinkArea = new LinkArea(0, 0);
        }

        void ChooseHdZip()
        {
            using (OpenFileDialog d = new OpenFileDialog())
            {
                d.Title = "Choose the HD texture pack's zip (the one you downloaded)";
                d.Filter = "HD texture pack (*.zip)|*.zip|All files (*.*)|*.*";
                if (d.ShowDialog(this) == DialogResult.OK) AddHd(d.FileName);
            }
        }

        // The pack's zip into the port's hdtex folder now, or (no port yet) when the install ends; the switch goes on.
        void AddHd(string zip)
        {
            if (hdBusy) return;
            if (state == State.Working || repo == null || !Util.HasPort(repo))
            {
                hdZip = zip; hdBox.Checked = true; HdShow();
                return;
            }
            hdZip = null; hdBusy = true; hdPct = 0;
            big.Enabled = again.Enabled = false;
            HdShow();
            HdCheck.AddZip(zip, repo,
                p => Post(delegate { hdPct = (int)(p * 100); HdShow(); }),
                err => Post(delegate
                {
                    hdBusy = false;
                    big.Enabled = again.Enabled = true;
                    if (err == null) hdBox.Checked = true;   // saves PS3_HDTEX=1 (CheckedChanged)
                    HdShow();
                    if (err != null) MessageBox.Show(this, "The HD pack was not added: " + err, Title, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }));
        }

        // A file Setup needs only now: the disc key of an encrypted image, a PSN copy's license. Its path goes to
        // ps3tool; Setup never reads it.
        string AskFile(string title, string filter)
        {
            using (OpenFileDialog d = new OpenFileDialog())
            {
                d.Title = title;
                d.Filter = filter;
                return d.ShowDialog(this) == DialogResult.OK ? d.FileName : null;
            }
        }

        bool AskKey(string what)
        {
            if (what == "disc-key")
            {
                string f = AskFile("Your disc image is encrypted: choose its disc key (.dkey or .ird)", "Disc key (*.dkey;*.key;*.ird;*.txt)|*.dkey;*.key;*.ird;*.txt|All files (*.*)|*.*");
                if (f == null) return false;
                discKey = f;
                return true;
            }
            string r = AskFile("Your PSN copy is unlocked with its license: choose your .rap file", "License (*.rap)|*.rap|All files (*.*)|*.*");
            if (r == null) return false;
            rap = r;
            return true;
        }

        // The one plain line when "Optimise for this PC" was on but could not be used (setup_build.ps1's
        // "  pgo: not used: <why>"): the game is the normal build, Setup did not fail.
        string PgoLine()
        {
            if (pgoUsed || string.IsNullOrEmpty(pgoWhy)) return "";
            return " The optimised build didn't work this time (" + pgoWhy.TrimEnd('.') + "), so the game was built the normal way.";
        }

        // The "Optimise for this PC" choice, kept in the game folder for the next Install or Update.
        static string NoPgoMark(string r) { return Path.Combine(r, "work\\setup-no-pgo"); }

        void RememberPgo(bool on)
        {
            if (repo == null) return;
            string m = NoPgoMark(repo);
            try
            {
                if (on) { if (File.Exists(m)) File.Delete(m); }
                else { Directory.CreateDirectory(Path.GetDirectoryName(m)); File.WriteAllText(m, "Setup's \"Optimise for this PC\" was off\r\n"); }
            }
            catch (Exception) { }
        }

        void Fail(string reason)
        {
            if (backup != null)
            {
                FinishUpdate(false);
                reason += " Your saves and the game you had are kept.";
            }
            // (GitHub #169) a bug in Setup: how to report it, where the player looks
            if (reason.IndexOf("Setup ran into a bug", StringComparison.Ordinal) >= 0 && reason.IndexOf("Copy log", StringComparison.Ordinal) < 0)
                reason += " Press Copy log (below) and paste it into a GitHub issue.";
            failReason = reason;
            Native.KeepAwake(false);
            SetState(State.Failed);
            line.Text = reason;
            line.ForeColor = Theme.Bad;
            AddLog("== stopped: " + reason);
            ExitCode = 1;
            // the window's whole log, also where it can be found after the window is gone (%TEMP%)
            try { File.WriteAllLines(Path.Combine(Path.GetTempPath(), "inFAMOUS2-port-setup-failed.log"), log.ToArray()); } catch (Exception) { }
            if (opt.ExitWhenDone) CloseSoon();
        }

        void ToggleLog()
        {
            showLog = !showLog;
            ClientSize = new Size(ClientSize.Width, S(BaseH) + (showLog ? S(LogH) : 0));
            details.Text = showLog ? "Hide details" : "Details";
            logDirty = true;
            ShowLogTail();
        }

        void OnBig()
        {
            if (state == State.Done) Play();
            else Install();
        }

        // ---------------------------------------------------------- Install: everything, in order

        void Install()
        {
            if (job != null) return;
            bool installed = repo != null && Util.IsDisc(Path.Combine(repo, "game\\disc"));
            if (!(pick != null && pick.Ok) && !installed && !(opt.Disc != null && Util.IsSource(opt.Disc)) && !searching)
            {
                line.Text = pick != null && pick.Text.Length > 0 ? pick.Text + " Choose your game: its folder, its .iso or its .pkg file (or drop it on this window)."
                                                                : "Choose your game first: its folder, its .iso or its .pkg file (or drop it on this window).";
                line.ForeColor = Theme.Bad;
                line.Visible = true;
                return;
            }
            failReason = null;
            SetState(State.Working);
            bar.Value = 0;
            Native.KeepAwake(true);
            if (repo == null)
            {
                target = string.IsNullOrEmpty(opt.Folder) ? Util.DefaultTarget(exeDir) : Path.GetFullPath(opt.Folder);
                string driveNote = string.IsNullOrEmpty(opt.Folder) ? Util.LinkNote(exeDir, target) : null;   // GitHub issue #2
                if (!Util.HasPort(target)) { BeginLog(null); if (driveNote != null) AddLog(driveNote); StartDownload(false); return; }   // a new install
                repo = target;
            }
            StartUpdate();
        }

        // The port is here already: the player's saves backed up, the newest code over the old (in place),
        // then the normal build; FinishUpdate puts the saves (and, if the build fails, the old game) back.
        void StartUpdate()
        {
            target = repo;
            BeginLog(null);
            Status("Backing up your saves\u2026");
            string root = repo;
            ThreadPool.QueueUserWorkItem(delegate          // a 130 MB copy: off the window's thread
            {
                SaveBackup b = null;
                string err = null;
                string[] tr = null;
                try { b = new SaveBackup(root); } catch (Exception ex) { err = Util.Describe(ex); tr = Util.TraceLines(ex); }
                Post(delegate { if (tr != null) foreach (string l in tr) AddLog(l); BackedUp(b, err); });
            });
        }

        void BackedUp(SaveBackup b, string err)
        {
            if (b == null) { Fail("Setup could not back up your saves (" + err + "), so it changed nothing."); return; }
            backup = b;
            AddLog("saves backed up to " + backup.Dir + " (" + backup.Files + " files, and the game as it is)");
            gitClone = Directory.Exists(Path.Combine(repo, ".git")) || File.Exists(Path.Combine(repo, ".git"));
            if (gitClone)
            {
                // a git clone gets its code from git; Setup only rebuilds it
                AddLog("a git clone: the newest code comes with git pull");
                FindThenCheck();
                return;
            }
            if (Headless.ByLauncher())
            {
                // started by RecompLauncher (its Skip Easy Setup, or Repair / update in the launcher window): RecompLauncher
                // installs and updates this folder from the releases itself, so Setup downloads nothing and only builds
                AddLog("started by RecompLauncher, which keeps this folder up to date: Setup only builds the game");
                FindThenCheck();
                return;
            }
            StartDownload(true);
        }

        void StartDownload(bool update)
        {
            ResetProgress();
            updating = update;
            AddLog(update ? "> the newest port over " + target : "> download the port into " + target);
            Status(update ? "Getting the newest version\u2026" : "Downloading the game's build files\u2026");
            PortDownload d = new PortDownload(target, update);
            jobKind = JobKind.Download;
            job = d;
            d.Start();
        }

        // Built or not, after an update: the old game back if the new one was not built, the saves reapplied.
        void FinishUpdate(bool built)
        {
            if (backup == null) return;
            SaveBackup b = backup;
            backup = null;
            List<string> notes = new List<string>();
            try
            {
                if (built) b.DropGame();
                else notes.Add(b.RestoreGame());
            }
            catch (Exception ex) { notes.Add("could not put the previous game back from " + b.Dir + ": " + ex.Message); }
            try { notes.Add(b.Reapply()); }
            catch (Exception ex) { notes.Add("could not reapply the saves from " + b.Dir + ": " + ex.Message); }
            foreach (string n in notes)
            {
                AddLog(n);
                if (setupLog != null) { try { File.AppendAllText(setupLog, n + "\r\n"); } catch (Exception) { } }
            }
        }

        void DownloadEnded(int code)
        {
            if (code != 0 || !Util.PortComplete(target)) { Fail(failReason ?? "The download stopped. Check the internet connection, then press Try again."); return; }
            // keep a copy of Setup.exe in the game folder, for next time
            try
            {
                string dst = Path.Combine(target, "Setup.exe");
                if (!Util.SamePath(dst, Application.ExecutablePath)) File.Copy(Application.ExecutablePath, dst, true);
            }
            catch (Exception) { }
            repo = target;
            FindThenCheck();
        }

        // The game: given, the one linked before (game\disc), in RPCS3's game list, or asked for in one small dialog;
        // then the checks. RPCS3 is optional: when it is here, its update and firmware files save a download.
        void FindThenCheck()
        {
            Status("Looking for your game\u2026");
            bar.Value = 0;
            if (searching) { After(300, FindThenCheck); return; }
            string rp = opt.NoRpcs3 ? null : opt.Rpcs3 ?? (rpcs3 != null && File.Exists(Path.Combine(rpcs3, "rpcs3.exe")) ? rpcs3 : null) ?? foundRpcs3;
            if (rp != null && !File.Exists(Path.Combine(rp, "rpcs3.exe"))) rp = null;
            rpcs3 = rp;
            string linked = repo != null ? Path.Combine(repo, "game\\disc") : null;
            string dc = (pick != null && pick.Ok ? pick.Path : null) ?? (Util.IsSource(opt.Disc) ? opt.Disc : null) ?? (Util.IsDisc(linked) ? linked : null) ??
                        (rp != null ? Util.DetectDisc(rp) : null);
            if (!Util.IsSource(dc)) { Fail("Setup needs your game: choose its folder, its .iso or its .pkg file (or drop it on this window), then press Try again."); return; }
            disc = dc;
            // a PSN copy inside an RPCS3 folder: that RPCS3 holds its license (GitHub #40)
            string owner = Util.Rpcs3OfGame(disc);
            if (owner != null && !opt.NoRpcs3 && opt.Rpcs3 == null && (rpcs3 == null || !Util.SamePath(owner, rpcs3))) rpcs3 = owner;
            AddLog("RPCS3: " + (rpcs3 ?? "not used (the game's update and the firmware files come from Sony's servers)"));
            AddLog("game: " + disc);
            Status("Checking your PC and your game\u2026");
            string root = repo, d1 = disc, r1 = rpcs3, k1 = discKey, p1 = rap;
            ThreadPool.QueueUserWorkItem(delegate
            {
                string err;
                int before = Checker.Unblocked;
                List<Row> rows = Checker.Run(root, d1, r1, k1, p1, out err);
                int unblocked = Checker.Unblocked - before;
                string[] tr = err != null ? Checker.Trace : null;
                Post(delegate
                {
                    if (unblocked > 0) AddLog("Windows had marked " + unblocked + " of the port's files as downloaded from the internet: unblocked them");
                    if (tr != null) foreach (string l in tr) AddLog(l);
                    Checked(rows, err);
                });
            });
        }

        string Ask(bool askRpcs3, string why)
        {
            using (AskDialog d = new AskDialog(askRpcs3, why, Icon))
                return d.ShowDialog(this) == DialogResult.OK ? d.Result : null;
        }

        // One line, and only for what the player must fix; a wrong folder is asked for again.
        void Checked(List<Row> rows, string err)
        {
            if (err != null) { Fail(Checker.Blocked ? err + "." : "Setup could not run its checks: " + err); return; }
            foreach (Row r in rows) AddLog(string.Format("  {0,-5} {1}: {2}", r.Ok == true ? "ok" : r.Ok == false ? "MISS" : "note", r.Name, r.Detail));
            foreach (Row r in rows)
            {
                if (r.Ok != false) continue;
                string n = r.Name;
                if (n == "64-bit Windows" || n == "Processor" || n == "Vulkan graphics driver") { Fail("This PC can't run the game: " + r.Detail + "."); return; }
                if (n == "Disc key" || n == "License (.rap)")
                {
                    if (AskKey(n == "Disc key" ? "disc-key" : "rap")) { FindThenCheck(); return; }
                    Fail(n == "Disc key" ? "An encrypted disc image needs its disc key (a .dkey or .ird file). Press Try again to choose it, or choose your game's decrypted folder instead."
                                         : "The PSN version needs your license for it (a .rap file). Press Try again to choose it.");
                    return;
                }
                if (n.StartsWith("Game disc", StringComparison.Ordinal) || n == "Game (digital)" || n == "Game folder" || n == "Game package (PSN)" || n == "Game files" || n == "Digital game")
                {
                    Fail(char.ToUpper(r.Detail[0]) + r.Detail.Substring(1).TrimEnd('.') + ". Choose your game (or drop it on this window), then press Try again.");
                    return;
                }
                if (n.StartsWith("RPCS3", StringComparison.Ordinal))
                {
                    // (no check asks for RPCS3 any more: it is optional. One that does is answered by going on without it)
                    rpcs3 = Ask(true, "RPCS3 is not where Setup thought. It is optional: show where rpcs3.exe is, or cancel to go on without it.");
                    if (rpcs3 == null) opt.NoRpcs3 = true;
                    FindThenCheck();
                    return;
                }
                if (n == "Port folder's drive" || n == "Game folder's drive") { Fail(char.ToUpper(r.Detail[0]) + r.Detail.Substring(1) + "."); return; }   // GitHub issue #2
                if (n == "License in RPCS3" || n == "Digital game") { Fail(char.ToUpper(r.Detail[0]) + r.Detail.Substring(1) + "."); return; }   // GitHub #40
                Fail(n + ": " + r.Detail);
                return;
            }
            StartBuild();
        }

        void StartBuild()
        {
            string script = Path.Combine(repo, "tools\\setup_build.ps1");
            Dictionary<string, string> env = null;
            if (opt.OnlyCache)
            {
                // test: only the downloaded tools; this PC's own installs are out of sight
                env = new Dictionary<string, string>();
                env["PORT_ONLY_CACHE"] = "1";
                env["Path"] = Util.WindowsPath();
            }
            else Util.RefreshPath();
            // pressing Install accepts Microsoft's license (the line under the button says so)
            bool pgo = true;   // (2026-12-07) always: -Pgo now only names the shipped profile's build (no training run)
            RememberPgo(pgo);
            string cmd = Util.PowerShellFile(script, false) + " -Source " + Util.Arg(disc) + (rpcs3 != null ? " -Rpcs3 " + Util.Arg(rpcs3) : "") +
                         (discKey != null ? " -DiscKey " + Util.Arg(discKey) : "") + (rap != null ? " -Rap " + Util.Arg(rap) : "") +
                         (opt.NoShortcut ? " -NoShortcut" : "") + (opt.NoCleanup ? "" : " -Cleanup") + (pgo ? " -Pgo" : "");
            if (opt.TestFailBuild)
            {
                // test: the port's tools can't be downloaded (an address nothing answers), so the build stops at step 2
                if (env == null) env = new Dictionary<string, string>();
                env["PORT_SETUP_RELEASES"] = "http://127.0.0.1:9";
                env["PORT_SLIM_ASSETS"] = "";
            }
            ResetProgress();
            compileLog = Path.Combine(repo, "work\\logs\\compile.log");
            Status("Getting ready\u2026");
            setupLog = Path.Combine(repo, "work\\setup.log");
            BeginLog(setupLog);
            if (opt.TestFailBuild) AddLog("(test: the build fails on purpose at step 2: the port's tools can't be downloaded)");
            AddLog("RPCS3: " + (rpcs3 ?? "not used"));
            AddLog("game: " + disc + (pick != null && pick.Ok ? " (" + pick.Text + ")" : ""));
            AddLog("optimise for this PC: " + (pgo ? "yes (-Pgo)" : "no"));
            jobKind = JobKind.Build;
            AddLog("> setup_build.ps1" + (opt.OnlyCache ? " (PORT_ONLY_CACHE=1, Windows-only PATH)" : ""));
            Job j = new Job();
            try { j.Start(Util.PowerShellExe(), cmd, repo, env); }
            catch (Exception ex) { foreach (string l in Util.TraceLines(ex)) AddLog(l); CloseLogFile(); Fail("Setup could not start PowerShell: " + Util.Describe(ex)); return; }
            job = j;
        }

        // ---------------------------------------------------------- progress

        // How much of the whole build each step of setup_build.ps1 is (percent, on the test PC).
        // (v0.6.0) step 2 = the port's tools (110 MB), step 3 = the game copied in + Sony's update and firmware (433 MB)
        static readonly double[] StepWeight = { 0, 1, 3, 30, 1, 0, 0, 1, 62, 1, 1 };
        // With "Optimise for this PC" (-Pgo, 12 steps): 8 = translate + the training build, 9 = the training
        // (the game plays by itself), 10 = the final compile.
        static readonly double[] StepWeightPgo = { 0, 1, 3, 17, 1, 0, 0, 1, 30, 25, 20, 1, 1 };
        static readonly double[] DownloadWeight = { 0, 3, 10, 72, 15 };
        // tools\rebuild_win.py's own steps inside step 8 ("[ppu]", ...), and their share of it.
        static readonly string[] SubNames = { "inputs", "port", "firmware", "ppu", "spu", "jobs", "compile" };
        static readonly double[] SubWeight = { 0.5, 0.5, 5, 55, 1, 7, 31 };
        // What moves while a long step runs (tools/rebuild_win.py): "  step: <plain words> (about N minutes)" when one of
        // its steps starts, then every 5 seconds "  progress: <n>% <plain words>: <k of N ...>, <m:ss> so far".
        string stepText, subDetail;      // the running step in plain words; its last heartbeat's detail
        double subFrac;                  // how far that step is (its heartbeat's percentage)
        DateTime buildStart = DateTime.UtcNow;
        const string Dots = "\u2026";
        const int ToolsStep = 2, CompileStep = 8, PgoSteps = 12, TrainStep = 9, FinalCompileStep = 10;

        bool PgoFlow() { return jSteps == PgoSteps; }
        // a step whose rebuild_win.py lines ("[compile]") and ninja lines in the compile log move the bar
        bool Compiling(int st) { return st == CompileStep || (PgoFlow() && st == FinalCompileStep); }

        void ResetProgress()
        {
            jStep = 0; jSteps = 1; jFrac = 0; bSub = -1; ninjaDone = ninjaTotal = 0; shownFrac = 0;
            stepText = subDetail = null; subFrac = 0; buildStart = DateTime.UtcNow;
            failReason = null; sawDone = false; compilePos = -1; playerNote = null; pgoUsed = false; pgoWhy = null; needFile = null; progWhat = null;
        }

        void ShowPlayerNote(string note)
        {
            playerNote = note;
            if (state != State.Working) return;
            line.Text = note ?? "";
            line.ForeColor = Theme.Dim;
            line.Visible = note != null;
        }

        void JobLine(string line)
        {
            AddLog(line);
            string t = line.Trim();
            int k, n;
            if (t.StartsWith("== [", StringComparison.Ordinal))
            {
                int slash = t.IndexOf('/'), close = t.IndexOf(']');
                if (slash > 4 && int.TryParse(t.Substring(4, slash - 4), out n)) { jStep = n; jFrac = 0; bSub = -1; ninjaTotal = 0; stepText = subDetail = null; subFrac = 0; }
                if (slash > 0 && close > slash && int.TryParse(t.Substring(slash + 1, close - slash - 1), out n)) jSteps = n;
                if (playerNote != null) ShowPlayerNote(null);
            }
            else if (t.StartsWith("== FAILED:", StringComparison.Ordinal)) failReason = t.Substring(10).Trim();
            else if (t.StartsWith("== done", StringComparison.Ordinal)) sawDone = true;
            else if (t.StartsWith("error:", StringComparison.Ordinal)) failReason = t.Substring(6).Trim();
            else if (t.StartsWith("progress:", StringComparison.Ordinal))
            {
                int pct = Util.Percent(t); if (pct >= 0) jFrac = pct / 100.0; progWhat = t.Substring(9);
                if (jobKind == JobKind.Build && Compiling(jStep) && bSub >= 0 && pct >= 0)
                {
                    // a heartbeat of the running step: "<n>% <plain words>: <detail>, <m:ss> so far"
                    subFrac = Math.Max(subFrac, pct / 100.0);
                    int at = progWhat.IndexOf('%');
                    string rest = at >= 0 ? progWhat.Substring(at + 1).Trim() : "";
                    string name = StepName();
                    if (name != null && rest.StartsWith(name, StringComparison.Ordinal)) rest = rest.Substring(name.Length).TrimStart(':', ',', ' ');
                    subDetail = rest.Length > 0 ? rest : null;
                }
            }
            else if (jobKind == JobKind.Build && t.StartsWith("step:", StringComparison.Ordinal)) { stepText = t.Substring(5).Trim(); subDetail = null; subFrac = 0; }
            else if (jobKind == JobKind.Build && t.StartsWith("needs:", StringComparison.Ordinal)) needFile = t.Substring(6).Trim();
            else if (jobKind == JobKind.Build && t.StartsWith("compile log:", StringComparison.Ordinal))
            {
                // setup_build.ps1 -Pgo: the training build logs to compile-build-train.log, the game to compile.log
                string rel = t.Substring(12).Trim();
                if (rel.Length > 0 && repo != null) { compileLog = Path.Combine(repo, rel); compilePos = -1; }
            }
            else if (jobKind == JobKind.Build && t.StartsWith("player-note:", StringComparison.Ordinal)) ShowPlayerNote(t.Substring(12).Trim());
            else if (jobKind == JobKind.Build && t.StartsWith("pgo: used", StringComparison.Ordinal)) pgoUsed = true;
            else if (jobKind == JobKind.Build && t.StartsWith("pgo: not used:", StringComparison.Ordinal)) pgoWhy = t.Substring(14).Trim();
            else if (jobKind == JobKind.Build && Compiling(jStep) && t.Length > 2 && t[0] == '[' && t[t.Length - 1] == ']' &&
                     Array.IndexOf(SubNames, t.Substring(1, t.Length - 2)) >= 0)
            {
                bSub = Array.IndexOf(SubNames, t.Substring(1, t.Length - 2));
                stepText = subDetail = null; subFrac = 0;
                if (bSub == SubNames.Length - 1)
                {
                    // the compile writes to work\logs\compile.log: follow ninja's [k/N] there from here on
                    ninjaTotal = 0;
                    try { compilePos = File.Exists(compileLog) ? new FileInfo(compileLog).Length : 0; } catch (Exception) { compilePos = 0; }
                }
            }
            else if (Util.Ninja(t, out k, out n)) jFrac = k / (double)n;
        }

        void TailCompileLog()
        {
            if (!Compiling(jStep) || bSub != SubNames.Length - 1 || compilePos < 0) return;
            try
            {
                using (FileStream fs = new FileStream(compileLog, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                {
                    if (fs.Length < compilePos) compilePos = 0;
                    if (fs.Length == compilePos) return;
                    fs.Seek(compilePos, SeekOrigin.Begin);
                    int want = (int)Math.Min(fs.Length - compilePos, 8 << 20), got = 0, r;
                    byte[] buf = new byte[want];
                    while (got < want && (r = fs.Read(buf, got, want - got)) > 0) got += r;
                    int last = got > 0 ? Array.LastIndexOf(buf, (byte)'\n', got - 1) : -1;
                    if (last < 0) { if (got == (8 << 20)) compilePos += got; return; }
                    int start = 0;
                    for (int i = 0; i <= last; i++)
                    {
                        if (buf[i] != '\n') continue;
                        int s0 = start;
                        while (s0 < i && buf[s0] == ' ') s0++;   // (build_module.py's "  [k/N] <file>" lines)
                        if (buf[s0] == '[' && i - s0 > 4)
                        {
                            int k, n;
                            if (Util.Ninja(Encoding.ASCII.GetString(buf, s0, Math.Min(32, i - s0)), out k, out n)) { ninjaDone = k; ninjaTotal = n; }
                        }
                        start = i + 1;
                    }
                    compilePos += last + 1;
                }
            }
            catch (Exception) { }
        }

        double JobFraction() { return JobFraction(false); }

        // end = true: where the bar will be when the running step (or rebuild_win.py step) is over
        double JobFraction(bool end)
        {
            double[] w = jobKind == JobKind.Download ? DownloadWeight : PgoFlow() ? StepWeightPgo : StepWeight;
            if (jStep < 1 || jSteps + 1 != w.Length) return 0;
            int st = Math.Min(jStep, jSteps);
            double done = 0;
            for (int i = 1; i < st; i++) done += w[i];
            double f = end ? 1 : jFrac;
            bool last = bSub == SubNames.Length - 1;
            double sf = last && ninjaTotal > 0 ? Math.Max(subFrac, ninjaDone / (double)ninjaTotal) : subFrac;   // the heartbeat, or the compile log
            if (end) sf = 1;
            if (jobKind == JobKind.Build && PgoFlow() && st == FinalCompileStep)
                f = last ? sf : 0;   // only "[compile]" here
            else if (jobKind == JobKind.Build && st == CompileStep)
            {
                f = 0;
                if (bSub >= 0)
                {
                    double d = 0;
                    for (int j = 0; j < bSub; j++) d += SubWeight[j];
                    d += SubWeight[bSub] * Math.Min(1, sf);
                    f = d / 100.0;
                }
                else if (end) f = SubWeight[0] / 100.0;
            }
            return (done + w[st] * Math.Min(1, f)) / 100.0;
        }

        // The running step in plain words, without its "(about N minutes)"
        string StepName()
        {
            if (stepText == null) return null;
            int par = stepText.LastIndexOf(" (", StringComparison.Ordinal);
            return par > 0 ? stepText.Substring(0, par) : stepText;
        }

        // "about 6 minutes left": the time so far against how far the bar is, leaning on the test PC's time at the start
        string TimeLeft(double v)
        {
            double el = (DateTime.UtcNow - buildStart).TotalSeconds;
            double nominal = (PgoFlow() ? 22 : 12.5) * 60;
            double k = Math.Max(0, Math.Min(1, v * 2.5));
            double rem = (1 - v) * ((1 - k) * nominal + k * (v > 0.01 ? el / v : nominal));
            if (rem < 50) return "less than a minute left";
            int m = (int)Math.Ceiling(rem / 60.0);
            return m == 1 ? "about a minute left" : "about " + m + " minutes left";
        }

        // One short line: "Downloading tools... 45%", "Building... 3 of 7", "Cleaning up...".
        string StatusText()
        {
            if (jobKind == JobKind.Download) return (updating ? "Getting the newest version\u2026 " : "Downloading the game's build files\u2026 ") + (int)(JobFraction() * 100) + "%";
            if (jStep < ToolsStep) return "Getting ready\u2026";
            if (jStep == ToolsStep) return "Downloading the port's tools\u2026 " + (int)(jFrac * 100) + "%";
            // step 3: the game copied or extracted in (tools\game_source.py), then Sony's update and firmware (tools\sony_files.py)
            if (jStep == ToolsStep + 1 && jFrac > 0 && jFrac < 1 && progWhat != null)
            {
                if (progWhat.IndexOf("Sony", StringComparison.Ordinal) >= 0) return "Downloading your game's update from Sony\u2026 " + (int)(jFrac * 100) + "%";
                if (progWhat.IndexOf("extracting", StringComparison.Ordinal) >= 0) return "Extracting your disc image\u2026 " + (int)(jFrac * 100) + "%";
                if (progWhat.IndexOf("copying", StringComparison.Ordinal) >= 0) return "Copying your game into the port's folder\u2026 " + (int)(jFrac * 100) + "%";
            }
            if (PgoFlow() && jStep == TrainStep && playerNote != null) return "Training the build on your PC\u2026 " + (int)(jFrac * 100) + "%";
            if (Compiling(jStep) && StepName() != null) return StepName() + Dots;   // (tools/rebuild_win.py's "step:" line)
            // the last step cleans up (10 of 10, or 12 of 12 with -Pgo); 3 .. last-1 build
            if (jStep < jSteps) return string.Format("Building\u2026 {0} of {1}", jStep - ToolsStep, jSteps - ToolsStep - 1);
            return "Cleaning up\u2026";
        }

        void OnPump()
        {
            if (job == null) return;
            IJob j = job;
            string ln;
            int count = 0;
            while (count < 4000 && j.Lines.TryDequeue(out ln)) { count++; JobLine(ln); }
            if (jobKind == JobKind.Build) TailCompileLog();
            double v = JobFraction();
            // never backwards in a build (with -Pgo, step 8 may compile twice: with the last training, then a training build)
            if (jobKind == JobKind.Build)
            {
                // The bar never stands still: it eases to the real value, and while no news comes it walks slowly towards
                // the end of the running step without reaching it (and never goes backwards).
                double end = JobFraction(true);
                if (v > shownFrac) shownFrac += Math.Max(0.0005, (v - shownFrac) * 0.3);
                else if (end > shownFrac) shownFrac += (end - shownFrac) * 0.0015;
                v = shownFrac = Math.Min(shownFrac, Math.Max(v, end));
            }
            bar.Value = v;
            status.Text = StatusText();
            if (jobKind == JobKind.Build && state == State.Working && playerNote == null && jStep >= 1)
            {
                // under the bar: what the running step is at, and about how long the whole build still takes
                line.Text = (subDetail != null && Compiling(jStep) ? subDetail + " " + (char)0x00b7 + " " : "") + TimeLeft(v);
                line.ForeColor = Theme.Dim;
                line.Visible = true;
            }
            if (jobKind == JobKind.Build) Text = (int)(v * 100) + "% - " + Title;
            ShowLogTail();
            if (j.Exited && j.Lines.IsEmpty)
            {
                job = null;
                AddLog("[exit code " + j.ExitCode + "]");
                CloseLogFile();
                ShowLogTail();
                if (jobKind == JobKind.Download) DownloadEnded(j.ExitCode);
                else BuildEnded(j.ExitCode);
            }
        }

        CheckBox PrivacyBox(string text, bool on)
        {
            var b = new ComicCheck();
            b.Text = text;
            b.Font = Theme.Body; b.ForeColor = Theme.Text; b.BackColor = Theme.Bg;
            b.FlatStyle = FlatStyle.Flat;
            b.FlatAppearance.BorderColor = Theme.Dim;
            b.FlatAppearance.CheckedBackColor = Theme.Bg;
            b.FlatAppearance.MouseOverBackColor = Theme.Bg;
            b.FlatAppearance.MouseDownBackColor = Theme.Bg;
            b.AutoSize = true; b.UseMnemonic = false; b.Cursor = Cursors.Hand;
            b.Checked = on;
            return b;
        }

        void BuildEnded(int code)
        {
            Native.KeepAwake(false);
            // (GitHub #40) built, but the game is gone (setup_build.ps1 checks at its end too: "antivirus: ..."): never
            // "Ready to play" without it. An update gets the game it had back (Fail -> FinishUpdate(false)).
            if ((code == 0 && sawDone) || (failReason != null && failReason.StartsWith("antivirus:", StringComparison.Ordinal)))
            {
                List<string> gone = Util.MissingGameFiles(repo);
                if (gone.Count > 0)
                {
                    AddLog("game files missing after the build: " + string.Join(", ", gone.ToArray()));
                    Fail(Util.MissingGameHelp(repo, gone, false));
                    if (!opt.ExitWhenDone) MessageBox.Show(this, Util.MissingGameHelp(repo, gone, true), Title, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    return;
                }
            }
            if (code == 0 && sawDone)
            {
                bar.Value = 1;
                ExitCode = 0;
                FinishUpdate(true);
                HdCheck.Save(repo, hdBox.Checked);   // (hdtex) after the player's settings.ini is back
                HdCheck.IniSet(repo, "PS3_DISCORD", dcBox.Checked);        // (privacy) the two choices, the same way
                HdCheck.IniSet(repo, "PS3_UPDATE_CHECK", upBox.Checked);
                SetState(State.Done);
                if (opt.Update) line.Text = "Updated" + (string.IsNullOrEmpty(opt.To) ? "" : " to " + opt.To) + (pgoUsed ? ", optimised" : "") +
                                            ". Your saves, settings, mods and controls are kept." + PgoLine();
                if (hdZip != null) { AddHd(hdZip); return; }   // (GitHub #166) the pack's zip given before the port was here
                if (opt.ExitWhenDone) CloseSoon();
                return;
            }
            if (needFile != null && ((needFile.StartsWith("rap", StringComparison.Ordinal) && rap == null) || (needFile == "disc-key" && discKey == null)))
            {
                string what = needFile.StartsWith("rap", StringComparison.Ordinal) ? "rap" : "disc-key";
                if (AskKey(what)) { Native.KeepAwake(true); SetState(State.Working); StartBuild(); return; }
            }
            Fail("The build stopped: " + (failReason ?? (code == 0 ? "it ended without finishing" : "exit code " + code)) +
                 ". Press Try again, or Copy log for a bug report.");
        }

        // ---------------------------------------------------------- the log (behind "Details")

        void BeginLog(string logPath)
        {
            CloseLogFile();
            if (logPath != null)
            {
                try
                {
                    Directory.CreateDirectory(Path.GetDirectoryName(logPath));
                    logFile = new StreamWriter(new FileStream(logPath, FileMode.Create, FileAccess.Write, FileShare.ReadWrite), new UTF8Encoding(false));
                    logFile.AutoFlush = true;
                    foreach (string l in log) logFile.WriteLine(l);
                }
                catch (Exception) { logFile = null; }
            }
            AddLog(string.Format("Setup.exe {0:yyyy-MM-dd HH:mm}, Windows {1}", DateTime.Now, Environment.OSVersion.Version));
        }

        void AddLog(string line)
        {
            log.Add(line);
            if (log.Count > 30000) log.RemoveRange(0, 10000);
            logDirty = true;
            if (logFile != null) { try { logFile.WriteLine(line); } catch (Exception) { } }
        }

        void CloseLogFile()
        {
            if (logFile == null) return;
            try { logFile.Dispose(); } catch (Exception) { }
            logFile = null;
        }

        // The last 200 lines (not while the player is reading in the box).
        void ShowLogTail()
        {
            if (!showLog || !logDirty || logBox.Focused) return;
            logDirty = false;
            int from = Math.Max(0, log.Count - 200);
            logBox.Text = string.Join("\r\n", log.GetRange(from, log.Count - from));
            logBox.SelectionStart = logBox.TextLength;
            logBox.ScrollToCaret();
        }

        void CopyLog()
        {
            string all = string.Join("\r\n", log);
            if (all.Length > 60000) all = "(the start is cut; the whole log is in work\\setup.log)\r\n" + all.Substring(all.Length - 60000);
            try
            {
                Clipboard.SetText(all.Length > 0 ? all : "(empty log)");
                copyLog.Text = "Copied: paste it into a bug report";
                copyLog.LinkArea = new LinkArea(0, copyLog.Text.Length);
                After(3000, delegate { copyLog.Text = "Copy log"; copyLog.LinkArea = new LinkArea(0, 8); });
                Util.OpenUrl(IssuesUrl);
            }
            catch (Exception ex)
            {
                MessageBox.Show(this, "Could not copy the log: " + ex.Message, Title, MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
        }

        // ---------------------------------------------------------- play

        void Play()
        {
            if (repo == null) return;
            string ps1 = Path.Combine(repo, "tools\\play.ps1");
            if (!File.Exists(ps1)) { MessageBox.Show(this, "tools\\play.ps1 is missing in " + repo + ".", Title); return; }
            List<string> gone = Util.MissingGameFiles(repo);   // (GitHub #40) removed since "Ready to play"
            if (gone.Count > 0)
            {
                MessageBox.Show(this, Util.MissingGameHelp(repo, gone, true), Title, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                SetState(State.Failed);
                line.Text = Util.MissingGameHelp(repo, gone, false);
                line.ForeColor = Theme.Bad;
                return;
            }
            try
            {
                // the console starts minimized through the start info (as -WindowStyle Minimized did)
                ProcessStartInfo si = new ProcessStartInfo(Util.PowerShellExe(), Util.PowerShellFile(ps1, true));
                si.UseShellExecute = true;
                si.WindowStyle = ProcessWindowStyle.Minimized;
                si.WorkingDirectory = repo;
                Process.Start(si);
            }
            catch (Exception ex) { MessageBox.Show(this, "Could not start the game: " + ex.Message, Title); }
        }

        // ---------------------------------------------------------- small things

        void Post(MethodInvoker m)
        {
            try { if (IsHandleCreated && !IsDisposed) BeginInvoke(m); } catch (Exception) { }
        }

        void After(int ms, MethodInvoker m)
        {
            System.Windows.Forms.Timer t = new System.Windows.Forms.Timer();
            t.Interval = ms;
            t.Tick += delegate { t.Stop(); t.Dispose(); if (!IsDisposed) m(); };
            t.Start();
        }

        void CloseSoon() { After(2500, delegate { forceClose = true; Close(); }); }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            if (job != null && !job.Exited && !forceClose && e.CloseReason == CloseReason.UserClosing)
            {
                if (MessageBox.Show(this, "Setup is still working.\n\nStop it and close Setup?", Title, MessageBoxButtons.YesNo,
                                    MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes)
                {
                    e.Cancel = true;
                    return;
                }
            }
            if (hdBusy && !forceClose && e.CloseReason == CloseReason.UserClosing &&
                MessageBox.Show(this, "Setup is still adding the HD pack.\n\nStop it and close Setup? (Adding it again later goes on where it stopped.)", Title,
                                MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes)
            {
                e.Cancel = true;
                return;
            }
            if (job != null && !job.Exited) job.Kill();
            artStop = true;
            FinishUpdate(false);      // stopped half-way: the old game and the saves back
            Native.KeepAwake(false);
            CloseLogFile();
            base.OnFormClosing(e);
        }
    }
}
