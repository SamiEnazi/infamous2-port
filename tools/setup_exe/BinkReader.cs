// BinkReader.cs -- a Bink 1 video decoder for Setup.exe's launcher: it shows frames from the cutscene videos on the
// player's own disc, read at run time (nothing of the game is shipped with the port).
//
// Derived from FFmpeg (release n7.1): libavcodec/bink.c, libavcodec/binkdsp.c, libavcodec/binkdata.h and the video
// part of libavformat/bink.c, ported to C# 5 (build.cmd's .NET Framework 4 csc). Audio tracks are skipped.
//
//   Bink video decoder:  Copyright (c) 2009 Konstantin Shishkov
//                        Copyright (C) 2011 Peter Ross <pross@xvid.org>
//   Bink demuxer:        Copyright (c) 2008-2010 Peter Ross (pross@xvid.org)
//                        Copyright (c) 2009 Daniel Verkamp (daniel@drv.nu)
//   C# port:             Copyright (c) 2026 the inFAMOUS 2 PC port's authors
//
// This file is free software; you can redistribute it and/or modify it under the terms of the GNU Lesser General
// Public License as published by the Free Software Foundation; either version 2.1 of the License, or (at your option)
// any later version (SPDX-License-Identifier: LGPL-2.1-or-later).
//
// This file is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied
// warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License for more
// details. You should have received a copy of the GNU Lesser General Public License along with this file; if not,
// write to the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//
// Revisions: every Bink 1 revision FFmpeg reads (b, f, g, h, i, k); 'b' takes FFmpeg's separate old-format path.
// An alpha plane is decoded (the bitstream needs it) but not shown. Bink 2 (KB2*) is refused.
// Seeking starts at the nearest keyframe of the file's frame index (from frame 0 for revision 'b').
// The decoder works on pinned buffers with pointers like the C code (build.cmd passes /unsafe); every read and write
// keeps FFmpeg's bounds checks, and buffers carry FFmpeg-like padding.

using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;

namespace Inf2Setup
{
    unsafe sealed class BinkReader : IDisposable
    {
        // ---------------------------------------------------------------- public API

        /// <summary>Opens a Bink 1 file; throws InvalidDataException / NotSupportedException for anything else.</summary>
        public static BinkReader Open(string path)
        {
            FileStream fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 16);
            try
            {
                BinkReader r = new BinkReader(fs);
                fs = null;
                return r;
            }
            finally
            {
                if (fs != null) fs.Dispose();
            }
        }

        public int Width { get { return width; } }
        public int Height { get { return height; } }
        public double Fps { get { return (double)fpsNum / fpsDen; } }
        public int FrameCount { get { return frameCount; } }
        /// <summary>Index of the next frame ReadFrame returns.</summary>
        public int Position { get { return position; } }

        /// <summary>Decodes the next frame into a Width x Height Format24bppRgb bitmap. False at the end.</summary>
        public bool ReadFrame(Bitmap target)
        {
            if (target == null) throw new ArgumentNullException("target");
            if (target.Width != width || target.Height != height || target.PixelFormat != PixelFormat.Format24bppRgb)
                throw new ArgumentException("The bitmap must be " + width + "x" + height + ", Format24bppRgb.", "target");
            if (!SkipFrame()) return false;
            ConvertToRgb(target);
            return true;
        }

        /// <summary>Decodes the next frame without the colour conversion. False at the end.</summary>
        public bool SkipFrame()
        {
            if (disposed) throw new ObjectDisposedException("BinkReader");
            if (position >= frameCount) return false;
            DecodeFrameAt(position);
            position++;
            return true;
        }

        /// <summary>Makes frame <paramref name="frame"/> the next one ReadFrame returns, decoding from the nearest
        /// keyframe. False if <paramref name="cancelled"/> said stop (Position is then somewhere before it).</summary>
        public bool Seek(int frame, Func<bool> cancelled)
        {
            if (frame < 0) frame = 0;
            if (frame > frameCount) frame = frameCount;
            if (frame == position) return true;
            int start = 0;
            if (version != 'b')
                for (int i = Math.Min(frame, frameCount - 1); i > 0; i--)
                    if (keyframe[i]) { start = i; break; }
            if (frame < position || start > position)
            {
                position = start;
                frameNum = 0;            // FFmpeg's flush()
                if (start == 0) lastValid = false;
            }
            while (position < frame)
            {
                if (cancelled != null && (position & 7) == 0 && cancelled()) return false;
                SkipFrame();
            }
            return true;
        }

        public void Seek(int frame) { Seek(frame, null); }

        public void Dispose()
        {
            if (disposed) return;
            disposed = true;
            fs.Dispose();
        }

        /// <summary>Writes outDir\0000.jpg and onward: frames from startSec for durSec, picked at <paramref name="fps"/>,
        /// scaled to <paramref name="width"/> pixels wide (0 = the video's width). Returns how many were written.</summary>
        public static int ExtractJpegs(string bik, string outDir, double startSec, double durSec, double fps, int width,
                                       int jpegQuality, Func<bool> cancelled)
        {
            if (fps <= 0) throw new ArgumentOutOfRangeException("fps");
            Directory.CreateDirectory(outDir);
            using (BinkReader r = Open(bik))
            {
                if (width <= 0) width = r.Width;
                int h = Math.Max(1, (int)Math.Round((double)width * r.Height / r.Width));
                ImageCodecInfo jpeg = null;
                foreach (ImageCodecInfo ci in ImageCodecInfo.GetImageEncoders())
                    if (ci.FormatID == ImageFormat.Jpeg.Guid) jpeg = ci;
                using (EncoderParameters ep = new EncoderParameters(1))
                using (Bitmap full = new Bitmap(r.Width, r.Height, PixelFormat.Format24bppRgb))
                using (Bitmap small = (width == r.Width && h == r.Height) ? null : new Bitmap(width, h, PixelFormat.Format24bppRgb))
                {
                    ep.Param[0] = new EncoderParameter(System.Drawing.Imaging.Encoder.Quality,
                                                       (long)Math.Max(0, Math.Min(100, jpegQuality)));
                    Bitmap outBmp = small != null ? small : full;
                    int count = 0, shown = -1;
                    for (int k = 0; ; k++)
                    {
                        double t = startSec + k / fps;
                        if (t >= startSec + durSec - 1e-9) break;
                        int fi = (int)Math.Floor(t * r.Fps + 1e-6);
                        if (fi < 0) fi = 0;
                        if (fi >= r.FrameCount) break;
                        if (cancelled != null && cancelled()) break;
                        if (fi != shown)
                        {
                            if (!r.Seek(fi, cancelled)) break;
                            if (!r.ReadFrame(full)) break;
                            shown = fi;
                            if (small != null)
                                using (Graphics g = Graphics.FromImage(small))
                                {
                                    g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                                    g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                                    g.CompositingMode = CompositingMode.SourceCopy;
                                    using (ImageAttributes ia = new ImageAttributes())
                                    {
                                        ia.SetWrapMode(WrapMode.TileFlipXY);    // no dark fringe at the edges
                                        g.DrawImage(full, new Rectangle(0, 0, width, h), 0, 0, r.Width, r.Height,
                                                    GraphicsUnit.Pixel, ia);
                                    }
                                }
                        }
                        string file = Path.Combine(outDir, count.ToString("0000") + ".jpg");
                        if (jpeg != null) outBmp.Save(file, jpeg, ep);
                        else outBmp.Save(file, ImageFormat.Jpeg);
                        count++;
                    }
                    return count;
                }
            }
        }

        /// <summary>The frame shown at <paramref name="sec"/> seconds (clamped to the video) as a new bitmap.</summary>
        public static Bitmap FrameAt(string bik, double sec)
        {
            using (BinkReader r = Open(bik))
            {
                int fi = (int)Math.Floor(sec * r.Fps + 1e-6);
                if (fi < 0) fi = 0;
                if (fi > r.FrameCount - 1) fi = r.FrameCount - 1;
                Bitmap bmp = new Bitmap(r.Width, r.Height, PixelFormat.Format24bppRgb);
                try
                {
                    r.Seek(fi, null);
                    r.ReadFrame(bmp);
                    return bmp;
                }
                catch
                {
                    bmp.Dispose();
                    throw;
                }
            }
        }

        // ---------------------------------------------------------------- container (libavformat/bink.c, video only)

        const int BINK_MAX_WIDTH = 7680, BINK_MAX_HEIGHT = 4800, SMUSH_BLOCK_SIZE = 512, BINK_MAX_AUDIO_TRACKS = 256;
        const int BINK_FLAG_ALPHA = 0x00100000;
        const int PADDING = 64;                 // zero bytes after every packet (FFmpeg: AV_INPUT_BUFFER_PADDING_SIZE)

        FileStream fs;
        bool disposed;
        int width, height, frameCount, fpsNum, fpsDen, numAudioTracks, smushSize;
        long[] framePos;
        int[] frameSize;
        bool[] keyframe;
        int position;
        byte[] pkt = new byte[0];

        BinkReader(FileStream f)
        {
            fs = f;
            BinaryReader br = new BinaryReader(fs);
            if (fs.Length < 44) throw new InvalidDataException("Not a Bink file (too short).");
            uint tag = br.ReadUInt32();
            if (tag == 0x53554D53)  // "SMUS"
            {
                do
                {
                    smushSize += SMUSH_BLOCK_SIZE;
                    fs.Seek(SMUSH_BLOCK_SIZE - 4, SeekOrigin.Current);
                    if (fs.Position + 4 > fs.Length) throw new InvalidDataException("Invalid SMUSH header: BIK not found.");
                    tag = br.ReadUInt32();
                } while ((tag & 0xFFFFFF) != 0x4B4942);
            }
            uint sig = tag & 0xFFFFFF;
            int rev = (int)(tag >> 24);
            if (sig == 0x32424B) throw new NotSupportedException("Bink 2 video is not supported.");   // "KB2"
            if (sig != 0x4B4942 || (rev != 'b' && rev != 'f' && rev != 'g' && rev != 'h' && rev != 'i' && rev != 'k'))
                throw new InvalidDataException("Not a Bink 1 file.");
            version = rev;

            uint fileSize = br.ReadUInt32() + 8;
            uint duration = br.ReadUInt32();
            if (duration == 0 || duration > 1000000) throw new InvalidDataException("Invalid Bink header: frame count.");
            if (br.ReadUInt32() > fileSize) throw new InvalidDataException("Invalid Bink header: largest frame size.");
            br.ReadUInt32();
            uint w = br.ReadUInt32(), h = br.ReadUInt32();
            if (w == 0 || h == 0 || w > BINK_MAX_WIDTH || h > BINK_MAX_HEIGHT)
                throw new InvalidDataException("Invalid Bink header: size " + w + "x" + h + ".");
            uint fn = br.ReadUInt32(), fd = br.ReadUInt32();
            if (fn == 0 || fd == 0 || fn > int.MaxValue || fd > int.MaxValue)
                throw new InvalidDataException("Invalid Bink header: frame rate.");
            width = (int)w; height = (int)h; fpsNum = (int)fn; fpsDen = (int)fd; frameCount = (int)duration;
            int flags = br.ReadInt32();         // the codec's extradata
            hasAlpha = (flags & BINK_FLAG_ALPHA) != 0;
            uint nat = br.ReadUInt32();
            if (nat > BINK_MAX_AUDIO_TRACKS) throw new InvalidDataException("Invalid Bink header: audio tracks.");
            numAudioTracks = (int)nat;
            if (rev == 'k') br.ReadUInt32();    // unknown new field
            fs.Seek(12L * numAudioTracks, SeekOrigin.Current);  // max decoded sizes, sample rate + flags, track ids

            framePos = new long[frameCount];
            frameSize = new int[frameCount];
            keyframe = new bool[frameCount];
            byte[] idx = br.ReadBytes(4 * frameCount);
            if (idx.Length != 4 * frameCount) throw new InvalidDataException("Truncated Bink frame index.");
            uint nextPos = BitConverter.ToUInt32(idx, 0);
            bool nextKey = true;
            for (int i = 0; i < frameCount; i++)
            {
                uint pos = nextPos;
                bool key = nextKey;
                if (i == frameCount - 1) { nextPos = fileSize; nextKey = false; }
                else { nextPos = BitConverter.ToUInt32(idx, 4 * (i + 1)); nextKey = (nextPos & 1) != 0; }
                pos &= ~1u;
                nextPos &= ~1u;
                if (nextPos <= pos) throw new InvalidDataException("Invalid Bink frame index table.");
                framePos[i] = (long)pos + smushSize;
                frameSize[i] = (int)Math.Min(nextPos - pos, int.MaxValue - PADDING);
                keyframe[i] = key;
            }
            DecoderInit();
        }

        /// <summary>Reads frame i's packet, skips its audio and decodes its video data.</summary>
        void DecodeFrameAt(int i)
        {
            int size = frameSize[i];
            if (pkt.Length < size + PADDING) pkt = new byte[size + PADDING + (size >> 3)];
            fs.Seek(framePos[i], SeekOrigin.Begin);
            int got = 0;
            while (got < size)
            {
                int n = fs.Read(pkt, got, size - got);
                if (n <= 0) break;
                got += n;
            }
            Array.Clear(pkt, got, PADDING);
            int off = 0, remain = got;
            for (int t = 0; t < numAudioTracks; t++)
            {
                if (remain < 4) { remain = 0; break; }
                uint audioSize = BitConverter.ToUInt32(pkt, off);
                if (audioSize > (uint)(remain - 4)) { remain = 0; break; }     // broken packet: no video
                off += 4 + (int)audioSize;
                remain -= 4 + (int)audioSize;
            }
            if (remain > 0) DecodeFrame(pkt, off, remain);
        }

        // ---------------------------------------------------------------- decoder state (libavcodec/bink.c)

        const int SRC_BLOCK_TYPES = 0, SRC_SUB_BLOCK_TYPES = 1, SRC_COLORS = 2, SRC_PATTERN = 3, SRC_X_OFF = 4,
                  SRC_Y_OFF = 5, SRC_INTRA_DC = 6, SRC_INTER_DC = 7, SRC_RUN = 8, BINK_NB_SRC = 9;
        const int BINKB_SRC_BLOCK_TYPES = 0, BINKB_SRC_COLORS = 1, BINKB_SRC_PATTERN = 2, BINKB_SRC_X_OFF = 3,
                  BINKB_SRC_Y_OFF = 4, BINKB_SRC_INTRA_DC = 5, BINKB_SRC_INTER_DC = 6, BINKB_SRC_INTRA_Q = 7,
                  BINKB_SRC_INTER_Q = 8, BINKB_SRC_INTER_COEFS = 9, BINKB_NB_SRC = 10;
        const int SKIP_BLOCK = 0, SCALED_BLOCK = 1, MOTION_BLOCK = 2, RUN_BLOCK = 3, RESIDUE_BLOCK = 4,
                  INTRA_BLOCK = 5, FILL_BLOCK = 6, INTER_BLOCK = 7, PATTERN_BLOCK = 8, RAW_BLOCK = 9;
        const int DC_START_BITS = 11;
        static readonly byte[] BinkbBundleSizes = { 4, 8, 8, 5, 5, 11, 11, 4, 4, 7 };
        static readonly byte[] BinkbBundleSigned = { 0, 0, 0, 1, 1, 0, 1, 0, 0, 0 };
        static readonly byte[] BinkRlelens = { 4, 8, 12, 32 };

        sealed class Tree
        {
            public int VlcNum;
            public readonly byte[] Syms = new byte[16];
        }

        sealed class Bundle
        {
            public int Len;
            public readonly Tree Tree = new Tree();
            public byte* Data, DataEnd, CurDec, CurPtr;      // valid while DecodeFrame has the buffer pinned
            public int DataOff, DataEndOff;
        }

        int version;
        bool hasAlpha, swapPlanes;
        uint frameNum;
        readonly Bundle[] bundle = new Bundle[BINKB_NB_SRC];
        readonly Tree[] colHigh = new Tree[16];
        int colLastval;
        byte[] bundleMem;

        // Frame buffers: one byte[] per frame holding the Y, U, V (and A) planes; FFmpeg's "last" is the previous one.
        byte[] frameCur, frameLast;
        bool lastValid;
        readonly int[] planeOff = new int[4], planeStride = new int[4];

        // Pointers valid inside DecodeFrame.
        byte* curBase, lastBase;

        void DecoderInit()
        {
            swapPlanes = version >= 'h';
            for (int i = 0; i < BINKB_NB_SRC; i++) bundle[i] = new Bundle();
            for (int i = 0; i < 16; i++) colHigh[i] = new Tree();

            int bw = (width + 7) >> 3, bh = (height + 7) >> 3, blocks = bw * bh;
            bundleMem = new byte[blocks * 64 * BINKB_NB_SRC + PADDING];
            for (int i = 0; i < BINKB_NB_SRC; i++)
            {
                bundle[i].DataOff = i * blocks * 64;
                bundle[i].DataEndOff = (i + 1) * blocks * 64;
            }

            // Planes padded to whole 16x16 macroblocks (a 16x16 block at the right or bottom edge stays inside).
            int lumaStride = ((bw * 8) + 15) & ~15, lumaRows = ((bh * 8) + 15) & ~15;
            int cbw = (width + 15) >> 4, cbh = (height + 15) >> 4;
            int chromaStride = ((cbw * 8) + 15) & ~15, chromaRows = ((cbh * 8) + 15) & ~15;
            int off = 0;
            planeOff[0] = off; planeStride[0] = lumaStride; off += lumaStride * lumaRows;
            planeOff[1] = off; planeStride[1] = chromaStride; off += chromaStride * chromaRows;
            planeOff[2] = off; planeStride[2] = chromaStride; off += chromaStride * chromaRows;
            planeOff[3] = off; planeStride[3] = lumaStride; if (hasAlpha) off += lumaStride * lumaRows;
            off += PADDING;
            frameCur = new byte[off];
            for (int i = planeOff[1]; i < planeOff[3]; i++) frameCur[i] = 128;     // grey until a chroma plane comes
            if (version > 'b')
            {
                frameLast = new byte[off];
                Buffer.BlockCopy(frameCur, 0, frameLast, 0, off);
            }
            else
            {
                frameLast = frameCur;   // revision 'b' decodes in place (ff_reget_buffer)
                BinkbCalcQuant();
            }
            BuildYuvTables();
        }

        // ---------------------------------------------------------------- bit reader (little-endian, FFmpeg get_bits.h)

        byte* gbBuf;
        int gbIdx, gbSize, gbLimit;

        int GetBits(int n)
        {
            ulong w = *(ulong*)(gbBuf + (gbIdx >> 3)) >> (gbIdx & 7);
            gbIdx += n;
            if (gbIdx > gbLimit) gbIdx = gbLimit;
            return (int)(w & ((1UL << n) - 1));
        }

        int GetBit()
        {
            int v = (gbBuf[gbIdx >> 3] >> (gbIdx & 7)) & 1;
            if (gbIdx < gbLimit) gbIdx++;
            return v;
        }

        void SkipBits(int n)
        {
            gbIdx += n;
            if (gbIdx > gbLimit) gbIdx = gbLimit;
        }

        int BitsLeft { get { return gbSize - gbIdx; } }

        // VLC tables of the 16 Bink trees: entry = symbol | length << 4, indexed by the next maxbits bits.
        static readonly ushort[] VlcTable;
        static readonly int[] VlcOffset = new int[16], VlcBits = new int[16];
        ushort* vlc;

        int GetHuff(Tree t)
        {
            int vn = t.VlcNum;
            ulong w = *(ulong*)(gbBuf + (gbIdx >> 3)) >> (gbIdx & 7);
            int e = vlc[VlcOffset[vn] + (int)(w & (ulong)((1 << VlcBits[vn]) - 1))];
            gbIdx += e >> 4;
            if (gbIdx > gbLimit) gbIdx = gbLimit;
            return t.Syms[e & 15];
        }

        static BinkReader()
        {
            int total = 0;
            for (int i = 0; i < 16; i++)
            {
                VlcBits[i] = BinkTreeLens[i * 16 + 15];
                VlcOffset[i] = total;
                total += 1 << VlcBits[i];
            }
            VlcTable = new ushort[total];
            for (int i = 0; i < 16; i++)
            {
                int maxbits = VlcBits[i];
                for (int s = 0; s < 16; s++)
                {
                    int len = BinkTreeLens[i * 16 + s], code = BinkTreeBits[i * 16 + s];
                    for (int fill = 0; fill < (1 << (maxbits - len)); fill++)
                        VlcTable[VlcOffset[i] + (code | (fill << len))] = (ushort)(s | (len << 4));
                }
            }
        }

        // ---------------------------------------------------------------- bundles

        void InitLengths(int w, int bw)
        {
            w = (w + 7) & ~7;
            bundle[SRC_BLOCK_TYPES].Len = Log2((w >> 3) + 511) + 1;
            bundle[SRC_SUB_BLOCK_TYPES].Len = Log2((w >> 4) + 511) + 1;
            bundle[SRC_COLORS].Len = Log2(bw * 64 + 511) + 1;
            bundle[SRC_INTRA_DC].Len = bundle[SRC_INTER_DC].Len = bundle[SRC_X_OFF].Len = bundle[SRC_Y_OFF].Len =
                Log2((w >> 3) + 511) + 1;
            bundle[SRC_PATTERN].Len = Log2((bw << 3) + 511) + 1;
            bundle[SRC_RUN].Len = Log2(bw * 48 + 511) + 1;
        }

        static int Log2(int v)
        {
            int n = 0;
            while ((v >>= 1) != 0) n++;
            return n;
        }

        void Merge(byte* dst, byte* src, int size)
        {
            byte* src2 = src + size;
            int size2 = size;
            do
            {
                if (GetBit() == 0) { *dst++ = *src++; size--; }
                else { *dst++ = *src2++; size2--; }
            } while (size != 0 && size2 != 0);
            while (size-- > 0) *dst++ = *src++;
            while (size2-- > 0) *dst++ = *src2++;
        }

        int ReadTree(Tree tree)
        {
            byte* tmp1 = stackalloc byte[16];
            byte* tmp2 = stackalloc byte[16];
            for (int i = 0; i < 16; i++) tmp1[i] = 0;
            if (BitsLeft < 4) return -1;
            tree.VlcNum = GetBits(4);
            if (tree.VlcNum == 0)
            {
                for (int i = 0; i < 16; i++) tree.Syms[i] = (byte)i;
                return 0;
            }
            if (GetBit() != 0)
            {
                int len = GetBits(3);
                for (int i = 0; i <= len; i++)
                {
                    tree.Syms[i] = (byte)GetBits(4);
                    tmp1[tree.Syms[i]] = 1;
                }
                for (int i = 0; i < 16 && len < 16 - 1; i++)
                    if (tmp1[i] == 0) tree.Syms[++len] = (byte)i;
            }
            else
            {
                byte* inp = tmp1, outp = tmp2;
                int len = GetBits(2);
                for (int i = 0; i < 16; i++) inp[i] = (byte)i;
                for (int i = 0; i <= len; i++)
                {
                    int size = 1 << i;
                    for (int t = 0; t < 16; t += size << 1) Merge(outp + t, inp + t, size);
                    byte* sw = inp; inp = outp; outp = sw;
                }
                for (int i = 0; i < 16; i++) tree.Syms[i] = inp[i];
            }
            return 0;
        }

        int ReadBundle(int n)
        {
            if (n == SRC_COLORS)
            {
                for (int i = 0; i < 16; i++)
                    if (ReadTree(colHigh[i]) < 0) return -1;
                colLastval = 0;
            }
            if (n != SRC_INTRA_DC && n != SRC_INTER_DC)
                if (ReadTree(bundle[n].Tree) < 0) return -1;
            bundle[n].CurDec = bundle[n].CurPtr = bundle[n].Data;
            return 0;
        }

        // CHECK_READ_VAL: 0 = nothing to read now (the caller returns 0), else the number of entries.
        int CheckReadVal(Bundle b)
        {
            if (b.CurDec == null || b.CurDec > b.CurPtr) return 0;
            int t = GetBits(b.Len);
            if (t == 0) b.CurDec = null;
            return t;
        }

        static void Memset(byte* p, int v, int n)
        {
            byte b = (byte)v;
            for (int i = 0; i < n; i++) p[i] = b;
        }

        int ReadRuns(Bundle b)
        {
            int t = CheckReadVal(b);
            if (t == 0) return 0;
            byte* decEnd = b.CurDec + t;
            if (decEnd > b.DataEnd) return -1;
            if (BitsLeft < 1) return -1;
            if (GetBit() != 0)
            {
                int v = GetBits(4);
                Memset(b.CurDec, v, t);
                b.CurDec += t;
            }
            else
            {
                while (b.CurDec < decEnd) *b.CurDec++ = (byte)GetHuff(b.Tree);
            }
            return 0;
        }

        int ReadMotionValues(Bundle b)
        {
            int t = CheckReadVal(b);
            if (t == 0) return 0;
            byte* decEnd = b.CurDec + t;
            if (decEnd > b.DataEnd) return -1;
            if (BitsLeft < 1) return -1;
            if (GetBit() != 0)
            {
                int v = GetBits(4);
                if (v != 0)
                {
                    int sign = -GetBit();
                    v = (v ^ sign) - sign;
                }
                Memset(b.CurDec, v, t);
                b.CurDec += t;
            }
            else
            {
                while (b.CurDec < decEnd)
                {
                    int v = GetHuff(b.Tree);
                    if (v != 0)
                    {
                        int sign = -GetBit();
                        v = (v ^ sign) - sign;
                    }
                    *b.CurDec++ = (byte)v;
                }
            }
            return 0;
        }

        int ReadBlockTypes(Bundle b)
        {
            int last = 0;
            int t = CheckReadVal(b);
            if (t == 0) return 0;
            if (version == 'k')
            {
                t ^= 0xBB;
                if (t == 0) { b.CurDec = null; return 0; }
            }
            byte* decEnd = b.CurDec + t;
            if (decEnd > b.DataEnd) return -1;
            if (BitsLeft < 1) return -1;
            if (GetBit() != 0)
            {
                int v = GetBits(4);
                Memset(b.CurDec, v, t);
                b.CurDec += t;
            }
            else
            {
                while (b.CurDec < decEnd)
                {
                    int v = GetHuff(b.Tree);
                    if (v < 12)
                    {
                        last = v;
                        *b.CurDec++ = (byte)v;
                    }
                    else
                    {
                        int run = BinkRlelens[v - 12];
                        if (decEnd - b.CurDec < run) return -1;
                        Memset(b.CurDec, last, run);
                        b.CurDec += run;
                    }
                }
            }
            return 0;
        }

        int ReadPatterns(Bundle b)
        {
            int t = CheckReadVal(b);
            if (t == 0) return 0;
            byte* decEnd = b.CurDec + t;
            if (decEnd > b.DataEnd) return -1;
            while (b.CurDec < decEnd)
            {
                if (BitsLeft < 2) return -1;
                int v = GetHuff(b.Tree);
                v |= GetHuff(b.Tree) << 4;
                *b.CurDec++ = (byte)v;
            }
            return 0;
        }

        int ReadColors(Bundle b)
        {
            int t = CheckReadVal(b);
            if (t == 0) return 0;
            byte* decEnd = b.CurDec + t;
            if (decEnd > b.DataEnd) return -1;
            if (BitsLeft < 1) return -1;
            if (GetBit() != 0)
            {
                colLastval = GetHuff(colHigh[colLastval]);
                int v = GetHuff(b.Tree);
                v = (colLastval << 4) | v;
                if (version < 'i')
                {
                    int sign = ((sbyte)v) >> 7;
                    v = ((v & 0x7F) ^ sign) - sign;
                    v += 0x80;
                }
                Memset(b.CurDec, v, t);
                b.CurDec += t;
            }
            else
            {
                while (b.CurDec < decEnd)
                {
                    if (BitsLeft < 2) return -1;
                    colLastval = GetHuff(colHigh[colLastval]);
                    int v = GetHuff(b.Tree);
                    v = (colLastval << 4) | v;
                    if (version < 'i')
                    {
                        int sign = ((sbyte)v) >> 7;
                        v = ((v & 0x7F) ^ sign) - sign;
                        v += 0x80;
                    }
                    *b.CurDec++ = (byte)v;
                }
            }
            return 0;
        }

        int ReadDcs(Bundle b, int startBits, int hasSign)
        {
            short* dst = (short*)b.CurDec;
            short* dstEnd = (short*)b.DataEnd;
            int len = CheckReadVal(b);
            if (len == 0) return 0;
            if (BitsLeft < startBits - hasSign) return -1;
            int v = GetBits(startBits - hasSign);
            if (v != 0 && hasSign != 0)
            {
                int sign = -GetBit();
                v = (v ^ sign) - sign;
            }
            if (dstEnd - dst < 1) return -1;
            *dst++ = (short)v;
            len--;
            for (int i = 0; i < len; i += 8)
            {
                int len2 = Math.Min(len - i, 8);
                if (dstEnd - dst < len2) return -1;
                int bsize = GetBits(4);
                if (bsize != 0)
                {
                    for (int j = 0; j < len2; j++)
                    {
                        int v2 = GetBits(bsize);
                        if (v2 != 0)
                        {
                            int sign = -GetBit();
                            v2 = (v2 ^ sign) - sign;
                        }
                        v += v2;
                        *dst++ = (short)v;
                        if (v < -32768 || v > 32767) return -1;
                    }
                }
                else
                {
                    for (int j = 0; j < len2; j++) *dst++ = (short)v;
                }
            }
            b.CurDec = (byte*)dst;
            return 0;
        }

        // get_value()
        int GetValue(int n)
        {
            Bundle b = bundle[n];
            if (n < SRC_X_OFF || n == SRC_RUN) return *b.CurPtr++;
            if (n == SRC_X_OFF || n == SRC_Y_OFF) return (sbyte)*b.CurPtr++;
            int ret = *(short*)b.CurPtr;
            b.CurPtr += 2;
            return ret;
        }

        void BinkbInitBundles()
        {
            for (int i = 0; i < BINKB_NB_SRC; i++)
            {
                bundle[i].CurDec = bundle[i].CurPtr = bundle[i].Data;
                bundle[i].Len = 13;
            }
        }

        int BinkbReadBundle(int n)
        {
            int bits = BinkbBundleSizes[n];
            int mask = 1 << (bits - 1);
            bool issigned = BinkbBundleSigned[n] != 0;
            Bundle b = bundle[n];
            int len = CheckReadVal(b);
            if (len == 0) return 0;
            if (b.DataEnd - b.CurDec < len * (1 + (bits > 8 ? 1 : 0))) return -1;
            if (bits <= 8)
            {
                if (!issigned) for (int i = 0; i < len; i++) *b.CurDec++ = (byte)GetBits(bits);
                else for (int i = 0; i < len; i++) *b.CurDec++ = (byte)(GetBits(bits) - mask);
            }
            else
            {
                short* dst = (short*)b.CurDec;
                if (!issigned) for (int i = 0; i < len; i++) *dst++ = (short)GetBits(bits);
                else for (int i = 0; i < len; i++) *dst++ = (short)(GetBits(bits) - mask);
                b.CurDec = (byte*)dst;
            }
            return 0;
        }

        int BinkbGetValue(int n)
        {
            int bits = BinkbBundleSizes[n];
            Bundle b = bundle[n];
            if (bits <= 8)
            {
                int val = *b.CurPtr++;
                return BinkbBundleSigned[n] != 0 ? (sbyte)val : val;
            }
            short ret = *(short*)b.CurPtr;
            b.CurPtr += 2;
            return ret;
        }

        // ---------------------------------------------------------------- DCT and residue

        /// <summary>Returns the quantizer index (or -1 on error); coefCount gets the number of coefficients.</summary>
        int ReadDctCoeffs(int* block, byte[] scan, ref int coefCount, int* coefIdx, int q)
        {
            int* coefList = stackalloc int[128];
            int* modeList = stackalloc int[128];
            int listStart = 64, listEnd = 64;
            int count = 0;
            if (BitsLeft < 4) return -1;

            coefList[listEnd] = 4; modeList[listEnd++] = 0;
            coefList[listEnd] = 24; modeList[listEnd++] = 0;
            coefList[listEnd] = 44; modeList[listEnd++] = 0;
            coefList[listEnd] = 1; modeList[listEnd++] = 3;
            coefList[listEnd] = 2; modeList[listEnd++] = 3;
            coefList[listEnd] = 3; modeList[listEnd++] = 3;

            for (int bits = GetBits(4) - 1; bits >= 0; bits--)
            {
                int listPos = listStart;
                while (listPos < listEnd)
                {
                    if ((modeList[listPos] | coefList[listPos]) == 0 || GetBit() == 0)
                    {
                        listPos++;
                        continue;
                    }
                    int ccoef = coefList[listPos];
                    int mode = modeList[listPos];
                    if (mode == 0 || mode == 2)
                    {
                        if (mode == 0)
                        {
                            coefList[listPos] = ccoef + 4;
                            modeList[listPos] = 1;
                        }
                        else
                        {
                            coefList[listPos] = 0;
                            modeList[listPos++] = 0;
                        }
                        for (int i = 0; i < 4; i++, ccoef++)
                        {
                            if (GetBit() != 0)
                            {
                                coefList[--listStart] = ccoef;
                                modeList[listStart] = 3;
                            }
                            else
                            {
                                int t;
                                if (bits == 0)
                                {
                                    t = 1 - (GetBit() << 1);
                                }
                                else
                                {
                                    t = GetBits(bits) | 1 << bits;
                                    int sign = -GetBit();
                                    t = (t ^ sign) - sign;
                                }
                                block[scan[ccoef]] = t;
                                coefIdx[count++] = ccoef;
                            }
                        }
                    }
                    else if (mode == 1)
                    {
                        modeList[listPos] = 2;
                        for (int i = 0; i < 3; i++)
                        {
                            ccoef += 4;
                            coefList[listEnd] = ccoef;
                            modeList[listEnd++] = 2;
                        }
                    }
                    else // 3
                    {
                        int t;
                        if (bits == 0)
                        {
                            t = 1 - (GetBit() << 1);
                        }
                        else
                        {
                            t = GetBits(bits) | 1 << bits;
                            int sign = -GetBit();
                            t = (t ^ sign) - sign;
                        }
                        block[scan[ccoef]] = t;
                        coefIdx[count++] = ccoef;
                        coefList[listPos] = 0;
                        modeList[listPos++] = 0;
                    }
                }
            }

            int quantIdx;
            if (q == -1)
            {
                quantIdx = GetBits(4);
            }
            else
            {
                quantIdx = q;
                if ((uint)quantIdx > 15u) return -1;
            }
            coefCount = count;
            return quantIdx;
        }

        static void UnquantizeDctCoeffs(int* block, int[] quant, int qbase, int coefCount, int* coefIdx, byte[] scan)
        {
            block[0] = (block[0] * quant[qbase]) >> 11;
            for (int i = 0; i < coefCount; i++)
            {
                int idx = coefIdx[i];
                block[scan[idx]] = (block[scan[idx]] * quant[qbase + idx]) >> 11;
            }
        }

        int ReadResidue(short* block, int masksCount)
        {
            int* coefList = stackalloc int[128];
            int* modeList = stackalloc int[128];
            int* nzCoeff = stackalloc int[64];
            int nzCoeffCount = 0;
            int listStart = 64, listEnd = 64;
            byte[] scan = BinkScan;

            coefList[listEnd] = 4; modeList[listEnd++] = 0;
            coefList[listEnd] = 24; modeList[listEnd++] = 0;
            coefList[listEnd] = 44; modeList[listEnd++] = 0;
            coefList[listEnd] = 0; modeList[listEnd++] = 2;

            for (int mask = 1 << GetBits(3); mask != 0; mask >>= 1)
            {
                for (int i = 0; i < nzCoeffCount; i++)
                {
                    if (GetBit() == 0) continue;
                    if (block[nzCoeff[i]] < 0) block[nzCoeff[i]] -= (short)mask;
                    else block[nzCoeff[i]] += (short)mask;
                    masksCount--;
                    if (masksCount < 0) return 0;
                }
                int listPos = listStart;
                while (listPos < listEnd)
                {
                    if ((coefList[listPos] | modeList[listPos]) == 0 || GetBit() == 0)
                    {
                        listPos++;
                        continue;
                    }
                    int ccoef = coefList[listPos];
                    int mode = modeList[listPos];
                    if (mode == 0 || mode == 2)
                    {
                        if (mode == 0)
                        {
                            coefList[listPos] = ccoef + 4;
                            modeList[listPos] = 1;
                        }
                        else
                        {
                            coefList[listPos] = 0;
                            modeList[listPos++] = 0;
                        }
                        for (int i = 0; i < 4; i++, ccoef++)
                        {
                            if (GetBit() != 0)
                            {
                                coefList[--listStart] = ccoef;
                                modeList[listStart] = 3;
                            }
                            else
                            {
                                nzCoeff[nzCoeffCount++] = scan[ccoef];
                                int sign = -GetBit();
                                block[scan[ccoef]] = (short)((mask ^ sign) - sign);
                                masksCount--;
                                if (masksCount < 0) return 0;
                            }
                        }
                    }
                    else if (mode == 1)
                    {
                        modeList[listPos] = 2;
                        for (int i = 0; i < 3; i++)
                        {
                            ccoef += 4;
                            coefList[listEnd] = ccoef;
                            modeList[listEnd++] = 2;
                        }
                    }
                    else // 3
                    {
                        nzCoeff[nzCoeffCount++] = scan[ccoef];
                        int sign = -GetBit();
                        block[scan[ccoef]] = (short)((mask ^ sign) - sign);
                        coefList[listPos] = 0;
                        modeList[listPos++] = 0;
                        masksCount--;
                        if (masksCount < 0) return 0;
                    }
                }
            }
            return 0;
        }

        // ---------------------------------------------------------------- DSP (libavcodec/binkdsp.c, hpeldsp, blockdsp)

        const int A1 = 2896, A2 = 2217, A3 = 3784, A4 = -5352;

        static void IdctCol(int* dest, int* src)
        {
            if ((src[8] | src[16] | src[24] | src[32] | src[40] | src[48] | src[56]) == 0)
            {
                dest[0] = dest[8] = dest[16] = dest[24] = dest[32] = dest[40] = dest[48] = dest[56] = src[0];
                return;
            }
            int a0 = src[0] + src[32];
            int a1 = src[0] - src[32];
            int a2 = src[16] + src[48];
            int a3 = (A1 * (src[16] - src[48])) >> 11;
            int a4 = src[40] + src[24];
            int a5 = src[40] - src[24];
            int a6 = src[8] + src[56];
            int a7 = src[8] - src[56];
            int b0 = a4 + a6;
            int b1 = (A3 * (a5 + a7)) >> 11;
            int b2 = ((A4 * a5) >> 11) - b0 + b1;
            int b3 = ((A1 * (a6 - a4)) >> 11) - b2;
            int b4 = ((A2 * a7) >> 11) + b3 - b1;
            dest[0] = a0 + a2 + b0;
            dest[8] = a1 + a3 - a2 + b2;
            dest[16] = a1 - a3 + a2 + b3;
            dest[24] = a0 - a2 - b4;
            dest[32] = a0 - a2 + b4;
            dest[40] = a1 - a3 + a2 - b3;
            dest[48] = a1 + a3 - a2 - b2;
            dest[56] = a0 + a2 - b0;
        }

        // IDCT_ROW into ints (MUNGE_ROW).
        static void IdctRow(int* dest, int* src)
        {
            int a0 = src[0] + src[4];
            int a1 = src[0] - src[4];
            int a2 = src[2] + src[6];
            int a3 = (A1 * (src[2] - src[6])) >> 11;
            int a4 = src[5] + src[3];
            int a5 = src[5] - src[3];
            int a6 = src[1] + src[7];
            int a7 = src[1] - src[7];
            int b0 = a4 + a6;
            int b1 = (A3 * (a5 + a7)) >> 11;
            int b2 = ((A4 * a5) >> 11) - b0 + b1;
            int b3 = ((A1 * (a6 - a4)) >> 11) - b2;
            int b4 = ((A2 * a7) >> 11) + b3 - b1;
            dest[0] = (a0 + a2 + b0 + 0x7F) >> 8;
            dest[1] = (a1 + a3 - a2 + b2 + 0x7F) >> 8;
            dest[2] = (a1 - a3 + a2 + b3 + 0x7F) >> 8;
            dest[3] = (a0 - a2 - b4 + 0x7F) >> 8;
            dest[4] = (a0 - a2 + b4 + 0x7F) >> 8;
            dest[5] = (a1 - a3 + a2 - b3 + 0x7F) >> 8;
            dest[6] = (a1 + a3 - a2 - b2 + 0x7F) >> 8;
            dest[7] = (a0 + a2 - b0 + 0x7F) >> 8;
        }

        static void IdctPut(byte* dest, int linesize, int* block)
        {
            int* temp = stackalloc int[64];
            int* row = stackalloc int[8];
            for (int i = 0; i < 8; i++) IdctCol(temp + i, block + i);
            for (int i = 0; i < 8; i++)
            {
                IdctRow(row, temp + 8 * i);
                byte* d = dest + i * linesize;
                for (int j = 0; j < 8; j++) d[j] = (byte)row[j];     // uint8_t store: wraps like the C code
            }
        }

        static void IdctAdd(byte* dest, int linesize, int* block)
        {
            int* temp = stackalloc int[64];
            for (int i = 0; i < 8; i++) IdctCol(temp + i, block + i);
            for (int i = 0; i < 8; i++) IdctRow(block + 8 * i, temp + 8 * i);
            for (int i = 0; i < 8; i++, dest += linesize, block += 8)
                for (int j = 0; j < 8; j++) dest[j] = (byte)(dest[j] + block[j]);
        }

        static void ScaleBlock(byte* src, byte* dst, int linesize)
        {
            for (int j = 0; j < 8; j++, src += 8, dst += 2 * linesize)
            {
                byte* d2 = dst + linesize;
                for (int i = 0; i < 8; i++)
                {
                    byte v = src[i];
                    dst[2 * i] = dst[2 * i + 1] = d2[2 * i] = d2[2 * i + 1] = v;
                }
            }
        }

        static void AddPixels8(byte* pixels, short* block, int lineSize)
        {
            for (int i = 0; i < 8; i++, pixels += lineSize, block += 8)
                for (int j = 0; j < 8; j++) pixels[j] = (byte)(pixels[j] + block[j]);
        }

        static void PutPixels8(byte* dst, byte* src, int stride)
        {
            for (int i = 0; i < 8; i++, dst += stride, src += stride) *(ulong*)dst = *(ulong*)src;
        }

        static void PutPixels8x8Overlapped(byte* dst, byte* src, int stride)
        {
            ulong* tmp = stackalloc ulong[8];
            for (int i = 0; i < 8; i++) tmp[i] = *(ulong*)(src + i * stride);
            for (int i = 0; i < 8; i++) *(ulong*)(dst + i * stride) = tmp[i];
        }

        static void FillBlock(byte* dst, int v, int stride, int w, int h)
        {
            byte b = (byte)v;
            for (int i = 0; i < h; i++, dst += stride)
                for (int j = 0; j < w; j++) dst[j] = b;
        }

        // ---------------------------------------------------------------- plane decoding

        int BinkPutPixels(byte* dst, byte* prev, int stride, byte* refStart, byte* refEnd)
        {
            int xoff = GetValue(SRC_X_OFF);
            int yoff = GetValue(SRC_Y_OFF);
            byte* rf = prev + xoff + yoff * stride;
            if (rf < refStart || rf > refEnd) return -1;   // "Copy out of bounds"
            PutPixels8(dst, rf, stride);
            return 0;
        }

        int BinkDecodePlane(int planeIdx, bool isChroma)
        {
            short* block = stackalloc short[64];
            byte* ublock = stackalloc byte[64];
            int* dctblock = stackalloc int[64];
            int* coordmap = stackalloc int[64];
            int* coefIdx = stackalloc int[64];
            int coefCount = 0;
            int stride = planeStride[planeIdx];
            int shift = isChroma ? 1 : 0;
            int bw = isChroma ? (width + 15) >> 4 : (width + 7) >> 3;
            int bh = isChroma ? (height + 15) >> 4 : (height + 7) >> 3;
            int pw = width >> shift, ph = height >> shift;
            byte* frameData = curBase + planeOff[planeIdx];
            byte* lastData = (lastValid ? lastBase : curBase) + planeOff[planeIdx];

            if (version == 'k' && GetBit() != 0)
            {
                int fill = GetBits(8);
                for (int i = 0; i < ph; i++) Memset(frameData + i * stride, fill, pw);
                goto end;
            }

            InitLengths(Math.Max(pw, 8), bw);
            for (int i = 0; i < BINK_NB_SRC; i++)
                if (ReadBundle(i) < 0) return -1;

            byte* refStart = lastData;
            byte* refEnd = refStart + (bw - 1 + stride * (bh - 1)) * 8;

            for (int i = 0; i < 64; i++) coordmap[i] = (i & 7) + (i >> 3) * stride;

            for (int by = 0; by < bh; by++)
            {
                if (ReadBlockTypes(bundle[SRC_BLOCK_TYPES]) < 0) return -1;
                if (ReadBlockTypes(bundle[SRC_SUB_BLOCK_TYPES]) < 0) return -1;
                if (ReadColors(bundle[SRC_COLORS]) < 0) return -1;
                if (ReadPatterns(bundle[SRC_PATTERN]) < 0) return -1;
                if (ReadMotionValues(bundle[SRC_X_OFF]) < 0) return -1;
                if (ReadMotionValues(bundle[SRC_Y_OFF]) < 0) return -1;
                if (ReadDcs(bundle[SRC_INTRA_DC], DC_START_BITS, 0) < 0) return -1;
                if (ReadDcs(bundle[SRC_INTER_DC], DC_START_BITS, 1) < 0) return -1;
                if (ReadRuns(bundle[SRC_RUN]) < 0) return -1;

                byte* dst = frameData + 8 * by * stride;
                byte* prev = lastData + 8 * by * stride;
                for (int bx = 0; bx < bw; bx++, dst += 8, prev += 8)
                {
                    int blk = GetValue(SRC_BLOCK_TYPES);
                    // 16x16 block type on odd line means part of the already decoded block, so skip it
                    if (((by & 1) != 0 || (bx & 1) != 0) && blk == SCALED_BLOCK)
                    {
                        bx++;
                        dst += 8;
                        prev += 8;
                        continue;
                    }
                    int v, quantIdx;
                    switch (blk)
                    {
                        case SKIP_BLOCK:
                            PutPixels8(dst, prev, stride);
                            break;
                        case SCALED_BLOCK:
                            blk = GetValue(SRC_SUB_BLOCK_TYPES);
                            switch (blk)
                            {
                                case RUN_BLOCK:
                                {
                                    if (BitsLeft < 4) return -1;
                                    byte[] pat = BinkPatterns;
                                    int sp = GetBits(4) * 64;
                                    int i = 0;
                                    do
                                    {
                                        int run = GetValue(SRC_RUN) + 1;
                                        i += run;
                                        if (i > 64) return -1;  // "Run went out of bounds"
                                        if (GetBit() != 0)
                                        {
                                            v = GetValue(SRC_COLORS);
                                            for (int j = 0; j < run; j++) ublock[pat[sp++]] = (byte)v;
                                        }
                                        else
                                        {
                                            for (int j = 0; j < run; j++) ublock[pat[sp++]] = (byte)GetValue(SRC_COLORS);
                                        }
                                    } while (i < 63);
                                    if (i == 63) ublock[pat[sp++]] = (byte)GetValue(SRC_COLORS);
                                    break;
                                }
                                case INTRA_BLOCK:
                                    for (int i = 0; i < 64; i++) dctblock[i] = 0;
                                    dctblock[0] = GetValue(SRC_INTRA_DC);
                                    quantIdx = ReadDctCoeffs(dctblock, BinkScan, ref coefCount, coefIdx, -1);
                                    if (quantIdx < 0) return -1;
                                    UnquantizeDctCoeffs(dctblock, BinkIntraQuant, quantIdx * 64, coefCount, coefIdx, BinkScan);
                                    IdctPut(ublock, 8, dctblock);
                                    break;
                                case FILL_BLOCK:
                                    v = GetValue(SRC_COLORS);
                                    FillBlock(dst, v, stride, 16, 16);
                                    break;
                                case PATTERN_BLOCK:
                                {
                                    int c0 = GetValue(SRC_COLORS), c1 = GetValue(SRC_COLORS);
                                    for (int j = 0; j < 8; j++)
                                    {
                                        v = GetValue(SRC_PATTERN);
                                        for (int i = 0; i < 8; i++, v >>= 1)
                                            ublock[i + j * 8] = (byte)((v & 1) != 0 ? c1 : c0);
                                    }
                                    break;
                                }
                                case RAW_BLOCK:
                                    for (int j = 0; j < 8; j++)
                                        for (int i = 0; i < 8; i++)
                                            ublock[i + j * 8] = (byte)GetValue(SRC_COLORS);
                                    break;
                                default:
                                    return -1;  // "Incorrect 16x16 block type"
                            }
                            if (blk != FILL_BLOCK) ScaleBlock(ublock, dst, stride);
                            bx++;
                            dst += 8;
                            prev += 8;
                            break;
                        case MOTION_BLOCK:
                            if (BinkPutPixels(dst, prev, stride, refStart, refEnd) < 0) return -1;
                            break;
                        case RUN_BLOCK:
                        {
                            byte[] pat = BinkPatterns;
                            int sp = GetBits(4) * 64;
                            int i = 0;
                            do
                            {
                                int run = GetValue(SRC_RUN) + 1;
                                i += run;
                                if (i > 64) return -1;
                                if (GetBit() != 0)
                                {
                                    v = GetValue(SRC_COLORS);
                                    for (int j = 0; j < run; j++) dst[coordmap[pat[sp++]]] = (byte)v;
                                }
                                else
                                {
                                    for (int j = 0; j < run; j++) dst[coordmap[pat[sp++]]] = (byte)GetValue(SRC_COLORS);
                                }
                            } while (i < 63);
                            if (i == 63) dst[coordmap[pat[sp++]]] = (byte)GetValue(SRC_COLORS);
                            break;
                        }
                        case RESIDUE_BLOCK:
                            if (BinkPutPixels(dst, prev, stride, refStart, refEnd) < 0) return -1;
                            for (int i = 0; i < 64; i++) block[i] = 0;
                            v = GetBits(7);
                            ReadResidue(block, v);
                            AddPixels8(dst, block, stride);
                            break;
                        case INTRA_BLOCK:
                            for (int i = 0; i < 64; i++) dctblock[i] = 0;
                            dctblock[0] = GetValue(SRC_INTRA_DC);
                            quantIdx = ReadDctCoeffs(dctblock, BinkScan, ref coefCount, coefIdx, -1);
                            if (quantIdx < 0) return -1;
                            UnquantizeDctCoeffs(dctblock, BinkIntraQuant, quantIdx * 64, coefCount, coefIdx, BinkScan);
                            IdctPut(dst, stride, dctblock);
                            break;
                        case FILL_BLOCK:
                            v = GetValue(SRC_COLORS);
                            FillBlock(dst, v, stride, 8, 8);
                            break;
                        case INTER_BLOCK:
                            if (BinkPutPixels(dst, prev, stride, refStart, refEnd) < 0) return -1;
                            for (int i = 0; i < 64; i++) dctblock[i] = 0;
                            dctblock[0] = GetValue(SRC_INTER_DC);
                            quantIdx = ReadDctCoeffs(dctblock, BinkScan, ref coefCount, coefIdx, -1);
                            if (quantIdx < 0) return -1;
                            UnquantizeDctCoeffs(dctblock, BinkInterQuant, quantIdx * 64, coefCount, coefIdx, BinkScan);
                            IdctAdd(dst, stride, dctblock);
                            break;
                        case PATTERN_BLOCK:
                        {
                            int c0 = GetValue(SRC_COLORS), c1 = GetValue(SRC_COLORS);
                            for (int i = 0; i < 8; i++)
                            {
                                v = GetValue(SRC_PATTERN);
                                for (int j = 0; j < 8; j++, v >>= 1)
                                    dst[i * stride + j] = (byte)((v & 1) != 0 ? c1 : c0);
                            }
                            break;
                        }
                        case RAW_BLOCK:
                        {
                            Bundle cb = bundle[SRC_COLORS];
                            for (int i = 0; i < 8; i++) *(ulong*)(dst + i * stride) = *(ulong*)(cb.CurPtr + i * 8);
                            cb.CurPtr += 64;
                            break;
                        }
                        default:
                            return -1;  // "Unknown block type"
                    }
                }
            }

        end:
            if ((gbIdx & 0x1F) != 0)    // next plane data starts at 32-bit boundary
                SkipBits(32 - (gbIdx & 0x1F));
            return 0;
        }

        // Revision 'b' (the old format): in-place decoding, other bundles and quantizers.
        static int[] binkbIntraQuant, binkbInterQuant;

        static void BinkbCalcQuant()
        {
            if (binkbIntraQuant != null) return;
            int[] s = {
                1073741824,1489322693,1402911301,1262586814,1073741824, 843633538, 581104888, 296244703,
                1489322693,2065749918,1945893874,1751258219,1489322693,1170153332, 806015634, 410903207,
                1402911301,1945893874,1832991949,1649649171,1402911301,1102260336, 759250125, 387062357,
                1262586814,1751258219,1649649171,1484645031,1262586814, 992008094, 683307060, 348346918,
                1073741824,1489322693,1402911301,1262586814,1073741824, 843633538, 581104888, 296244703,
                 843633538,1170153332,1102260336, 992008094, 843633538, 662838617, 456571181, 232757969,
                 581104888, 806015634, 759250125, 683307060, 581104888, 456571181, 314491699, 160326478,
                 296244703, 410903207, 387062357, 348346918, 296244703, 232757969, 160326478,  81733730,
            };
            int[] intra = new int[16 * 64], inter = new int[16 * 64];
            byte[] invScan = new byte[64];
            for (int i = 0; i < 64; i++) invScan[BinkScan[i]] = (byte)i;
            const long C = 1L << 30;
            for (int j = 0; j < 16; j++)
                for (int i = 0; i < 64; i++)
                {
                    int k = invScan[i];
                    intra[j * 64 + k] = (int)(BinkbIntraSeed[i] * (long)s[i] * BinkbNum[j] / (BinkbDen[j] * (C >> 12)));
                    inter[j * 64 + k] = (int)(BinkbInterSeed[i] * (long)s[i] * BinkbNum[j] / (BinkbDen[j] * (C >> 12)));
                }
            binkbInterQuant = inter;
            binkbIntraQuant = intra;
        }

        // Motion copy of revision 'b': a reference outside the plane is skipped (FFmpeg only warns).
        static void BinkbCopy(byte* dst, byte* rf, int stride, byte* refStart, byte* refEnd)
        {
            if (rf < refStart || rf > refEnd) return;
            if (rf + 8 * stride < dst || rf >= dst + 8 * stride) PutPixels8(dst, rf, stride);
            else PutPixels8x8Overlapped(dst, rf, stride);
        }

        int BinkbDecodePlane(int planeIdx, bool isKey, bool isChroma)
        {
            short* block = stackalloc short[64];
            int* dctblock = stackalloc int[64];
            int* coordmap = stackalloc int[64];
            int* coefIdx = stackalloc int[64];
            int coefCount = 0;
            int ybias = isKey ? -15 : 0;
            int stride = planeStride[planeIdx];
            int bw = isChroma ? (width + 15) >> 4 : (width + 7) >> 3;
            int bh = isChroma ? (height + 15) >> 4 : (height + 7) >> 3;
            byte* frameData = curBase + planeOff[planeIdx];

            BinkbInitBundles();
            byte* refStart = frameData;
            byte* refEnd = frameData + ((bh - 1) * stride + bw - 1) * 8;

            for (int i = 0; i < 64; i++) coordmap[i] = (i & 7) + (i >> 3) * stride;

            for (int by = 0; by < bh; by++)
            {
                for (int i = 0; i < BINKB_NB_SRC; i++)
                    if (BinkbReadBundle(i) < 0) return -1;

                byte* dst = frameData + 8 * by * stride;
                for (int bx = 0; bx < bw; bx++, dst += 8)
                {
                    int blk = BinkbGetValue(BINKB_SRC_BLOCK_TYPES);
                    int v, qp, quantIdx, xoff, yoff;
                    switch (blk)
                    {
                        case 0:
                            break;
                        case 1:
                        {
                            byte[] pat = BinkPatterns;
                            int sp = GetBits(4) * 64;
                            int i = 0;
                            do
                            {
                                int mode = GetBit();
                                int run = GetBits(BinkbRunbits[i]) + 1;
                                i += run;
                                if (i > 64) return -1;
                                if (mode != 0)
                                {
                                    v = BinkbGetValue(BINKB_SRC_COLORS);
                                    for (int j = 0; j < run; j++) dst[coordmap[pat[sp++]]] = (byte)v;
                                }
                                else
                                {
                                    for (int j = 0; j < run; j++)
                                        dst[coordmap[pat[sp++]]] = (byte)BinkbGetValue(BINKB_SRC_COLORS);
                                }
                            } while (i < 63);
                            if (i == 63) dst[coordmap[pat[sp++]]] = (byte)BinkbGetValue(BINKB_SRC_COLORS);
                            break;
                        }
                        case 2:
                            for (int i = 0; i < 64; i++) dctblock[i] = 0;
                            dctblock[0] = BinkbGetValue(BINKB_SRC_INTRA_DC);
                            qp = BinkbGetValue(BINKB_SRC_INTRA_Q);
                            quantIdx = ReadDctCoeffs(dctblock, BinkScan, ref coefCount, coefIdx, qp);
                            if (quantIdx < 0) return -1;
                            UnquantizeDctCoeffs(dctblock, binkbIntraQuant, quantIdx * 64, coefCount, coefIdx, BinkScan);
                            IdctPut(dst, stride, dctblock);
                            break;
                        case 3:
                            xoff = BinkbGetValue(BINKB_SRC_X_OFF);
                            yoff = BinkbGetValue(BINKB_SRC_Y_OFF) + ybias;
                            BinkbCopy(dst, dst + xoff + yoff * stride, stride, refStart, refEnd);
                            for (int i = 0; i < 64; i++) block[i] = 0;
                            v = BinkbGetValue(BINKB_SRC_INTER_COEFS);
                            ReadResidue(block, v);
                            AddPixels8(dst, block, stride);
                            break;
                        case 4:
                            xoff = BinkbGetValue(BINKB_SRC_X_OFF);
                            yoff = BinkbGetValue(BINKB_SRC_Y_OFF) + ybias;
                            BinkbCopy(dst, dst + xoff + yoff * stride, stride, refStart, refEnd);
                            for (int i = 0; i < 64; i++) dctblock[i] = 0;
                            dctblock[0] = BinkbGetValue(BINKB_SRC_INTER_DC);
                            qp = BinkbGetValue(BINKB_SRC_INTER_Q);
                            quantIdx = ReadDctCoeffs(dctblock, BinkScan, ref coefCount, coefIdx, qp);
                            if (quantIdx < 0) return -1;
                            UnquantizeDctCoeffs(dctblock, binkbInterQuant, quantIdx * 64, coefCount, coefIdx, BinkScan);
                            IdctAdd(dst, stride, dctblock);
                            break;
                        case 5:
                            v = BinkbGetValue(BINKB_SRC_COLORS);
                            FillBlock(dst, v, stride, 8, 8);
                            break;
                        case 6:
                        {
                            int c0 = BinkbGetValue(BINKB_SRC_COLORS), c1 = BinkbGetValue(BINKB_SRC_COLORS);
                            for (int i = 0; i < 8; i++)
                            {
                                v = BinkbGetValue(BINKB_SRC_PATTERN);
                                for (int j = 0; j < 8; j++, v >>= 1)
                                    dst[i * stride + j] = (byte)((v & 1) != 0 ? c1 : c0);
                            }
                            break;
                        }
                        case 7:
                            xoff = BinkbGetValue(BINKB_SRC_X_OFF);
                            yoff = BinkbGetValue(BINKB_SRC_Y_OFF) + ybias;
                            BinkbCopy(dst, dst + xoff + yoff * stride, stride, refStart, refEnd);
                            break;
                        case 8:
                        {
                            Bundle cb = bundle[BINKB_SRC_COLORS];
                            for (int i = 0; i < 8; i++) *(ulong*)(dst + i * stride) = *(ulong*)(cb.CurPtr + i * 8);
                            cb.CurPtr += 64;
                            break;
                        }
                        default:
                            return -1;
                    }
                }
            }
            if ((gbIdx & 0x1F) != 0) SkipBits(32 - (gbIdx & 0x1F));
            return 0;
        }

        /// <summary>decode_frame(): decodes one video packet into frameCur, then it becomes the "last" frame.</summary>
        void DecodeFrame(byte[] data, int off, int size)
        {
            bool ok = true;
            fixed (byte* pk = data)
            fixed (byte* bm = bundleMem)
            fixed (byte* cur = frameCur)
            fixed (byte* last = frameLast)
            fixed (ushort* vt = VlcTable)
            {
                gbBuf = pk + off;
                gbIdx = 0;
                gbSize = size * 8;
                gbLimit = gbSize + 8;
                vlc = vt;
                curBase = cur;
                lastBase = last;
                for (int i = 0; i < BINKB_NB_SRC; i++)
                {
                    bundle[i].Data = bm + bundle[i].DataOff;
                    bundle[i].DataEnd = bm + bundle[i].DataEndOff;
                    bundle[i].CurDec = bundle[i].CurPtr = bundle[i].Data;
                }

                if (hasAlpha)
                {
                    if (version >= 'i') SkipBits(32);
                    if (BinkDecodePlane(3, false) < 0) ok = false;
                }
                if (ok)
                {
                    if (version >= 'i') SkipBits(32);
                    frameNum++;
                    for (int plane = 0; plane < 3; plane++)
                    {
                        int planeIdx = (plane == 0 || !swapPlanes) ? plane : (plane ^ 3);
                        int ret = version > 'b' ? BinkDecodePlane(planeIdx, plane != 0)
                                                : BinkbDecodePlane(planeIdx, frameNum == 1, plane != 0);
                        if (ret < 0) { ok = false; break; }
                        if (gbIdx >= gbSize) break;
                    }
                }
                gbBuf = null; vlc = null; curBase = null; lastBase = null;
                for (int i = 0; i < BINKB_NB_SRC; i++)
                    bundle[i].Data = bundle[i].DataEnd = bundle[i].CurDec = bundle[i].CurPtr = null;
            }
            // A broken frame is dropped like FFmpeg does; the previous picture stays on show.
            if (ok && version > 'b')
            {
                byte[] t = frameLast; frameLast = frameCur; frameCur = t;
                lastValid = true;
            }
        }

        // ---------------------------------------------------------------- YUV 4:2:0 to 24-bit RGB

        int[] tabY, tabRV, tabGU, tabGV, tabBU;
        byte[] clamp;

        void BuildYuvTables()
        {
            // BT.601; revision 'k' is full range (AVCOL_RANGE_JPEG), the others limited (MPEG) range.
            bool full = version == 'k';
            double ky = full ? 1.0 : 255.0 / 219.0, kc = full ? 1.0 : 255.0 / 224.0;
            tabY = new int[256]; tabRV = new int[256]; tabGU = new int[256]; tabGV = new int[256]; tabBU = new int[256];
            for (int i = 0; i < 256; i++)
            {
                tabY[i] = (int)Math.Round((full ? i : i - 16) * ky * 65536) + 32768;
                tabRV[i] = (int)Math.Round((i - 128) * kc * 1.402 * 65536);
                tabGU[i] = (int)Math.Round(-(i - 128) * kc * 1.772 * 0.114 / 0.587 * 65536);
                tabGV[i] = (int)Math.Round(-(i - 128) * kc * 1.402 * 0.299 / 0.587 * 65536);
                tabBU[i] = (int)Math.Round((i - 128) * kc * 1.772 * 65536);
            }
            clamp = new byte[1024 + 256];
            for (int i = 0; i < clamp.Length; i++) clamp[i] = (byte)Math.Max(0, Math.Min(255, i - 512));
        }

        void ConvertToRgb(Bitmap target)
        {
            BitmapData bd = target.LockBits(new Rectangle(0, 0, width, height), ImageLockMode.WriteOnly,
                                            PixelFormat.Format24bppRgb);
            try
            {
                fixed (byte* f = frameLast)
                fixed (int* ty = tabY, trv = tabRV, tgu = tabGU, tgv = tabGV, tbu = tabBU)
                fixed (byte* cl0 = clamp)
                {
                    byte* cl = cl0 + 512;
                    int ys = planeStride[0], cs = planeStride[1];
                    for (int y = 0; y < height; y++)
                    {
                        byte* yp = f + planeOff[0] + y * ys;
                        byte* up = f + planeOff[1] + (y >> 1) * cs;
                        byte* vp = f + planeOff[2] + (y >> 1) * cs;
                        byte* d = (byte*)bd.Scan0 + (long)y * bd.Stride;
                        // Two pixels per chroma sample (the planes are padded, so an odd width reads one spare).
                        for (int x = 0; x < width; x += 2, d += 6)
                        {
                            int u = *up++, v = *vp++;
                            int bu = tbu[u], g = tgu[u] + tgv[v], rv = trv[v];
                            int l = ty[yp[x]];
                            d[0] = cl[(l + bu) >> 16];
                            d[1] = cl[(l + g) >> 16];
                            d[2] = cl[(l + rv) >> 16];
                            if (x + 1 == width) break;
                            l = ty[yp[x + 1]];
                            d[3] = cl[(l + bu) >> 16];
                            d[4] = cl[(l + g) >> 16];
                            d[5] = cl[(l + rv) >> 16];
                        }
                    }
                }
            }
            finally
            {
                target.UnlockBits(bd);
            }
        }

        /// <summary>For tests: the last decoded frame as packed yuv420p (width x height, chroma (w+1)/2 x (h+1)/2).</summary>
        internal byte[] GetYuv420()
        {
            int cw = (width + 1) >> 1, ch = (height + 1) >> 1;
            byte[] o = new byte[width * height + 2 * cw * ch];
            int p = 0;
            for (int y = 0; y < height; y++, p += width)
                Buffer.BlockCopy(frameLast, planeOff[0] + y * planeStride[0], o, p, width);
            for (int pl = 1; pl <= 2; pl++)
                for (int y = 0; y < ch; y++, p += cw)
                    Buffer.BlockCopy(frameLast, planeOff[pl] + y * planeStride[pl], o, p, cw);
            return o;
        }

        // ---------------------------------------------------------------- tables (libavcodec/binkdata.h)

        // bink_scan[64], flattened
        static readonly byte[] BinkScan = {
            0, 1, 8, 9, 2, 3, 10, 11, 4, 5, 12, 13, 6, 7, 14, 15,
            20, 21, 28, 29, 22, 23, 30, 31, 16, 17, 24, 25, 32, 33, 40, 41,
            34, 35, 42, 43, 48, 49, 56, 57, 50, 51, 58, 59, 18, 19, 26, 27,
            36, 37, 44, 45, 38, 39, 46, 47, 52, 53, 60, 61, 54, 55, 62, 63,
        };
        // bink_tree_bits[16][16], flattened
        static readonly byte[] BinkTreeBits = {
            0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
            0, 1, 3, 5, 7, 9, 11, 13, 15, 19, 21, 23, 25, 27, 29, 31,
            0, 2, 1, 9, 5, 21, 13, 29, 3, 19, 11, 27, 7, 23, 15, 31,
            0, 2, 6, 1, 9, 5, 13, 29, 3, 19, 11, 27, 7, 23, 15, 31,
            0, 4, 2, 6, 1, 9, 5, 13, 3, 19, 11, 27, 7, 23, 15, 31,
            0, 4, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 23, 15, 31,
            0, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 27, 7, 23, 15, 31,
            0, 1, 5, 3, 19, 11, 27, 59, 7, 39, 23, 55, 15, 47, 31, 63,
            0, 1, 3, 19, 11, 43, 27, 59, 7, 39, 23, 55, 15, 47, 31, 63,
            0, 1, 5, 13, 3, 19, 11, 27, 7, 39, 23, 55, 15, 47, 31, 63,
            0, 2, 1, 5, 13, 3, 19, 11, 27, 7, 23, 55, 15, 47, 31, 63,
            0, 1, 9, 5, 13, 3, 19, 11, 27, 7, 23, 55, 15, 47, 31, 63,
            0, 2, 1, 3, 19, 11, 27, 59, 7, 39, 23, 55, 15, 47, 31, 63,
            0, 1, 5, 3, 7, 39, 23, 55, 15, 79, 47, 111, 31, 95, 63, 127,
            0, 1, 5, 3, 7, 23, 55, 119, 15, 79, 47, 111, 31, 95, 63, 127,
            0, 2, 1, 5, 3, 7, 39, 23, 55, 15, 47, 111, 31, 95, 63, 127,
        };
        // bink_tree_lens[16][16], flattened
        static readonly byte[] BinkTreeLens = {
            4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
            1, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
            2, 2, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
            2, 3, 3, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
            3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5,
            3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5,
            2, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5,
            1, 3, 3, 5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
            1, 2, 5, 5, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
            1, 3, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 6,
            2, 2, 3, 4, 4, 5, 5, 5, 5, 5, 6, 6, 6, 6, 6, 6,
            1, 4, 4, 4, 4, 5, 5, 5, 5, 5, 6, 6, 6, 6, 6, 6,
            2, 2, 2, 5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
            1, 3, 3, 3, 6, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7,
            1, 3, 3, 3, 5, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
            2, 2, 3, 3, 3, 6, 6, 6, 6, 6, 7, 7, 7, 7, 7, 7,
        };
        // bink_patterns[16][64], flattened
        static readonly byte[] BinkPatterns = {
            0, 8, 16, 24, 32, 40, 48, 56, 57, 49, 41, 33, 25, 17, 9, 1,
            2, 10, 18, 26, 34, 42, 50, 58, 59, 51, 43, 35, 27, 19, 11, 3,
            4, 12, 20, 28, 36, 44, 52, 60, 61, 53, 45, 37, 29, 21, 13, 5,
            6, 14, 22, 30, 38, 46, 54, 62, 63, 55, 47, 39, 31, 23, 15, 7,
            59, 58, 57, 56, 48, 49, 50, 51, 43, 42, 41, 40, 32, 33, 34, 35,
            27, 26, 25, 24, 16, 17, 18, 19, 11, 10, 9, 8, 0, 1, 2, 3,
            4, 5, 6, 7, 15, 14, 13, 12, 20, 21, 22, 23, 31, 30, 29, 28,
            36, 37, 38, 39, 47, 46, 45, 44, 52, 53, 54, 55, 63, 62, 61, 60,
            25, 17, 18, 26, 27, 19, 11, 3, 2, 10, 9, 1, 0, 8, 16, 24,
            32, 40, 48, 56, 57, 49, 41, 42, 50, 58, 59, 51, 43, 35, 34, 33,
            29, 21, 22, 30, 31, 23, 15, 7, 6, 14, 13, 5, 4, 12, 20, 28,
            36, 44, 52, 60, 61, 53, 45, 46, 54, 62, 63, 55, 47, 39, 38, 37,
            3, 11, 2, 10, 1, 9, 0, 8, 16, 24, 17, 25, 18, 26, 19, 27,
            35, 43, 34, 42, 33, 41, 32, 40, 48, 56, 49, 57, 50, 58, 51, 59,
            60, 52, 61, 53, 62, 54, 63, 55, 47, 39, 46, 38, 45, 37, 44, 36,
            28, 20, 29, 21, 30, 22, 31, 23, 15, 7, 14, 6, 13, 5, 12, 4,
            24, 25, 16, 17, 8, 9, 0, 1, 2, 3, 10, 11, 18, 19, 26, 27,
            28, 29, 20, 21, 12, 13, 4, 5, 6, 7, 14, 15, 22, 23, 30, 31,
            39, 38, 47, 46, 55, 54, 63, 62, 61, 60, 53, 52, 45, 44, 37, 36,
            35, 34, 43, 42, 51, 50, 59, 58, 57, 56, 49, 48, 41, 40, 33, 32,
            0, 1, 2, 3, 8, 9, 10, 11, 16, 17, 18, 19, 24, 25, 26, 27,
            32, 33, 34, 35, 40, 41, 42, 43, 48, 49, 50, 51, 56, 57, 58, 59,
            4, 5, 6, 7, 12, 13, 14, 15, 20, 21, 22, 23, 28, 29, 30, 31,
            36, 37, 38, 39, 44, 45, 46, 47, 52, 53, 54, 55, 60, 61, 62, 63,
            6, 7, 15, 14, 13, 5, 12, 4, 3, 11, 2, 10, 9, 1, 0, 8,
            16, 24, 17, 25, 18, 26, 19, 27, 20, 28, 21, 29, 22, 30, 23, 31,
            39, 47, 38, 46, 37, 45, 36, 44, 35, 43, 34, 42, 33, 41, 32, 40,
            49, 48, 56, 57, 58, 50, 59, 51, 60, 52, 61, 53, 54, 55, 63, 62,
            0, 1, 2, 3, 4, 5, 6, 7, 15, 14, 13, 12, 11, 10, 9, 8,
            16, 17, 18, 19, 20, 21, 22, 23, 31, 30, 29, 28, 27, 26, 25, 24,
            32, 33, 34, 35, 36, 37, 38, 39, 47, 46, 45, 44, 43, 42, 41, 40,
            48, 49, 50, 51, 52, 53, 54, 55, 63, 62, 61, 60, 59, 58, 57, 56,
            0, 8, 9, 1, 2, 3, 11, 10, 18, 19, 27, 26, 25, 17, 16, 24,
            32, 40, 41, 33, 34, 35, 43, 42, 50, 49, 48, 56, 57, 58, 59, 51,
            52, 60, 61, 62, 63, 55, 54, 53, 45, 44, 36, 37, 38, 46, 47, 39,
            31, 23, 22, 30, 29, 28, 20, 21, 13, 12, 4, 5, 6, 14, 15, 7,
            24, 25, 16, 17, 8, 9, 0, 1, 2, 3, 10, 11, 18, 19, 26, 27,
            28, 29, 20, 21, 12, 13, 4, 5, 6, 7, 14, 15, 22, 23, 30, 31,
            38, 39, 46, 47, 54, 55, 62, 63, 60, 61, 52, 53, 44, 45, 36, 37,
            34, 35, 42, 43, 50, 51, 58, 59, 56, 57, 48, 49, 40, 41, 32, 33,
            0, 8, 1, 9, 2, 10, 3, 11, 19, 27, 18, 26, 17, 25, 16, 24,
            32, 40, 33, 41, 34, 42, 35, 43, 51, 59, 50, 58, 49, 57, 48, 56,
            60, 52, 61, 53, 62, 54, 63, 55, 47, 39, 46, 38, 45, 37, 44, 36,
            31, 23, 30, 22, 29, 21, 28, 20, 12, 4, 13, 5, 14, 6, 15, 7,
            0, 8, 16, 24, 25, 26, 27, 19, 11, 3, 2, 1, 9, 17, 18, 10,
            4, 12, 20, 28, 29, 30, 31, 23, 15, 7, 6, 5, 13, 21, 22, 14,
            36, 44, 52, 60, 61, 62, 63, 55, 47, 39, 38, 37, 45, 53, 54, 46,
            32, 40, 48, 56, 57, 58, 59, 51, 43, 35, 34, 33, 41, 49, 50, 42,
            0, 8, 9, 1, 2, 3, 11, 10, 19, 27, 26, 18, 17, 16, 24, 25,
            33, 32, 40, 41, 42, 34, 35, 43, 51, 59, 58, 50, 49, 57, 56, 48,
            52, 60, 61, 53, 54, 62, 63, 55, 47, 39, 38, 46, 45, 44, 36, 37,
            29, 28, 20, 21, 22, 30, 31, 23, 14, 15, 7, 6, 5, 13, 12, 4,
            24, 16, 8, 0, 1, 2, 3, 11, 19, 27, 26, 25, 17, 10, 9, 18,
            28, 20, 12, 4, 5, 6, 7, 15, 23, 31, 30, 29, 21, 14, 13, 22,
            60, 52, 44, 36, 37, 38, 39, 47, 55, 63, 62, 61, 53, 46, 45, 54,
            56, 48, 40, 32, 33, 34, 35, 43, 51, 59, 58, 57, 49, 42, 41, 50,
            0, 8, 9, 1, 2, 10, 18, 17, 16, 24, 25, 26, 27, 19, 11, 3,
            7, 6, 14, 15, 23, 22, 21, 13, 5, 4, 12, 20, 28, 29, 30, 31,
            63, 62, 54, 55, 47, 46, 45, 53, 61, 60, 52, 44, 36, 37, 38, 39,
            56, 48, 49, 57, 58, 50, 42, 41, 40, 32, 33, 34, 35, 43, 51, 59,
            0, 1, 8, 9, 16, 17, 24, 25, 32, 33, 40, 41, 48, 49, 56, 57,
            58, 59, 50, 51, 42, 43, 34, 35, 26, 27, 18, 19, 10, 11, 2, 3,
            4, 5, 12, 13, 20, 21, 28, 29, 36, 37, 44, 45, 52, 53, 60, 61,
            62, 63, 54, 55, 46, 47, 38, 39, 30, 31, 22, 23, 14, 15, 6, 7,
        };
        // bink_intra_quant[16][64], flattened
        static readonly int[] BinkIntraQuant = {
            0x010000, 0x016315, 0x01E83D, 0x02A535, 0x014E7B, 0x016577, 0x02F1E6, 0x02724C,
            0x010000, 0x00EEDA, 0x024102, 0x017F9B, 0x00BE80, 0x00611E, 0x01083C, 0x00A552,
            0x021F88, 0x01DC53, 0x027FAD, 0x01F697, 0x014819, 0x00A743, 0x015A31, 0x009688,
            0x02346F, 0x030EE5, 0x01FBFA, 0x02C096, 0x01D000, 0x028396, 0x019247, 0x01F9AA,
            0x02346F, 0x01FBFA, 0x01DC53, 0x0231B8, 0x012F12, 0x01E06C, 0x00CB10, 0x0119A8,
            0x01C48C, 0x019748, 0x014E86, 0x0122AF, 0x02C628, 0x027F20, 0x0297B5, 0x023F32,
            0x025000, 0x01AB6B, 0x01D122, 0x0159B3, 0x012669, 0x008D43, 0x00EE1F, 0x0075ED,
            0x01490C, 0x010288, 0x00F735, 0x00EF51, 0x00E0F1, 0x0072AD, 0x00A4D8, 0x006517,
            0x015555, 0x01D971, 0x028AFC, 0x0386F1, 0x01BDF9, 0x01DC9F, 0x03ED33, 0x034311,
            0x015555, 0x013E78, 0x030158, 0x01FF7A, 0x00FE00, 0x00817D, 0x01604F, 0x00DC6D,
            0x02D4B5, 0x027B19, 0x0354E7, 0x029E1F, 0x01B577, 0x00DF04, 0x01CD96, 0x00C8B6,
            0x02F095, 0x0413DC, 0x02A54E, 0x03AB73, 0x026AAB, 0x035A1E, 0x02185E, 0x02A238,
            0x02F095, 0x02A54E, 0x027B19, 0x02ECF5, 0x019418, 0x028090, 0x010EC0, 0x01778A,
            0x025B66, 0x021F0B, 0x01BE09, 0x018394, 0x03B2E0, 0x03542A, 0x0374F1, 0x02FEEE,
            0x031555, 0x0239E4, 0x026C2D, 0x01CCEE, 0x01888C, 0x00BC59, 0x013D7E, 0x009D3C,
            0x01B6BB, 0x0158B5, 0x01499C, 0x013F17, 0x012BEC, 0x0098E6, 0x00DBCB, 0x0086C9,
            0x01AAAB, 0x024FCE, 0x032DBB, 0x0468AD, 0x022D78, 0x0253C7, 0x04E87F, 0x0413D5,
            0x01AAAB, 0x018E16, 0x03C1AE, 0x027F58, 0x013D80, 0x00A1DC, 0x01B863, 0x011388,
            0x0389E2, 0x0319DF, 0x042A21, 0x0345A7, 0x0222D4, 0x0116C5, 0x0240FC, 0x00FAE3,
            0x03ACBA, 0x0518D3, 0x034EA1, 0x04964F, 0x030555, 0x0430A5, 0x029E76, 0x034AC5,
            0x03ACBA, 0x034EA1, 0x0319DF, 0x03A833, 0x01F91E, 0x0320B4, 0x015270, 0x01D56D,
            0x02F23F, 0x02A6CE, 0x022D8B, 0x01E479, 0x049F98, 0x042935, 0x04522D, 0x03BEA9,
            0x03DAAB, 0x02C85D, 0x030738, 0x02402A, 0x01EAAF, 0x00EB6F, 0x018CDE, 0x00C48A,
            0x022469, 0x01AEE2, 0x019C02, 0x018EDD, 0x0176E7, 0x00BF20, 0x0112BE, 0x00A87B,
            0x020000, 0x02C62A, 0x03D07A, 0x054A69, 0x029CF6, 0x02CAEF, 0x05E3CC, 0x04E499,
            0x020000, 0x01DDB4, 0x048204, 0x02FF36, 0x017D01, 0x00C23C, 0x021077, 0x014AA3,
            0x043F0F, 0x03B8A6, 0x04FF5A, 0x03ED2E, 0x029032, 0x014E86, 0x02B461, 0x012D11,
            0x0468DF, 0x061DCA, 0x03F7F5, 0x05812C, 0x03A000, 0x05072C, 0x03248D, 0x03F353,
            0x0468DF, 0x03F7F5, 0x03B8A6, 0x046370, 0x025E24, 0x03C0D8, 0x019620, 0x02334F,
            0x038919, 0x032E91, 0x029D0D, 0x02455E, 0x058C50, 0x04FE3F, 0x052F69, 0x047E65,
            0x04A000, 0x0356D6, 0x03A243, 0x02B365, 0x024CD2, 0x011A85, 0x01DC3E, 0x00EBD9,
            0x029218, 0x020510, 0x01EE69, 0x01DEA2, 0x01C1E2, 0x00E559, 0x0149B0, 0x00CA2D,
            0x02AAAB, 0x03B2E3, 0x0515F8, 0x070DE2, 0x037BF2, 0x03B93E, 0x07DA65, 0x068621,
            0x02AAAB, 0x027CF0, 0x0602B1, 0x03FEF3, 0x01FC01, 0x0102FA, 0x02C09F, 0x01B8DA,
            0x05A96A, 0x04F632, 0x06A9CE, 0x053C3E, 0x036AED, 0x01BE09, 0x039B2D, 0x01916B,
            0x05E129, 0x0827B8, 0x054A9C, 0x0756E5, 0x04D555, 0x06B43B, 0x0430BC, 0x05446F,
            0x05E129, 0x054A9C, 0x04F632, 0x05D9EB, 0x032830, 0x050121, 0x021D80, 0x02EF14,
            0x04B6CC, 0x043E16, 0x037C11, 0x030728, 0x0765C0, 0x06A855, 0x06E9E2, 0x05FDDB,
            0x062AAB, 0x0473C8, 0x04D85A, 0x0399DC, 0x031118, 0x0178B2, 0x027AFD, 0x013A77,
            0x036D76, 0x02B16A, 0x029337, 0x027E2E, 0x0257D8, 0x0131CC, 0x01B796, 0x010D91,
            0x038000, 0x04DACA, 0x06ACD5, 0x094238, 0x0492AE, 0x04E322, 0x0A4EA5, 0x08900C,
            0x038000, 0x0343FB, 0x07E388, 0x053E9F, 0x029AC1, 0x0153E8, 0x039CD0, 0x02429E,
            0x076E5B, 0x068322, 0x08BEDE, 0x06DF11, 0x047C57, 0x02496B, 0x04BBAB, 0x020EDD,
            0x07B786, 0x0AB421, 0x06F1ED, 0x09A20D, 0x065800, 0x08CC8E, 0x057FF7, 0x06E9D2,
            0x07B786, 0x06F1ED, 0x068322, 0x07AE04, 0x0424BF, 0x06917B, 0x02C6B8, 0x03D9CB,
            0x062FEB, 0x05917D, 0x0492D7, 0x03F964, 0x09B58C, 0x08BCEF, 0x0912F8, 0x07DD30,
            0x081800, 0x05D7F7, 0x065BF6, 0x04B9F1, 0x040670, 0x01EE69, 0x03416C, 0x019CBC,
            0x047FAA, 0x0388DC, 0x036138, 0x03459C, 0x03134C, 0x01915C, 0x0240F5, 0x0161CF,
            0x040000, 0x058C54, 0x07A0F4, 0x0A94D3, 0x0539EC, 0x0595DD, 0x0BC798, 0x09C932,
            0x040000, 0x03BB68, 0x090409, 0x05FE6D, 0x02FA01, 0x018477, 0x0420EE, 0x029547,
            0x087E1F, 0x07714C, 0x09FEB5, 0x07DA5D, 0x052064, 0x029D0D, 0x0568C3, 0x025A21,
            0x08D1BE, 0x0C3B94, 0x07EFEA, 0x0B0258, 0x074000, 0x0A0E59, 0x06491A, 0x07E6A7,
            0x08D1BE, 0x07EFEA, 0x07714C, 0x08C6E0, 0x04BC48, 0x0781B1, 0x032C3F, 0x04669F,
            0x071232, 0x065D22, 0x053A1A, 0x048ABC, 0x0B18A0, 0x09FC7F, 0x0A5ED3, 0x08FCC9,
            0x094000, 0x06ADAC, 0x074487, 0x0566CA, 0x0499A5, 0x02350B, 0x03B87B, 0x01D7B3,
            0x052430, 0x040A20, 0x03DCD3, 0x03BD45, 0x0383C5, 0x01CAB3, 0x029361, 0x01945A,
            0x050000, 0x06EF69, 0x098931, 0x0D3A07, 0x068867, 0x06FB55, 0x0EB97E, 0x0C3B7E,
            0x050000, 0x04AA42, 0x0B450B, 0x077E08, 0x03B881, 0x01E595, 0x05292A, 0x033A99,
            0x0A9DA7, 0x094D9F, 0x0C7E62, 0x09D0F4, 0x06687D, 0x034450, 0x06C2F4, 0x02F0AA,
            0x0B062D, 0x0F4A78, 0x09EBE4, 0x0DC2EE, 0x091000, 0x0C91EF, 0x07DB61, 0x09E050,
            0x0B062D, 0x09EBE4, 0x094D9F, 0x0AF898, 0x05EB59, 0x09621D, 0x03F74F, 0x058046,
            0x08D6BE, 0x07F46A, 0x0688A0, 0x05AD6B, 0x0DDEC8, 0x0C7B9F, 0x0CF687, 0x0B3BFB,
            0x0B9000, 0x085917, 0x0915A8, 0x06C07D, 0x05C00E, 0x02C24D, 0x04A69A, 0x024D9F,
            0x066D3C, 0x050CA7, 0x04D407, 0x04AC96, 0x0464B6, 0x023D5F, 0x033839, 0x01F971,
            0x060000, 0x08527E, 0x0B716E, 0x0FDF3C, 0x07D6E1, 0x0860CC, 0x11AB63, 0x0EADCB,
            0x060000, 0x05991C, 0x0D860D, 0x08FDA3, 0x047702, 0x0246B3, 0x063165, 0x03DFEA,
            0x0CBD2E, 0x0B29F1, 0x0EFE0F, 0x0BC78B, 0x07B096, 0x03EB93, 0x081D24, 0x038732,
            0x0D3A9C, 0x12595D, 0x0BE7DF, 0x108384, 0x0AE000, 0x0F1585, 0x096DA8, 0x0BD9FA,
            0x0D3A9C, 0x0BE7DF, 0x0B29F1, 0x0D2A50, 0x071A6B, 0x0B4289, 0x04C25F, 0x0699EE,
            0x0A9B4A, 0x098BB2, 0x07D727, 0x06D01A, 0x10A4F0, 0x0EFABE, 0x0F8E3C, 0x0D7B2E,
            0x0DE000, 0x0A0482, 0x0AE6CA, 0x081A2F, 0x06E677, 0x034F90, 0x0594B9, 0x02C38C,
            0x07B649, 0x060F2F, 0x05CB3C, 0x059BE7, 0x0545A7, 0x02B00C, 0x03DD11, 0x025E87,
            0x080000, 0x0B18A8, 0x0F41E8, 0x1529A5, 0x0A73D7, 0x0B2BBB, 0x178F2F, 0x139264,
            0x080000, 0x0776CF, 0x120812, 0x0BFCD9, 0x05F402, 0x0308EF, 0x0841DC, 0x052A8E,
            0x10FC3E, 0x0EE297, 0x13FD69, 0x0FB4B9, 0x0A40C8, 0x053A1A, 0x0AD186, 0x04B442,
            0x11A37B, 0x187727, 0x0FDFD4, 0x1604B0, 0x0E8000, 0x141CB1, 0x0C9235, 0x0FCD4D,
            0x11A37B, 0x0FDFD4, 0x0EE297, 0x118DC0, 0x09788F, 0x0F0362, 0x06587F, 0x08CD3D,
            0x0E2463, 0x0CBA43, 0x0A7434, 0x091577, 0x163140, 0x13F8FE, 0x14BDA5, 0x11F992,
            0x128000, 0x0D5B58, 0x0E890D, 0x0ACD94, 0x093349, 0x046A15, 0x0770F7, 0x03AF65,
            0x0A4861, 0x08143F, 0x07B9A6, 0x077A89, 0x070789, 0x039565, 0x0526C2, 0x0328B4,
            0x0C0000, 0x10A4FD, 0x16E2DB, 0x1FBE78, 0x0FADC3, 0x10C198, 0x2356C7, 0x1D5B96,
            0x0C0000, 0x0B3237, 0x1B0C1A, 0x11FB46, 0x08EE03, 0x048D66, 0x0C62CA, 0x07BFD5,
            0x197A5D, 0x1653E3, 0x1DFC1E, 0x178F16, 0x0F612C, 0x07D727, 0x103A49, 0x070E64,
            0x1A7539, 0x24B2BB, 0x17CFBD, 0x210709, 0x15C000, 0x1E2B0A, 0x12DB4F, 0x17B3F4,
            0x1A7539, 0x17CFBD, 0x1653E3, 0x1A54A0, 0x0E34D7, 0x168513, 0x0984BE, 0x0D33DC,
            0x153695, 0x131765, 0x0FAE4E, 0x0DA033, 0x2149E1, 0x1DF57D, 0x1F1C78, 0x1AF65B,
            0x1BC000, 0x140904, 0x15CD94, 0x10345E, 0x0DCCEE, 0x069F20, 0x0B2972, 0x058718,
            0x0F6C91, 0x0C1E5E, 0x0B9678, 0x0B37CE, 0x0A8B4E, 0x056018, 0x07BA22, 0x04BD0E,
            0x110000, 0x179466, 0x206C0C, 0x2CF87F, 0x16362A, 0x17BCED, 0x321044, 0x299714,
            0x110000, 0x0FDC79, 0x265125, 0x19794E, 0x0CA685, 0x0672FB, 0x118BF4, 0x0AFA6D,
            0x241804, 0x1FA181, 0x2A7A80, 0x21600A, 0x15C9A9, 0x0B1B77, 0x16FD3C, 0x09FF0D,
            0x257B66, 0x33FD33, 0x21BBA2, 0x2EC9F7, 0x1ED000, 0x2ABCF9, 0x1AB6B0, 0x219444,
            0x257B66, 0x21BBA2, 0x1FA181, 0x254D38, 0x142030, 0x1FE730, 0x0D7C0E, 0x12B423,
            0x1E0D52, 0x1B0BCF, 0x1636EE, 0x134D9E, 0x2F28A9, 0x2A711B, 0x2C12FF, 0x263256,
            0x275000, 0x1C621B, 0x1EE33C, 0x16F4DB, 0x138CFB, 0x09616E, 0x0FD00C, 0x07D4B7,
            0x15D9CE, 0x112B06, 0x106A80, 0x0FE464, 0x0EF004, 0x079D77, 0x0AF25B, 0x06B67F,
            0x160000, 0x1E83CF, 0x29F53D, 0x3A3286, 0x1CBE90, 0x1EB842, 0x40C9C2, 0x35D293,
            0x160000, 0x1486BA, 0x319630, 0x20F756, 0x105F06, 0x085891, 0x16B51E, 0x0E3506,
            0x2EB5AA, 0x28EF20, 0x36F8E1, 0x2B30FE, 0x1C3225, 0x0E5FC7, 0x1DC030, 0x0CEFB7,
            0x308193, 0x4347AC, 0x2BA786, 0x3C8CE5, 0x27E000, 0x374EE7, 0x229212, 0x2B7494,
            0x308193, 0x2BA786, 0x28EF20, 0x3045D0, 0x1A0B89, 0x29494D, 0x11735D, 0x183469,
            0x26E410, 0x230039, 0x1CBF8F, 0x18FB09, 0x3D0771, 0x36ECBA, 0x390986, 0x316E52,
            0x32E000, 0x24BB33, 0x27F8E4, 0x1DB557, 0x194D09, 0x0C23BB, 0x1476A6, 0x0A2256,
            0x1C470A, 0x1637AD, 0x153E87, 0x1490FA, 0x1354B9, 0x09DAD6, 0x0E2A94, 0x08AFF0,
            0x1C0000, 0x26D64D, 0x3566AA, 0x4A11C2, 0x249572, 0x27190E, 0x527525, 0x44805E,
            0x1C0000, 0x1A1FD6, 0x3F1C3E, 0x29F4F9, 0x14D607, 0x0A9F44, 0x1CE683, 0x1214F0,
            0x3B72D9, 0x341911, 0x45F6F0, 0x36F889, 0x23E2BB, 0x124B5B, 0x25DD54, 0x1076E9,
            0x3DBC30, 0x55A109, 0x378F64, 0x4D1069, 0x32C000, 0x46646C, 0x2BFFB9, 0x374E8E,
            0x3DBC30, 0x378F64, 0x341911, 0x3D7020, 0x2125F5, 0x348BD6, 0x1635BC, 0x1ECE57,
            0x317F5B, 0x2C8BEB, 0x2496B6, 0x1FCB22, 0x4DAC61, 0x45E778, 0x4897C2, 0x3EE97F,
            0x40C000, 0x2EBFB5, 0x32DFAE, 0x25CF86, 0x203380, 0x0F734B, 0x1A0B5F, 0x0CE5E2,
            0x23FD53, 0x1C46DC, 0x1B09C4, 0x1A2CE1, 0x189A60, 0x0C8AE2, 0x1207A5, 0x0B0E77,
            0x220000, 0x2F28CC, 0x40D818, 0x59F0FE, 0x2C6C53, 0x2F79DA, 0x642089, 0x532E29,
            0x220000, 0x1FB8F1, 0x4CA24B, 0x32F29C, 0x194D09, 0x0CE5F7, 0x2317E8, 0x15F4DB,
            0x483007, 0x3F4303, 0x54F4FF, 0x42C014, 0x2B9351, 0x1636EE, 0x2DFA79, 0x13FE1A,
            0x4AF6CC, 0x67FA67, 0x437743, 0x5D93EE, 0x3DA000, 0x5579F1, 0x356D61, 0x432888,
            0x4AF6CC, 0x437743, 0x3F4303, 0x4A9A70, 0x284060, 0x3FCE60, 0x1AF81B, 0x256845,
            0x3C1AA5, 0x36179D, 0x2C6DDD, 0x269B3C, 0x5E5152, 0x54E237, 0x5825FE, 0x4C64AD,
            0x4EA000, 0x38C437, 0x3DC678, 0x2DE9B5, 0x2719F7, 0x12C2DB, 0x1FA018, 0x0FA96E,
            0x2BB39B, 0x22560C, 0x20D500, 0x1FC8C8, 0x1DE007, 0x0F3AEE, 0x15E4B7, 0x0D6CFE,
            0x2C0000, 0x3D079E, 0x53EA79, 0x74650C, 0x397D20, 0x3D7083, 0x819383, 0x6BA525,
            0x2C0000, 0x290D75, 0x632C61, 0x41EEAC, 0x20BE0C, 0x10B121, 0x2D6A3B, 0x1C6A0C,
            0x5D6B54, 0x51DE40, 0x6DF1C2, 0x5661FB, 0x38644B, 0x1CBF8F, 0x3B8060, 0x19DF6D,
            0x610326, 0x868F57, 0x574F0B, 0x7919CA, 0x4FC000, 0x6E9DCE, 0x452423, 0x56E928,
            0x610326, 0x574F0B, 0x51DE40, 0x608BA0, 0x341713, 0x52929A, 0x22E6BA, 0x3068D2,
            0x4DC821, 0x460071, 0x397F1E, 0x31F611, 0x7A0EE2, 0x6DD974, 0x72130C, 0x62DCA3,
            0x65C000, 0x497665, 0x4FF1C9, 0x3B6AAE, 0x329A12, 0x184776, 0x28ED4D, 0x1444AC,
            0x388E14, 0x2C6F5A, 0x2A7D0F, 0x2921F4, 0x26A973, 0x13B5AD, 0x1C5528, 0x115FDF,
        };
        // bink_inter_quant[16][64], flattened
        static readonly int[] BinkInterQuant = {
            0x010000, 0x017946, 0x01A5A9, 0x0248DC, 0x016363, 0x0152A7, 0x0243EC, 0x0209EA,
            0x012000, 0x00E248, 0x01BBDA, 0x015CBC, 0x00A486, 0x0053E0, 0x00F036, 0x008095,
            0x01B701, 0x016959, 0x01B0B9, 0x0153FD, 0x00F8E7, 0x007EE4, 0x00EA30, 0x007763,
            0x01B701, 0x0260EB, 0x019DE9, 0x023E1B, 0x017000, 0x01FE6E, 0x012DB5, 0x01A27B,
            0x01E0D1, 0x01B0B9, 0x018A33, 0x01718D, 0x00D87A, 0x014449, 0x007B9A, 0x00AB71,
            0x013178, 0x0112EA, 0x00AD08, 0x009BB9, 0x023D97, 0x020437, 0x021CCC, 0x01E6B4,
            0x018000, 0x012DB5, 0x0146D9, 0x0100CE, 0x00CFD2, 0x006E5C, 0x00B0E4, 0x005A2D,
            0x00E9CC, 0x00B7B1, 0x00846F, 0x006B85, 0x008337, 0x0042E5, 0x004A10, 0x002831,
            0x015555, 0x01F708, 0x023237, 0x030BD0, 0x01D9D9, 0x01C389, 0x03053B, 0x02B7E3,
            0x018000, 0x012DB5, 0x024FCE, 0x01D0FA, 0x00DB5D, 0x006FD5, 0x014048, 0x00AB71,
            0x024957, 0x01E1CC, 0x0240F7, 0x01C551, 0x014BDE, 0x00A92F, 0x013840, 0x009F2F,
            0x024957, 0x032BE4, 0x0227E1, 0x02FD7A, 0x01EAAB, 0x02A893, 0x019247, 0x022DF9,
            0x028116, 0x0240F7, 0x020D99, 0x01ECBC, 0x0120A3, 0x01B061, 0x00A4CE, 0x00E497,
            0x01974B, 0x016E8E, 0x00E6B5, 0x00CFA2, 0x02FCC9, 0x02B04A, 0x02D110, 0x0288F1,
            0x020000, 0x019247, 0x01B3CC, 0x015668, 0x011518, 0x009325, 0x00EBDA, 0x00783D,
            0x0137BB, 0x00F4ED, 0x00B093, 0x008F5C, 0x00AEF4, 0x005931, 0x0062BF, 0x003597,
            0x01AAAB, 0x0274CB, 0x02BEC4, 0x03CEC4, 0x02504F, 0x02346C, 0x03C689, 0x0365DC,
            0x01E000, 0x017922, 0x02E3C1, 0x024539, 0x011235, 0x008BCA, 0x01905A, 0x00D64D,
            0x02DBAD, 0x025A40, 0x02D134, 0x0236A5, 0x019ED6, 0x00D37B, 0x018650, 0x00C6FB,
            0x02DBAD, 0x03F6DD, 0x02B1D9, 0x03BCD8, 0x026555, 0x0352B8, 0x01F6D8, 0x02B977,
            0x03215C, 0x02D134, 0x029100, 0x0267EB, 0x0168CC, 0x021C7A, 0x00CE01, 0x011DBD,
            0x01FD1E, 0x01CA31, 0x012062, 0x01038A, 0x03BBFB, 0x035C5C, 0x038554, 0x032B2D,
            0x028000, 0x01F6D8, 0x0220C0, 0x01AC02, 0x015A5E, 0x00B7EF, 0x0126D1, 0x00964C,
            0x0185A9, 0x013228, 0x00DCB8, 0x00B333, 0x00DAB2, 0x006F7D, 0x007B6F, 0x0042FC,
            0x020000, 0x02F28D, 0x034B52, 0x0491B8, 0x02C6C5, 0x02A54E, 0x0487D8, 0x0413D5,
            0x024000, 0x01C48F, 0x0377B5, 0x02B977, 0x01490C, 0x00A7BF, 0x01E06C, 0x01012A,
            0x036E03, 0x02D2B3, 0x036172, 0x02A7FA, 0x01F1CE, 0x00FDC7, 0x01D460, 0x00EEC7,
            0x036E03, 0x04C1D6, 0x033BD1, 0x047C37, 0x02E000, 0x03FCDD, 0x025B6A, 0x0344F5,
            0x03C1A1, 0x036172, 0x031466, 0x02E31B, 0x01B0F5, 0x028892, 0x00F735, 0x0156E2,
            0x0262F1, 0x0225D5, 0x015A10, 0x013772, 0x047B2D, 0x04086E, 0x043998, 0x03CD69,
            0x030000, 0x025B6A, 0x028DB3, 0x02019B, 0x019FA3, 0x00DCB8, 0x0161C7, 0x00B45B,
            0x01D398, 0x016F63, 0x0108DD, 0x00D70A, 0x01066F, 0x0085C9, 0x00941F, 0x005062,
            0x02AAAB, 0x03EE11, 0x04646D, 0x0617A0, 0x03B3B2, 0x038713, 0x060A75, 0x056FC6,
            0x030000, 0x025B6A, 0x049F9B, 0x03A1F4, 0x01B6BB, 0x00DFAA, 0x028090, 0x0156E2,
            0x0492AE, 0x03C399, 0x0481ED, 0x038AA2, 0x0297BD, 0x01525F, 0x027080, 0x013E5E,
            0x0492AE, 0x0657C8, 0x044FC1, 0x05FAF4, 0x03D555, 0x055126, 0x03248D, 0x045BF2,
            0x05022D, 0x0481ED, 0x041B33, 0x03D979, 0x024147, 0x0360C3, 0x01499C, 0x01C92E,
            0x032E96, 0x02DD1C, 0x01CD6A, 0x019F43, 0x05F991, 0x056093, 0x05A220, 0x0511E1,
            0x040000, 0x03248D, 0x036799, 0x02ACCF, 0x022A2F, 0x01264B, 0x01D7B5, 0x00F079,
            0x026F75, 0x01E9D9, 0x016127, 0x011EB8, 0x015DE9, 0x00B262, 0x00C57F, 0x006B2D,
            0x038000, 0x052876, 0x05C3CF, 0x07FF02, 0x04DBD9, 0x04A148, 0x07EDBA, 0x0722B4,
            0x03F000, 0x0317FB, 0x06117C, 0x04C491, 0x023FD5, 0x01258F, 0x0348BD, 0x01C209,
            0x060085, 0x04F0B9, 0x05EA87, 0x04A5F5, 0x036728, 0x01BC1C, 0x0333A8, 0x01A1DB,
            0x060085, 0x085336, 0x05A8AE, 0x07D960, 0x050800, 0x06FA82, 0x041FF9, 0x05B8AE,
            0x0692DA, 0x05EA87, 0x0563B2, 0x050D6E, 0x02F5AD, 0x046F00, 0x01B09C, 0x02580C,
            0x042D25, 0x03C235, 0x025D9B, 0x022108, 0x07D78F, 0x070EC1, 0x0764CA, 0x06A777,
            0x054000, 0x041FF9, 0x0477F9, 0x0382D0, 0x02D75E, 0x018242, 0x026B1D, 0x013B9F,
            0x03324A, 0x0282ED, 0x01CF83, 0x017851, 0x01CB42, 0x00EA21, 0x010336, 0x008CAC,
            0x040000, 0x05E519, 0x0696A4, 0x092370, 0x058D8A, 0x054A9C, 0x090FB0, 0x0827AA,
            0x048000, 0x03891F, 0x06EF69, 0x0572EE, 0x029218, 0x014F7E, 0x03C0D8, 0x020254,
            0x06DC05, 0x05A565, 0x06C2E4, 0x054FF3, 0x03E39B, 0x01FB8E, 0x03A8C0, 0x01DD8D,
            0x06DC05, 0x0983AC, 0x0677A2, 0x08F86E, 0x05C000, 0x07F9B9, 0x04B6D4, 0x0689EB,
            0x078343, 0x06C2E4, 0x0628CC, 0x05C635, 0x0361EA, 0x051124, 0x01EE69, 0x02ADC5,
            0x04C5E1, 0x044BAA, 0x02B41F, 0x026EE5, 0x08F65A, 0x0810DD, 0x087330, 0x079AD1,
            0x060000, 0x04B6D4, 0x051B65, 0x040337, 0x033F47, 0x01B970, 0x02C38F, 0x0168B6,
            0x03A730, 0x02DEC6, 0x0211BA, 0x01AE14, 0x020CDD, 0x010B93, 0x01283E, 0x00A0C4,
            0x050000, 0x075E60, 0x083C4D, 0x0B6C4C, 0x06F0ED, 0x069D43, 0x0B539C, 0x0A3194,
            0x05A000, 0x046B67, 0x08AB44, 0x06CFAA, 0x03369E, 0x01A35E, 0x04B10F, 0x0282E8,
            0x089307, 0x070EBF, 0x08739C, 0x06A3F0, 0x04DC82, 0x027A72, 0x0492F0, 0x0254F0,
            0x089307, 0x0BE497, 0x08158B, 0x0B3689, 0x073000, 0x09F827, 0x05E489, 0x082C66,
            0x096413, 0x08739C, 0x07B2FF, 0x0737C2, 0x043A64, 0x06556D, 0x026A04, 0x035936,
            0x05F75A, 0x055E94, 0x036127, 0x030A9E, 0x0B33F1, 0x0A1514, 0x0A8FFC, 0x098186,
            0x078000, 0x05E489, 0x06623F, 0x050405, 0x040F19, 0x0227CC, 0x037473, 0x01C2E3,
            0x0490FC, 0x039677, 0x029629, 0x021999, 0x029015, 0x014E78, 0x01724E, 0x00C8F5,
            0x060000, 0x08D7A6, 0x09E1F6, 0x0DB528, 0x085450, 0x07EFEA, 0x0D9788, 0x0C3B7E,
            0x06C000, 0x054DAE, 0x0A671E, 0x082C66, 0x03DB24, 0x01F73E, 0x05A145, 0x03037D,
            0x0A4A08, 0x087818, 0x0A2455, 0x07F7ED, 0x05D569, 0x02F955, 0x057D20, 0x02CC54,
            0x0A4A08, 0x0E4582, 0x09B373, 0x0D74A5, 0x08A000, 0x0BF696, 0x07123E, 0x09CEE0,
            0x0B44E4, 0x0A2455, 0x093D32, 0x08A950, 0x0512DF, 0x0799B6, 0x02E59E, 0x0404A7,
            0x0728D2, 0x06717F, 0x040E2F, 0x03A657, 0x0D7187, 0x0C194B, 0x0CACC8, 0x0B683A,
            0x090000, 0x07123E, 0x07A918, 0x0604D2, 0x04DEEA, 0x029629, 0x042556, 0x021D11,
            0x057AC8, 0x044E28, 0x031A97, 0x02851E, 0x03134C, 0x01915C, 0x01BC5D, 0x00F126,
            0x080000, 0x0BCA33, 0x0D2D48, 0x1246E0, 0x0B1B15, 0x0A9538, 0x121F5F, 0x104F53,
            0x090000, 0x07123E, 0x0DDED2, 0x0AE5DD, 0x052430, 0x029EFD, 0x0781B1, 0x0404A7,
            0x0DB80B, 0x0B4ACB, 0x0D85C7, 0x0A9FE7, 0x07C736, 0x03F71D, 0x075180, 0x03BB1A,
            0x0DB80B, 0x130757, 0x0CEF44, 0x11F0DC, 0x0B8000, 0x0FF372, 0x096DA8, 0x0D13D6,
            0x0F0686, 0x0D85C7, 0x0C5198, 0x0B8C6A, 0x06C3D4, 0x0A2248, 0x03DCD3, 0x055B8A,
            0x098BC3, 0x089754, 0x05683E, 0x04DDC9, 0x11ECB4, 0x1021B9, 0x10E661, 0x0F35A3,
            0x0C0000, 0x096DA8, 0x0A36CB, 0x08066E, 0x067E8E, 0x0372E1, 0x05871E, 0x02D16B,
            0x074E60, 0x05BD8B, 0x042374, 0x035C28, 0x0419BB, 0x021726, 0x02507C, 0x014188,
            0x0C0000, 0x11AF4C, 0x13C3EC, 0x1B6A50, 0x10A89F, 0x0FDFD4, 0x1B2F0F, 0x1876FD,
            0x0D8000, 0x0A9B5D, 0x14CE3C, 0x1058CB, 0x07B649, 0x03EE7B, 0x0B4289, 0x0606FB,
            0x149410, 0x10F030, 0x1448AB, 0x0FEFDA, 0x0BAAD2, 0x05F2AB, 0x0AFA40, 0x0598A7,
            0x149410, 0x1C8B03, 0x1366E6, 0x1AE949, 0x114000, 0x17ED2B, 0x0E247C, 0x139DC1,
            0x1689C8, 0x1448AB, 0x127A63, 0x11529F, 0x0A25BE, 0x0F336D, 0x05CB3C, 0x08094E,
            0x0E51A4, 0x0CE2FE, 0x081C5D, 0x074CAE, 0x1AE30E, 0x183296, 0x195991, 0x16D074,
            0x120000, 0x0E247C, 0x0F5230, 0x0C09A5, 0x09BDD5, 0x052C51, 0x084AAC, 0x043A21,
            0x0AF590, 0x089C51, 0x06352E, 0x050A3B, 0x062698, 0x0322B9, 0x0378BA, 0x01E24D,
            0x110000, 0x190DAC, 0x1C0039, 0x26D69C, 0x17998C, 0x167D16, 0x2682AB, 0x22A891,
            0x132000, 0x0F06C3, 0x1D797F, 0x172876, 0x0AECE7, 0x0591D9, 0x0FF398, 0x0889E3,
            0x1D2717, 0x17FEEF, 0x1CBC47, 0x1693CA, 0x108754, 0x086D1D, 0x0F8D30, 0x07ED98,
            0x1D2717, 0x286F9A, 0x1B7C71, 0x261FD3, 0x187000, 0x21E552, 0x140904, 0x1BCA27,
            0x1FEDDC, 0x1CBC47, 0x1A2D62, 0x188A62, 0x0E6022, 0x1588DA, 0x083540, 0x0B6284,
            0x1448FE, 0x124192, 0x0B7D84, 0x0A574B, 0x2616FF, 0x2247AA, 0x23E98D, 0x2051FA,
            0x198000, 0x140904, 0x15B46F, 0x110DAA, 0x0DCCEE, 0x07541E, 0x0BBF1F, 0x05FD04,
            0x0F868B, 0x0C32C8, 0x08CB57, 0x0723D4, 0x08B6AD, 0x047130, 0x04EB08, 0x02AB42,
            0x160000, 0x206C0C, 0x243C86, 0x3242E8, 0x1E8A79, 0x1D1A59, 0x31D646, 0x2CDA25,
            0x18C000, 0x13722A, 0x2624C3, 0x1DF820, 0x0E2385, 0x073537, 0x14A4A7, 0x0B0CCC,
            0x25BA1D, 0x1F0DAE, 0x252FE4, 0x1D37BB, 0x1563D6, 0x0AE78E, 0x142021, 0x0A4288,
            0x25BA1D, 0x345430, 0x2391FB, 0x31565C, 0x1FA000, 0x2BDD7A, 0x19ED8D, 0x23F68C,
            0x2951EF, 0x252FE4, 0x21E061, 0x1FC224, 0x129A87, 0x1BDE47, 0x0A9F44, 0x0EBBBA,
            0x1A4058, 0x17A026, 0x0EDEAB, 0x0D61E9, 0x314AEF, 0x2C5CBE, 0x2E798A, 0x29D380,
            0x210000, 0x19ED8D, 0x1C16AE, 0x1611AE, 0x11DC06, 0x097BEA, 0x0F3391, 0x07BFE7,
            0x141787, 0x0FC93E, 0x0B617F, 0x093D6D, 0x0B46C1, 0x05BFA8, 0x065D55, 0x037437,
            0x1C0000, 0x2943B2, 0x2E1E7C, 0x3FF810, 0x26DEC9, 0x250A43, 0x3F6DCE, 0x3915A3,
            0x1F8000, 0x18BFD8, 0x308BE1, 0x262485, 0x11FEA9, 0x092C75, 0x1A45EB, 0x0E1049,
            0x300425, 0x2785C6, 0x2F5439, 0x252FA8, 0x1B393F, 0x0DE0E4, 0x199D41, 0x0D0EDC,
            0x300425, 0x4299B2, 0x2D456E, 0x3ECB00, 0x284000, 0x37D40F, 0x20FFCB, 0x2DC56D,
            0x3496D3, 0x2F5439, 0x2B1D93, 0x286B74, 0x17AD66, 0x2377FE, 0x0D84E2, 0x12C062,
            0x21692A, 0x1E11A5, 0x12ECDA, 0x110840, 0x3EBC76, 0x387608, 0x3B2652, 0x353BBA,
            0x2A0000, 0x20FFCB, 0x23BFC6, 0x1C1681, 0x16BAF1, 0x0C1213, 0x1358E8, 0x09DCF8,
            0x19924F, 0x141767, 0x0E7C16, 0x0BC28A, 0x0E5A0D, 0x075104, 0x0819B2, 0x04655D,
            0x220000, 0x321B58, 0x380072, 0x4DAD38, 0x2F3318, 0x2CFA2D, 0x4D0556, 0x455122,
            0x264000, 0x1E0D86, 0x3AF2FE, 0x2E50EB, 0x15D9CE, 0x0B23B2, 0x1FE730, 0x1113C7,
            0x3A4E2D, 0x2FFDDF, 0x39788E, 0x2D2795, 0x210EA8, 0x10DA39, 0x1F1A61, 0x0FDB2F,
            0x3A4E2D, 0x50DF33, 0x36F8E1, 0x4C3FA5, 0x30E000, 0x43CAA5, 0x281209, 0x37944D,
            0x3FDBB7, 0x39788E, 0x345AC4, 0x3114C3, 0x1CC044, 0x2B11B4, 0x106A80, 0x16C509,
            0x2891FC, 0x248324, 0x16FB08, 0x14AE97, 0x4C2DFD, 0x448F54, 0x47D31B, 0x40A3F5,
            0x330000, 0x281209, 0x2B68DF, 0x221B53, 0x1B99DB, 0x0EA83B, 0x177E3E, 0x0BFA09,
            0x1F0D17, 0x18658F, 0x1196AE, 0x0E47A8, 0x116D5A, 0x08E260, 0x09D60F, 0x055684,
            0x2C0000, 0x40D818, 0x48790C, 0x6485D0, 0x3D14F2, 0x3A34B2, 0x63AC8D, 0x59B44A,
            0x318000, 0x26E454, 0x4C4986, 0x3BF03F, 0x1C470A, 0x0E6A6E, 0x29494D, 0x161998,
            0x4B743A, 0x3E1B5C, 0x4A5FC7, 0x3A6F75, 0x2AC7AC, 0x15CF1D, 0x284041, 0x148510,
            0x4B743A, 0x68A861, 0x4723F6, 0x62ACB8, 0x3F4000, 0x57BAF3, 0x33DB1A, 0x47ED19,
            0x52A3DE, 0x4A5FC7, 0x43C0C2, 0x3F8448, 0x25350D, 0x37BC8E, 0x153E87, 0x1D7775,
            0x3480B0, 0x2F404C, 0x1DBD56, 0x1AC3D2, 0x6295DE, 0x58B97B, 0x5CF313, 0x53A701,
            0x420000, 0x33DB1A, 0x382D5C, 0x2C235D, 0x23B80D, 0x12F7D4, 0x1E6723, 0x0F7FCF,
            0x282F0E, 0x1F927D, 0x16C2FF, 0x127AD9, 0x168D83, 0x0B7F50, 0x0CBAAA, 0x06E86E,
        };
        // binkb_runbits[64], flattened
        static readonly byte[] BinkbRunbits = {
            6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
            6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
            5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
            4, 4, 4, 4, 4, 4, 4, 4, 3, 3, 3, 3, 2, 2, 1, 0,
        };
        // binkb_intra_seed[64], flattened
        static readonly byte[] BinkbIntraSeed = {
            16, 16, 16, 19, 16, 19, 22, 22, 22, 22, 26, 24, 26, 22, 22, 27,
            27, 27, 26, 26, 26, 29, 29, 29, 27, 27, 27, 26, 34, 34, 34, 29,
            29, 29, 27, 27, 37, 34, 34, 32, 32, 29, 29, 38, 37, 35, 35, 34,
            35, 40, 40, 40, 38, 38, 48, 48, 46, 46, 58, 56, 56, 69, 69, 83,
        };
        // binkb_inter_seed[64], flattened
        static readonly byte[] BinkbInterSeed = {
            16, 17, 17, 18, 18, 18, 19, 19, 19, 19, 20, 20, 20, 20, 20, 21,
            21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 23, 23, 23, 23,
            23, 23, 23, 23, 24, 24, 24, 25, 24, 24, 24, 25, 26, 26, 26, 26,
            25, 27, 27, 27, 27, 27, 28, 28, 28, 28, 30, 30, 30, 31, 31, 33,
        };
        // binkb_num[16], flattened
        static readonly byte[] BinkbNum = {
            1, 4, 5, 2, 7, 8, 3, 7, 4, 9, 5, 6, 7, 8, 9, 10,
        };
        // binkb_den[16], flattened
        static readonly byte[] BinkbDen = {
            1, 3, 3, 1, 3, 3, 1, 2, 1, 2, 1, 1, 1, 1, 1, 1,
        };
    }
}
