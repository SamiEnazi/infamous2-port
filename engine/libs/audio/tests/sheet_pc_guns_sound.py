"""Pictures (height = note, 0..12 kHz; bright = loud) and .wav files of what test_pc_guns_sound wrote.   python sheet_pc_guns_sound.py <dir>"""
import glob, os, sys, wave
import numpy as np
from PIL import Image, ImageDraw


def spec(x, w, h=220, n=1024):
    hop = max(1, len(x) // w)
    x = np.concatenate([x, np.zeros(n)])
    win = np.hanning(n)
    cols = [np.abs(np.fft.rfft(x[i * hop:i * hop + n] * win))[:n // 4] for i in range(w) if i * hop + n <= len(x)]
    m = 20 * np.log10(np.array(cols).T[::-1] / (n / 4) + 1e-6)
    m = np.clip((m + 80) / 70, 0, 1)
    im = np.stack([np.clip(m * 1.6, 0, 1), np.clip(m * 1.6 - 0.45, 0, 1), np.clip(0.35 * np.sin(m * 3.1) + np.clip(m * 3 - 2, 0, 1), 0, 1)], -1)
    return Image.fromarray((im * 255).astype(np.uint8)).resize((w, h))


def main(d):
    rows = []
    for f in sorted(glob.glob(os.path.join(d, "*.f32"))):
        name = os.path.basename(f)[:-4]
        x = np.fromfile(f, "<f4")
        ch = 2 if name in ("fight", "game") else 1
        with wave.open(f[:-4] + ".wav", "wb") as w:
            w.setnchannels(ch); w.setsampwidth(2); w.setframerate(48000); w.writeframes((np.clip(x, -1, 1) * 32767).astype("<i2").tobytes())
        rows.append((name, x.reshape(-1, ch).mean(1), ch))
    W = 620; cells = [r for r in rows if r[2] == 1]; wide = [r for r in rows if r[2] == 2]
    H = 250
    out = Image.new("RGB", (W * 3, H * ((len(cells) + 2) // 3 + len(wide))), (20, 20, 20)); dr = ImageDraw.Draw(out)
    for i, (name, x, _) in enumerate(cells):
        at = (i % 3 * W, i // 3 * H); out.paste(spec(x, W - 10), (at[0], at[1] + 20)); dr.text((at[0] + 4, at[1] + 4), "%s  %.1f s" % (name, len(x) / 48000), fill=(255, 255, 255))
    for i, (name, x, _) in enumerate(wide):
        at = (0, ((len(cells) + 2) // 3 + i) * H); out.paste(spec(x, W * 3 - 10), (0, at[1] + 20)); dr.text((4, at[1] + 4), "%s  %.1f s" % (name, len(x) / 48000), fill=(255, 255, 255))
    out.save(os.path.join(d, "sounds.png")); print(os.path.join(d, "sounds.png"))


main(sys.argv[1])
