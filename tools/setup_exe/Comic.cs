// Comic.cs -- the "Living comic" look, shared by the launcher (Launcher.cs, class ComicView) and the Setup wizard
// (SetupWizard.cs, class MainForm and its comic controls): the palette, the red burst, the caption boxes, the striped
// progress bar, the framed art panels, the tabs, the halftone layers and the backdrop used before any art is there.
// Everything is drawn with GDI+ in "design pixels" (the caller's Graphics carries the DPI scale). Fonts: open (SIL OFL) fonts
// from assets/fonts, embedded by build.cmd (class Fonts), so Wine/Proton and every Windows edition look the same. No game art here: the pictures come from the player's own game at run time
// (class LauncherArt in Launcher.cs).
// C# 5 (build.cmd), as SetupWizard.cs.

using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Drawing.Text;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace Inf2Setup
{
    static class Comic
    {
        public static readonly Color Ink = Color.FromArgb(17, 17, 17);
        public static readonly Color Yellow = Color.FromArgb(246, 226, 122);
        public static readonly Color Paper = Color.FromArgb(243, 236, 220);
        public static readonly Color PaperDeep = Color.FromArgb(232, 222, 199);   // a panel's box on the page
        public static readonly Color Red = Color.FromArgb(217, 38, 28);
        public static readonly Color RedHot = Color.FromArgb(240, 62, 44);
        public static readonly Color RedInk = Color.FromArgb(176, 24, 16);         // red text on the paper (6:1)
        public static readonly Color Blue = Color.FromArgb(43, 141, 224);
        public static readonly Color BlueLight = Color.FromArgb(95, 180, 255);
        public static readonly Color BlueInk = Color.FromArgb(18, 84, 160);        // links on the paper (6:1)
        public static readonly Color GreenInk = Color.FromArgb(28, 120, 58);
        public static readonly Color AmberInk = Color.FromArgb(150, 90, 0);
        public static readonly Color Muted = Color.FromArgb(84, 74, 60);           // quiet text on the paper (7:1)
        public static readonly Color Night = Color.FromArgb(12, 11, 10);

        // the PLAY burst's points, percent of its box (b_comic.html's clip-path)
        static readonly float[] BurstPts = { 50, 0, 61, 22, 85, 8, 78, 33, 100, 40, 80, 55, 95, 78, 68, 72, 62, 100, 48, 78,
                                             30, 96, 30, 72, 4, 82, 18, 58, 0, 42, 22, 34, 12, 10, 38, 22 };

        public static FontFamily Family(string name)
        {
            try { return new FontFamily(name); } catch (Exception) { return FontFamily.GenericSansSerif; }
        }

        public static FontFamily Impact { get { return Fonts.Head; } }

        public static GraphicsPath BurstPath(RectangleF r, float grow, float dx, float dy)
        {
            PointF[] p = new PointF[BurstPts.Length / 2];
            float cx = r.X + r.Width / 2, cy = r.Y + r.Height / 2;
            for (int i = 0; i < p.Length; i++)
            {
                float x = r.X + BurstPts[i * 2] / 100f * r.Width, y = r.Y + BurstPts[i * 2 + 1] / 100f * r.Height;
                p[i] = new PointF(cx + (x - cx) * grow + dx, cy + (y - cy) * grow + dy);
            }
            GraphicsPath gp = new GraphicsPath();
            gp.AddPolygon(p);
            return gp;
        }

        // The red burst with its word (PLAY!, INSTALL!...): Impact, a black outline, a hard shadow, the letters spaced as
        // the design's. A long word is made smaller to stay inside the burst. focus: a dashed ring (the keyboard's).
        public static void Burst(Graphics g, RectangleF r, string word, bool hover, bool press, bool enabled, bool focus)
        {
            float grow = press ? 0.98f : hover ? 1.06f : 1f, off = press ? 3f : 0f;
            using (GraphicsPath shadow = BurstPath(r, grow, off + (press ? 2 : 6), off + (press ? 2 : 6)))
            using (SolidBrush sb = new SolidBrush(Color.FromArgb(230, Ink))) g.FillPath(sb, shadow);
            using (GraphicsPath gp = BurstPath(r, grow, off, off))
            {
                Color fill = !enabled ? Color.FromArgb(150, 120, 112) : hover && !press ? RedHot : Red;
                using (SolidBrush rb = new SolidBrush(fill)) g.FillPath(rb, gp);
                using (Pen pen = new Pen(Ink, 3f) { LineJoin = LineJoin.Miter }) g.DrawPath(pen, gp);
                if (focus)
                    using (GraphicsPath inner = BurstPath(r, grow * 0.86f, off, off))
                    using (Pen fp = new Pen(Yellow, 2.5f) { DashPattern = new float[] { 2f, 1.5f } })
                        g.DrawPath(fp, inner);
            }
            if (string.IsNullOrEmpty(word)) return;
            string[] lines = word.Split('\n');
            using (GraphicsPath tp = new GraphicsPath())
            {
                float em = 44f * grow, y = 0;
                foreach (string line in lines)
                {
                    float x = 0;
                    RectangleF lb = RectangleF.Empty;
                    using (GraphicsPath lp = new GraphicsPath())
                    {
                        foreach (char ch in line)
                        {
                            if (ch == ' ') { x += em * 0.3f; continue; }
                            using (GraphicsPath cp = new GraphicsPath())
                            {
                                cp.AddString(ch.ToString(), Impact, 0, em, new PointF(x, y), StringFormat.GenericTypographic);
                                RectangleF cb = cp.GetBounds();
                                lp.AddPath(cp, false);
                                x = cb.Right + 3.5f * grow;
                            }
                        }
                        lb = lp.GetBounds();
                        // each line centred on x = 0
                        using (Matrix m = new Matrix()) { m.Translate(-lb.X - lb.Width / 2, 0); lp.Transform(m); }
                        tp.AddPath(lp, false);
                    }
                    y += em * 1.02f;
                }
                RectangleF b = tp.GetBounds();
                // fit: the text stays inside the burst's middle (60% of its width, 46% of its height)
                float k = Math.Min(1f, Math.Min(r.Width * 0.60f * grow / Math.Max(1f, b.Width), r.Height * 0.46f * grow / Math.Max(1f, b.Height)));
                float cx = r.X + r.Width / 2 + off, cy = r.Y + r.Height / 2 + off + 2;
                using (Matrix m = new Matrix())
                {
                    m.Translate(cx, cy);
                    m.Scale(k, k);
                    m.Translate(-(b.X + b.Width / 2), -(b.Y + b.Height / 2));
                    tp.Transform(m);
                }
                using (Matrix m = new Matrix()) { m.Translate(3, 3); using (GraphicsPath sh = (GraphicsPath)tp.Clone()) { sh.Transform(m); using (SolidBrush ib = new SolidBrush(Ink)) g.FillPath(ib, sh); } }
                using (Pen pen = new Pen(Ink, 4.5f * Math.Max(0.6f, k)) { LineJoin = LineJoin.Round }) g.DrawPath(pen, tp);
                using (SolidBrush wb = new SolidBrush(enabled ? Color.White : Color.FromArgb(225, 225, 225))) g.FillPath(wb, tp);
            }
        }

        // a caption box's height for its text (upper case, as drawn), with room for a bar
        public static float CaptionHeight(Graphics g, string text, Font f, float w, bool bar)
        {
            SizeF sz = g.MeasureString((text ?? "").ToUpperInvariant(), f, (int)Math.Max(10f, w - 30));
            return (float)Math.Ceiling(sz.Height) + 22 + (bar ? 26 : 0);
        }

        // A caption box (the narration's yellow, a white one, a red one for trouble): a hard ink shadow, a 3 px ink
        // border, the text in upper case; pct >= 0: a striped progress bar along its foot (phase moves its stripes).
        public static void Caption(Graphics g, float x, float y, float w, float h, float deg, Color bg, Color fg, string text, Font f,
                                   double pct, float phase)
        {
            GraphicsState st = g.Save();
            g.TranslateTransform(x + w / 2, y + h / 2);
            g.RotateTransform(deg);
            RectangleF r = new RectangleF(-w / 2, -h / 2, w, h);
            using (SolidBrush ib = new SolidBrush(Ink)) g.FillRectangle(ib, r.X + 5, r.Y + 5, r.Width, r.Height);
            using (SolidBrush bb = new SolidBrush(bg)) g.FillRectangle(bb, r);
            using (Pen pen = new Pen(Ink, 3f)) g.DrawRectangle(pen, r.X + 1.5f, r.Y + 1.5f, r.Width - 3, r.Height - 3);
            using (SolidBrush tb = new SolidBrush(fg))
                g.DrawString((text ?? "").ToUpperInvariant(), f, tb, new RectangleF(r.X + 15, r.Y + 9, w - 30, h - 12 - (pct >= 0 ? 26 : 0)));
            if (pct >= 0) Bar(g, new RectangleF(r.X + 17, r.Bottom - 30, w - 34, 18), pct, phase);
            g.Restore(st);
        }

        // the design's progress bar: white, light blue filled with darker blue stripes, a 3 px ink frame
        public static void Bar(Graphics g, RectangleF bar, double frac, float phase)
        {
            frac = Math.Max(0, Math.Min(1, frac));
            g.FillRectangle(Brushes.White, bar);
            RectangleF fill = new RectangleF(bar.X, bar.Y, (float)(bar.Width * frac), bar.Height);
            if (fill.Width > 0)
            {
                using (SolidBrush lb = new SolidBrush(BlueLight)) g.FillRectangle(lb, fill);
                GraphicsState s2 = g.Save();
                g.SetClip(fill, CombineMode.Intersect);
                float start = fill.X - bar.Height - 16 + (phase % 16f);
                using (SolidBrush db = new SolidBrush(Blue))
                    for (float k = start; k < fill.Right; k += 16)
                        g.FillPolygon(db, new PointF[] { new PointF(k, fill.Bottom), new PointF(k + 8, fill.Bottom), new PointF(k + 8 + bar.Height, fill.Y), new PointF(k + bar.Height, fill.Y) });
                g.Restore(s2);
            }
            using (Pen pen = new Pen(Ink, 3f)) g.DrawRectangle(pen, bar.X, bar.Y, bar.Width, bar.Height);
        }

        // A framed picture on the page (a comic panel): black frame, drop shadow, the picture cropped to fill.
        public static void Panel(Graphics g, Image img, Rectangle r, float deg)
        {
            if (img == null) return;
            GraphicsState st = g.Save();
            g.TranslateTransform(r.X + r.Width / 2f, r.Y + r.Height / 2f);
            g.RotateTransform(deg);
            Rectangle box = new Rectangle(-r.Width / 2, -r.Height / 2, r.Width, r.Height);
            using (SolidBrush sb = new SolidBrush(Color.FromArgb(217, 0, 0, 0))) g.FillRectangle(sb, box.X + 6, box.Y + 6, box.Width, box.Height);
            using (SolidBrush ib = new SolidBrush(Ink)) g.FillRectangle(ib, box);
            Rectangle inner = Rectangle.Inflate(box, -5, -5);
            using (ImageAttributes ia = Gfx.Clamp()) Gfx.Cover(g, img, inner, ia);
            g.Restore(st);
        }

        // A tab (the launcher's settings pages): paper with a thin ink line, or (chosen) a yellow caption with a shadow.
        public static void Tab(Graphics g, RectangleF r, string text, Font f, bool chosen, bool hover)
        {
            if (chosen)
            {
                using (SolidBrush ib = new SolidBrush(Ink)) g.FillRectangle(ib, r.X + 3, r.Y + 3, r.Width, r.Height);
                using (SolidBrush yb = new SolidBrush(Yellow)) g.FillRectangle(yb, r);
                using (Pen pen = new Pen(Ink, 2.5f)) g.DrawRectangle(pen, r.X + 1.25f, r.Y + 1.25f, r.Width - 2.5f, r.Height - 2.5f);
            }
            else
            {
                using (SolidBrush pb = new SolidBrush(hover ? Color.FromArgb(250, 240, 200) : PaperDeep)) g.FillRectangle(pb, r);
                using (Pen pen = new Pen(Color.FromArgb(hover ? 255 : 150, Ink), 1.5f)) g.DrawRectangle(pen, r.X + 0.75f, r.Y + 0.75f, r.Width - 1.5f, r.Height - 1.5f);
            }
            using (StringFormat sf = new StringFormat(StringFormat.GenericTypographic))
            {
                sf.Alignment = StringAlignment.Center; sf.LineAlignment = StringAlignment.Center;
                sf.FormatFlags |= StringFormatFlags.NoWrap;
                using (SolidBrush tb = new SolidBrush(chosen || hover ? Ink : Color.FromArgb(70, 62, 50)))
                    g.DrawString(text.ToUpperInvariant(), f, tb, new RectangleF(r.X, r.Y + 1, r.Width, r.Height), sf);
            }
        }

        // The game's name when its logo was not cut out (yet): Impact, white with a thick ink outline.
        public static void TitleText(Graphics g, PointF at, float em)
        {
            using (GraphicsPath tp = new GraphicsPath())
            {
                tp.AddString("inFAMOUS 2", Impact, 0, em, at, StringFormat.GenericTypographic);
                using (Pen pen = new Pen(Ink, em / 11f) { LineJoin = LineJoin.Round }) g.DrawPath(pen, tp);
                g.FillPath(Brushes.WhiteSmoke, tp);
            }
        }

        // A small tilted yellow tag (the wizard's "PC PORT SETUP" under the logo).
        public static void Tag(Graphics g, string text, Font f, PointF at, float deg)
        {
            SizeF sz = g.MeasureString(text, f, PointF.Empty, StringFormat.GenericTypographic);
            GraphicsState st = g.Save();
            g.TranslateTransform(at.X, at.Y);
            g.RotateTransform(deg);
            RectangleF r = new RectangleF(0, 0, sz.Width + 20, sz.Height + 8);
            using (SolidBrush ib = new SolidBrush(Ink)) g.FillRectangle(ib, r.X + 4, r.Y + 4, r.Width, r.Height);
            using (SolidBrush yb = new SolidBrush(Yellow)) g.FillRectangle(yb, r);
            using (Pen pen = new Pen(Ink, 2.5f)) g.DrawRectangle(pen, r.X + 1.25f, r.Y + 1.25f, r.Width - 2.5f, r.Height - 2.5f);
            using (SolidBrush tb = new SolidBrush(Ink)) g.DrawString(text, f, tb, 10, 4, StringFormat.GenericTypographic);
            g.Restore(st);
        }

        // The design's halftone (black dots, 35%, every 5 px) and its inner shadow (inset 0 0 120px 30px, 90%), as one
        // black layer of varying alpha, premultiplied, in device pixels (s = the DPI scale). It goes over the art.
        public static Bitmap Halftone(int w, int h, float s)
        {
            Bitmap b = new Bitmap(w, h, PixelFormat.Format32bppPArgb);
            BitmapData d = b.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.WriteOnly, PixelFormat.Format32bppPArgb);
            try
            {
                float lw = w / s, lh = h / s;
                float[] vx = new float[w];
                for (int x = 0; x < w; x++) vx[x] = Vig(Math.Min(x / s, lw - x / s));
                int[] row = new int[w];
                for (int y = 0; y < h; y++)
                {
                    float ly = y / s, vy = Vig(Math.Min(ly, lh - ly));
                    float dy = (ly % 5f) - 2.5f;
                    for (int x = 0; x < w; x++)
                    {
                        float dx = ((x / s) % 5f) - 2.5f;
                        float r = (float)Math.Sqrt(dx * dx + dy * dy);
                        float dot = r <= 1f ? 0.35f : r >= 1.6f ? 0f : 0.35f * (1.6f - r) / 0.6f;
                        float v = 1f - (1f - vx[x]) * (1f - vy);
                        float a = 1f - (1f - dot) * (1f - v);
                        row[x] = ((int)(a * 255f + 0.5f)) << 24;
                    }
                    Marshal.Copy(row, 0, new IntPtr(d.Scan0.ToInt64() + (long)y * d.Stride), w);
                }
            }
            finally { b.UnlockBits(d); }
            return b;
        }

        // the inner shadow's darkness at a distance from the edge (design pixels): ~0.66 at the edge, ~0.1 at 90
        static float Vig(float e)
        {
            return 0.9f / (1f + (float)Math.Exp((e - 30f) / 30f));
        }

        // The left side before any art of the player's game is known: no picture, the comic's own night sky. A deep
        // blue-black page with faint sun rays from the lower right and blue halftone dots that grow towards that
        // corner (the Halftone layer goes over it as over the art). Opaque, device pixels.
        public static Bitmap Backdrop(int w, int h, float s)
        {
            Bitmap b = new Bitmap(w, h, PixelFormat.Format32bppPArgb);
            using (Graphics g = Graphics.FromImage(b))
            {
                g.SmoothingMode = SmoothingMode.AntiAlias;
                using (LinearGradientBrush lg = new LinearGradientBrush(new Rectangle(0, 0, w, h), Color.FromArgb(20, 26, 40), Color.FromArgb(38, 50, 74), 35f))
                    g.FillRectangle(lg, 0, 0, w, h);
                // rays
                PointF c = new PointF(w * 0.78f, h * 0.86f);
                float len = (float)Math.Sqrt(w * w + h * h) * 1.2f;
                using (SolidBrush rb = new SolidBrush(Color.FromArgb(26, 140, 190, 255)))
                    for (int i = 0; i < 36; i += 2)
                    {
                        double a0 = i * Math.PI * 2 / 36, a1 = (i + 1) * Math.PI * 2 / 36;
                        g.FillPolygon(rb, new PointF[] { c, new PointF(c.X + (float)Math.Cos(a0) * len, c.Y + (float)Math.Sin(a0) * len),
                                                         new PointF(c.X + (float)Math.Cos(a1) * len, c.Y + (float)Math.Sin(a1) * len) });
                    }
                // blue dots, bigger towards the light
                float step = 9f * s, maxD = (float)Math.Sqrt(w * w + h * h);
                using (SolidBrush db = new SolidBrush(Color.FromArgb(70, 95, 180, 255)))
                    for (float y = step / 2; y < h; y += step)
                        for (float x = step / 2 + ((int)(y / step) % 2) * step / 2; x < w; x += step)
                        {
                            float dist = (float)Math.Sqrt((x - c.X) * (x - c.X) + (y - c.Y) * (y - c.Y)) / maxD;
                            float rad = step * 0.42f * Math.Max(0f, 1f - dist * 1.6f);
                            if (rad > 0.4f) g.FillEllipse(db, x - rad, y - rad, rad * 2, rad * 2);
                        }
                // a glow where the rays start
                using (GraphicsPath gp = new GraphicsPath())
                {
                    float gr = Math.Min(w, h) * 0.55f;
                    gp.AddEllipse(c.X - gr, c.Y - gr, gr * 2, gr * 2);
                    using (PathGradientBrush pg = new PathGradientBrush(gp))
                    {
                        pg.CenterColor = Color.FromArgb(70, 120, 200, 255);
                        pg.SurroundColors = new Color[] { Color.FromArgb(0, 120, 200, 255) };
                        g.FillPath(pg, gp);
                    }
                }
            }
            return b;
        }
    }

    // ------------------------------------------------------------------ the Setup wizard's comic controls

    // The wizard's left side (MainForm): the player's art cropped to fill (or, before there is any, Comic.Backdrop), the
    // halftone, the logo (or the game's name) and a "PC PORT SETUP" tag. Composed once into a bitmap; its children (the
    // captions, the burst) paint over it through their see-through backgrounds.
    // The fonts, carried inside Setup.exe (build.cmd embeds them from assets/fonts; SIL Open Font License, see
    // assets/fonts/README.md) so the look never depends on what the PC has installed: Comic Neue for the body text
    // (was Comic Sans MS), Anton for headings, buttons and the burst (was Impact), Barlow Condensed for small UI
    // lines (was Bahnschrift). Each is added twice: to a PrivateFontCollection for GDI+ (Graphics.DrawString,
    // GraphicsPath.AddString) and with AddFontMemResourceEx for GDI (TextRenderer, the standard controls). A font
    // missing from the exe falls back to the Windows one it replaced.
    static class Fonts
    {
        static readonly string[] Files = { "ComicNeue-Regular.ttf", "ComicNeue-Bold.ttf", "Anton-Regular.ttf", "BarlowCondensed-Regular.ttf" };
        // one collection per family (the file name's part before '-'): GDI+ loses families when Comic Neue's two
        // files and other families share one collection loaded from memory (only "Comic Neue" was listed)
        static System.Collections.Generic.Dictionary<string, PrivateFontCollection> pfc;
        static FontFamily body, head, ui, mono;

        [DllImport("gdi32.dll")]
        static extern IntPtr AddFontMemResourceEx(IntPtr data, uint len, IntPtr reserved, ref uint fonts);

        public static FontFamily Body { get { Load(); return body; } }
        public static FontFamily Head { get { Load(); return head; } }
        public static FontFamily Ui { get { Load(); return ui; } }
        public static FontFamily Mono { get { Load(); return mono; } }

        // A Font in pixels; a style the family can't give falls back to Regular instead of throwing.
        public static Font Px(FontFamily f, float px, FontStyle st)
        {
            if (!f.IsStyleAvailable(st)) st = FontStyle.Regular;
            return new Font(f, px, st, GraphicsUnit.Pixel);
        }

        static void Load()
        {
            if (pfc != null) return;
            pfc = new System.Collections.Generic.Dictionary<string, PrivateFontCollection>();
            System.Reflection.Assembly a = typeof(Fonts).Assembly;
            foreach (string n in Files)
            {
                try
                {
                    using (System.IO.Stream s = a.GetManifestResourceStream(n))
                    {
                        if (s == null) continue;
                        byte[] b = new byte[s.Length];
                        int got = 0;
                        while (got < b.Length) { int r = s.Read(b, got, b.Length - got); if (r <= 0) break; got += r; }
                        IntPtr p = Marshal.AllocCoTaskMem(b.Length);   // never freed: both font lists keep using it
                        Marshal.Copy(b, 0, p, b.Length);
                        string fam = n.Substring(0, n.IndexOf('-'));
                        PrivateFontCollection c;
                        if (!pfc.TryGetValue(fam, out c)) { c = new PrivateFontCollection(); pfc[fam] = c; }
                        c.AddMemoryFont(p, b.Length);
                        uint count = 0;
                        AddFontMemResourceEx(p, (uint)b.Length, IntPtr.Zero, ref count);
                    }
                }
                catch (Exception) { }
            }
            body = Pick("Comic Sans MS", "Comic Neue");
            head = Pick("Impact", "Anton");
            ui = Pick("Bahnschrift", "Barlow Condensed");
            mono = Comic.Family("Consolas");
            if (mono.Equals(FontFamily.GenericSansSerif)) mono = FontFamily.GenericMonospace;
        }

        static FontFamily Pick(string windows, params string[] mine)
        {
            foreach (string m in mine)
                foreach (PrivateFontCollection c in pfc.Values)
                    foreach (FontFamily f in c.Families)
                        if (string.Equals(f.Name, m, StringComparison.OrdinalIgnoreCase)) return f;
            return Comic.Family(windows);
        }
    }

    // A yellow section tag ("YOUR GAME", "OPTIONS"): its text centred on the letters themselves, not on the font's line
    // box (Anton's line box is much taller than its capitals: a Label drew it low and cut it off), and as wide as its
    // text whenever the text changes.
    sealed class ComicTag : Control
    {
        public int PadX = 8, H = 27;
        public float Dpi = 1f;

        public ComicTag()
        {
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.UserPaint |
                     ControlStyles.ResizeRedraw, true);
        }

        GraphicsPath TextPath()
        {
            GraphicsPath tp = new GraphicsPath();
            tp.AddString(Text ?? "", Font.FontFamily, (int)Font.Style, Font.Size, Point.Empty, StringFormat.GenericTypographic);
            return tp;
        }

        void Fit()
        {
            using (GraphicsPath tp = TextPath())
                Size = new Size((int)Math.Ceiling(tp.GetBounds().Width + 2 * PadX * Dpi) + 2, (int)Math.Round(H * Dpi));
            Invalidate();
        }

        protected override void OnTextChanged(EventArgs e) { base.OnTextChanged(e); Fit(); }
        protected override void OnFontChanged(EventArgs e) { base.OnFontChanged(e); Fit(); }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            using (SolidBrush b = new SolidBrush(BackColor)) g.FillRectangle(b, ClientRectangle);
            using (Pen p = new Pen(Comic.Ink)) g.DrawRectangle(p, 0, 0, Width - 1, Height - 1);
            using (GraphicsPath tp = TextPath())
            {
                RectangleF r = tp.GetBounds();
                using (Matrix m = new Matrix())
                {
                    m.Translate((Width - r.Width) / 2f - r.X, (Height - r.Height) / 2f - r.Y);
                    tp.Transform(m);
                }
                using (SolidBrush b = new SolidBrush(ForeColor)) g.FillPath(b, tp);
            }
        }
    }

    sealed class ComicSide : Control
    {
        readonly float s;
        readonly Font fTag;
        Image art, logo;
        Bitmap composed;

        public ComicSide(float scale)
        {
            s = scale;
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            SetStyle(ControlStyles.Selectable, false);
            TabStop = false;
            BackColor = Comic.Night;
            fTag = Fonts.Px(Fonts.Head, 17f, FontStyle.Regular);
        }

        public bool HasArt { get { return art != null; } }

        // the pictures (owned by the caller, kept while shown); null = none
        public void SetArt(Image picture, Image logoImage)
        {
            if (picture == art && logoImage == logo && composed != null) return;
            art = picture; logo = logoImage;
            if (composed != null) { composed.Dispose(); composed = null; }
            Invalidate(true);
        }

        protected override void OnResize(EventArgs e)
        {
            base.OnResize(e);
            if (composed != null && composed.Size != ClientSize) { composed.Dispose(); composed = null; }
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            if (composed == null) Compose();
            if (composed != null) e.Graphics.DrawImageUnscaled(composed, 0, 0);
        }

        void Compose()
        {
            int w = Math.Max(1, ClientSize.Width), h = Math.Max(1, ClientSize.Height);
            composed = new Bitmap(w, h, PixelFormat.Format32bppPArgb);
            using (Graphics g = Graphics.FromImage(composed))
            {
                g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                if (art != null) using (ImageAttributes ia = Gfx.Clamp()) Gfx.Cover(g, art, new Rectangle(0, 0, w, h), ia);
                else using (Bitmap bd = Comic.Backdrop(w, h, s)) g.DrawImageUnscaled(bd, 0, 0);
                using (Bitmap ht = Comic.Halftone(w, h, s)) g.DrawImageUnscaled(ht, 0, 0);
                g.SmoothingMode = SmoothingMode.AntiAlias;
                g.TextRenderingHint = TextRenderingHint.AntiAlias;
                g.ScaleTransform(s, s);
                float bottom;
                if (logo != null)
                {
                    float lh = 320f * logo.Height / logo.Width;
                    g.DrawImage(logo, new RectangleF(30, 22, 320, lh));
                    bottom = 22 + lh * 0.92f;
                }
                else { Comic.TitleText(g, new PointF(32, 28), 64f); bottom = 108; }
                Comic.Tag(g, "PC PORT SETUP", fTag, new PointF(40, bottom + 4), -2f);
            }
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing) { if (composed != null) composed.Dispose(); fTag.Dispose(); }
            base.Dispose(disposing);
        }
    }

    // A caption box over the art (the narration's yellow; white with a progress bar for the work; dark red for
    // trouble, i.e. ForeColor == Theme.Bad). Its text in upper case, as the launcher's. It sizes its own height to the
    // text; the owner places it (Place). A Bar given to it sits along its foot while the bar is Running.
    sealed class CaptionBox : Control
    {
        const float M = 8;                 // room for the tilt and the shadow (design px)
        readonly float s;
        readonly Font fCap;
        public Color Fill = Comic.Yellow;
        public float Deg;
        Bar bar;
        public event EventHandler Resized;

        public CaptionBox(float scale, Color fill, float deg)
        {
            s = scale; Fill = fill; Deg = deg;
            SetStyle(ControlStyles.SupportsTransparentBackColor | ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint |
                     ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            SetStyle(ControlStyles.Selectable, false);
            TabStop = false;
            BackColor = Color.Transparent;
            fCap = Fonts.Px(Fonts.Body, 14.5f, FontStyle.Regular);
        }

        public void Hold(Bar b)
        {
            bar = b;
            Controls.Add(b);
            b.RunningChanged += delegate { Fit(); };
        }

        bool BarOn { get { return bar != null && bar.Running; } }
        bool Trouble { get { return ForeColor == Theme.Bad; } }

        protected override void OnTextChanged(EventArgs e) { base.OnTextChanged(e); Fit(); Invalidate(); }
        protected override void OnForeColorChanged(EventArgs e) { base.OnForeColorChanged(e); Invalidate(); }

        // the height for the text at this width (device px)
        public void Fit()
        {
            float w = Width / s - 2 * M;
            float h;
            using (Bitmap b = new Bitmap(1, 1))
            using (Graphics g = Graphics.FromImage(b))
            {
                g.TextRenderingHint = TextRenderingHint.AntiAlias;
                h = string.IsNullOrEmpty(Text) ? 18 + (BarOn ? 26 : 0) : Comic.CaptionHeight(g, Text, fCap, w, BarOn);
                if (string.IsNullOrEmpty(Text) && !BarOn) h = 0;
            }
            int dh = (int)Math.Ceiling((h + 2 * M) * s);
            if (bar != null)
            {
                bar.Bounds = new Rectangle((int)((M + 17) * s), (int)((M + h - 30) * s), (int)((w - 34) * s), (int)(18 * s));
            }
            if (dh != Height) { Height = dh; if (Resized != null) Resized(this, EventArgs.Empty); }
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.AntiAlias;
            g.ScaleTransform(s, s);
            float w = Width / s - 2 * M, h = Height / s - 2 * M;
            if (h <= 4) return;
            Color bg = Trouble ? Comic.RedInk : Fill, fg = Trouble ? Color.White : Comic.Ink;
            // the bar is a child: keep the box straight under it
            Comic.Caption(g, M, M, w, h, BarOn ? 0f : Deg, bg, fg, Text, fCap, -1, 0);
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing) fCap.Dispose();
            base.Dispose(disposing);
        }
    }

    // The main action as the comic's red burst (INSTALL!, UPDATE!, PLAY!, TRY AGAIN!), still a real Button (Enter, the
    // keyboard, screen readers). Clipped to the burst and its shadow, so a click must hit the burst; the art shows
    // around it.
    sealed class BurstBtn : Button
    {
        readonly float s;
        bool hover, down;

        public BurstBtn(float scale)
        {
            s = scale;
            SetStyle(ControlStyles.SupportsTransparentBackColor | ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint |
                     ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            BackColor = Color.Transparent;
            FlatStyle = FlatStyle.Flat; FlatAppearance.BorderSize = 0; UseVisualStyleBackColor = false;
            UseMnemonic = false; Cursor = Cursors.Hand;
        }

        RectangleF Box() { return new RectangleF(10, 10, Width / s - 28, Height / s - 28); }

        protected override void OnSizeChanged(EventArgs e)
        {
            base.OnSizeChanged(e);
            if (Width < 10 || Height < 10) return;
            using (GraphicsPath a = Comic.BurstPath(Box(), 1.12f, 0, 0))
            using (GraphicsPath b = Comic.BurstPath(Box(), 1.06f, 8, 8))
            using (Matrix m = new Matrix())
            {
                m.Scale(s, s);
                a.Transform(m); b.Transform(m);
                Region r = new Region(a);
                r.Union(b);
                Region old = Region;
                Region = r;
                if (old != null) old.Dispose();
            }
        }

        // "Try again" -> TRY / AGAIN! on two lines
        string Word()
        {
            string t = (Text ?? "").Trim().ToUpperInvariant();
            if (t.Length == 0) return t;
            if (!t.EndsWith("!")) t += "!";
            int sp = t.IndexOf(' ');
            return sp > 0 ? t.Substring(0, sp) + "\n" + t.Substring(sp + 1) : t;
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
            ButtonRenderer.DrawParentBackground(g, ClientRectangle, this);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.AntiAlias;
            g.ScaleTransform(s, s);
            Comic.Burst(g, Box(), Word(), hover && Enabled, down && Enabled, Enabled, Focused && ShowFocusCues);
        }
    }

    // A check box drawn as the comic's: a thick ink square, an ink tick on yellow when on, Comic Sans text.
    sealed class ComicCheck : CheckBox
    {
        bool hover;

        public ComicCheck()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            UseMnemonic = false; Cursor = Cursors.Hand;
        }

        int Box { get { return Theme.S(20); } }

        public override Size GetPreferredSize(Size proposed)
        {
            Size t = TextRenderer.MeasureText(Text, Font, Size.Empty, TextFormatFlags.NoPrefix | TextFormatFlags.SingleLine);
            return new Size(Box + Theme.S(10) + t.Width + Theme.S(4), Math.Max(Box + Theme.S(4), t.Height + Theme.S(4)));
        }

        protected override void OnMouseEnter(EventArgs e) { hover = true; Invalidate(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { hover = false; Invalidate(); base.OnMouseLeave(e); }
        protected override void OnCheckedChanged(EventArgs e) { Invalidate(); base.OnCheckedChanged(e); }
        protected override void OnGotFocus(EventArgs e) { Invalidate(); base.OnGotFocus(e); }
        protected override void OnLostFocus(EventArgs e) { Invalidate(); base.OnLostFocus(e); }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(BackColor.A == 255 ? BackColor : Parent != null ? Parent.BackColor : Theme.Bg);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            int b = Box;
            float pw = Math.Max(2f, 2.5f * Theme.Scale);
            RectangleF r = new RectangleF(pw / 2 + 1, (Height - b) / 2f, b - pw, b - pw);
            using (SolidBrush fb = new SolidBrush(Checked ? Comic.Yellow : hover ? Color.FromArgb(255, 250, 225) : Color.White)) g.FillRectangle(fb, r);
            using (Pen pen = new Pen(Enabled ? Comic.Ink : Comic.Muted, pw)) g.DrawRectangle(pen, r.X, r.Y, r.Width, r.Height);
            if (Checked)
                using (Pen tick = new Pen(Comic.Ink, pw * 1.3f) { StartCap = LineCap.Round, EndCap = LineCap.Round, LineJoin = LineJoin.Round })
                    g.DrawLines(tick, new PointF[] { new PointF(r.X + r.Width * 0.2f, r.Y + r.Height * 0.52f),
                                                     new PointF(r.X + r.Width * 0.42f, r.Y + r.Height * 0.76f),
                                                     new PointF(r.X + r.Width * 0.82f, r.Y + r.Height * 0.24f) });
            Rectangle tr = new Rectangle(b + Theme.S(10), 0, Width - b - Theme.S(10), Height);
            TextRenderer.DrawText(g, Text, Font, tr, Enabled ? ForeColor : Comic.Muted,
                TextFormatFlags.VerticalCenter | TextFormatFlags.Left | TextFormatFlags.NoPrefix | TextFormatFlags.SingleLine);
            if (Focused && ShowFocusCues)
            {
                Size ts = TextRenderer.MeasureText(Text, Font, Size.Empty, TextFormatFlags.NoPrefix | TextFormatFlags.SingleLine);
                using (Pen fp = new Pen(Comic.Ink, 1f) { DashStyle = DashStyle.Dot })
                    g.DrawRectangle(fp, tr.X - 2, (Height - ts.Height) / 2 - 1, ts.Width + 3, ts.Height + 1);
            }
        }
    }
}
