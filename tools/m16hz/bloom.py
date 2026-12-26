# the glow round the bright blue places of a studio picture:  bloom.py <in.png> <out.png|jpg>
import sys, numpy as np
from PIL import Image, ImageFilter
def bloom(im):
    a = np.asarray(im.convert("RGB")).astype(np.float32) / 255; l = a ** 2.2; m = np.clip((l[..., 2:3] - .28) / .5, 0, 1) * np.clip((a[..., 2:3] - a[..., 0:1]) * 3.5, 0, 1)
    src = Image.fromarray((np.clip(l * m, 0, 1) * 255).astype(np.uint8)); o = l; k = im.width / 1920
    for r, s in ((6, .45), (22, .5), (70, .55)): o = o + (np.asarray(src.filter(ImageFilter.GaussianBlur(r * k))).astype(np.float32) / 255) * s * np.array([.45, .8, 1.25])
    h, w = o.shape[:2]; y, x = np.mgrid[0:h, 0:w]; v = 1 - .35 * (((x / w - .5) ** 2 + (y / h - .5) ** 2) * 2)[..., None]
    return Image.fromarray((np.clip(o * v, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8))
if __name__ == "__main__": bloom(Image.open(sys.argv[1])).save(sys.argv[2], quality=94)
