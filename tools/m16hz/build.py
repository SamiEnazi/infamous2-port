# "M16Hz": a lightning burst rifle, modelled from zero by this script (the handle and the helpers are Short Fuse's, the same maker). Nothing is loaded: no other model, picture, font or game file.
#   blender -b --factory-startup --python build.py -- <out.blend> [detail: 1 = full, 0.5 = for games]
# Units: 1 = 1 cm while building. x to the muzzle, y the gun's left, z up, 0 = the middle of the grip.
import math, os, sys
import bpy, bmesh
from mathutils import Matrix, Vector

ARGS = sys.argv[sys.argv.index("--") + 1:]
OUT = ARGS[0]
D = float(ARGS[1]) if len(ARGS) > 1 else 1.0
LO = D < 0.8
few = lambda n, least=5: max(least, round(n * D))
bpy.ops.wm.read_factory_settings(use_empty=True)
SC = bpy.context.scene
COL = bpy.data.collections.new("M16Hz - parts"); SC.collection.children.link(COL)
AX = 9.0                                    # the barrel's height
MAT = {}
MARK = dict(whole=0, share=1.0, stack=0)


def mat(name):
    if name not in MAT:
        MAT[name] = bpy.data.materials.new(name)
    return MAT[name]


def own(me):
    a = me.attributes.new("part", "FLOAT", "FACE"); x = (len(COL.objects) * 0.6180339) % 1.0
    a.data.foreach_set("value", [x] * len(me.polygons))
    for k, v, t in (("whole", int(MARK["whole"]), "INT"), ("share", MARK["share"], "FLOAT"), ("stack", MARK["stack"], "INT")):
        a = me.attributes.new(k, t, "FACE"); a.data.foreach_set("value", [v] * len(me.polygons))


class mark:
    """with mark(whole=1): these parts move, nothing of them is taken away; share: how large they lie in the picture (1 = as all); stack: small marks of one colour that all use one place of it"""
    def __init__(s, **k): s.k = k
    def __enter__(s): s.old = dict(MARK); MARK.update(s.k)
    def __exit__(s, *a): MARK.update(s.old)


def add(name, bm, material, angle=35, smooth=True):
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    me = bpy.data.meshes.new(name); bm.to_mesh(me); bm.free()
    if smooth:
        me.shade_smooth(); me.set_sharp_from_angle(angle=math.radians(angle))
    ob = bpy.data.objects.new(name, me); me.materials.append(mat(material)); COL.objects.link(ob); own(me)
    return ob


def bevel(bm, w, seg=2, angle=30):
    if w <= 0 or (LO and w < 0.1): return
    if LO: seg = 1
    e = [x for x in bm.edges if len(x.link_faces) == 2 and x.calc_face_angle(0) > math.radians(angle)]
    bmesh.ops.bevel(bm, geom=e, offset=w, offset_type="OFFSET", segments=seg, profile=0.5, affect="EDGES", clamp_overlap=True)


def spline(p, n):
    """a smooth line through the points (Catmull-Rom), n pieces between two"""
    p = [Vector(x) for x in p]; q = [2 * p[0] - p[1]] + p + [2 * p[-1] - p[-2]]; o = []
    n = few(n, 2)
    for i in range(1, len(q) - 2):
        a, b, c, d = q[i - 1:i + 3]
        for k in range(n):
            t = k / n
            o.append(0.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t + (3 * b - a - 3 * c + d) * t ** 3))
    return o + [p[-1]]


def rings(bm, R, closed=False, caps=True):
    """skin over a list of rings of points"""
    V = [[bm.verts.new(p) for p in r] for r in R]; n = len(R[0]); st = bm.loops.layers.uv.new("st"); far = 0.0; since = 0.0; last = None
    size = lambda r: sum((r[k] - r[k - 1]).length for k in range(n))
    for i in range(len(V) - (0 if closed else 1)):
        a, b = V[i], V[(i + 1) % len(V)]; ra, rb = R[i], R[(i + 1) % len(R)]
        step = max((ra[k] - rb[k]).length for k in range(0, n, max(1, n // 4))); way = Vector((size(rb) - size(ra), 6.283 * step)); way = way.normalized() if way.length > 1e-6 else way
        cut = last is not None and (since > 9.0 or way.dot(last) < 0.8); since = 0.0 if cut else since; last = way
        for k in range(n):
            f = bm.faces.new((a[k], a[(k + 1) % n], b[(k + 1) % n], b[k]))
            for l, c in zip(f.loops, ((far, k), (far, k + 1), (far + step, k + 1), (far + step, k))): l[st].uv = (c[0], c[1] / n)
            if cut: bm.edges.get((a[k], a[(k + 1) % n])).seam = True
        bm.edges.get((a[0], b[0])).seam = True
        if n > 9 and abs(way.x) > .75 and size(ra if size(ra) > size(rb) else rb) > 5:                      # a flat ring lies better in the picture as three pieces
            for k in (n // 3, 2 * n // 3): bm.edges.get((a[k], b[k])).seam = True
        far += step; since += step
    if closed:
        for k in range(n): bm.edges.get((V[0][k], V[0][(k + 1) % n])).seam = True
    elif caps:
        for v in (V[0][::-1], V[-1]):
            bm.faces.new(v)
            for k in range(n): bm.edges.get((v[k], v[(k + 1) % n])).seam = True
    bm.faces.layers.int.new("ring")
    for f in bm.faces: f[bm.faces.layers.int["ring"]] = 1


def lathe(name, prof, material, seg=32, at=(0, 0, AX), turn=None, phase=0.0, angle=35, wave=None, hole=False):
    """profile [(x, r)] turned about x, moved to `at`; r = 0 closes an end"""
    bm = bmesh.new(); R = []; seg = few(seg, 6)
    for x, r in prof:
        R.append([Vector((x, (r * (wave(k / seg, x) if wave else 1)) * math.cos(phase + 2 * math.pi * k / seg),
                          (r * (wave(k / seg, x) if wave else 1)) * math.sin(phase + 2 * math.pi * k / seg))) for k in range(seg)])
    if LO and seg > 6: angle = max(angle, 360 / seg + 4)                                      # few sides, but round ones
    rings(bm, R, closed=hole)
    M = Matrix.Translation(Vector(at)) @ (turn.to_4x4() if turn else Matrix.Identity(4)); bm.transform(M)
    return add(name, bm, material, angle)


def plate(name, pts, y0, y1, material, bev=0.12, seg=2, angle=35):
    """an outline in the side view (x, z), from y0 to y1"""
    bm = bmesh.new()
    a = [bm.verts.new((x, y0, z)) for x, z in pts]; b = [bm.verts.new((x, y1, z)) for x, z in pts]; n = len(pts)
    bm.faces.new(a); bm.faces.new(b[::-1])
    for k in range(n): bm.faces.new((a[k], b[k], b[(k + 1) % n], a[(k + 1) % n]))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces); bevel(bm, bev, seg)
    return add(name, bm, material, angle)


def frames(P):
    """directions along a line, turned as little as possible"""
    T = [(P[min(i + 1, len(P) - 1)] - P[max(i - 1, 0)]).normalized() for i in range(len(P))]
    u = Vector((0, 1, 0)); u = (u - T[0] * u.dot(T[0]));
    if u.length < 1e-3: u = Vector((1, 0, 0)) - T[0] * T[0].x
    u.normalize(); F = []
    for t in T:
        u = (u - t * u.dot(t)).normalized(); F.append((t, u, t.cross(u)))
    return F


def tube(name, P, r, material, seg=10, angle=40, radius=None):
    bm = bmesh.new(); R = []; seg = few(seg, 5)
    for i, (p, (t, u, v)) in enumerate(zip(P, frames(P))):
        q = r * (radius(i / (len(P) - 1)) if radius else 1)
        R.append([p + (u * math.cos(2 * math.pi * k / seg) + v * math.sin(2 * math.pi * k / seg)) * q for k in range(seg)])
    rings(bm, R); return add(name, bm, material, max(angle, 360 / seg + 4) if LO else angle)


def bar(name, P, w, h, material, corner=0.3, n=2, angle=30):
    """a flat or square bar along a line in the side view: w(t) half its width (y), h(t) half its height"""
    bm = bmesh.new(); R = []; n = 1 if LO else n
    for i, (p, (t, u, v)) in enumerate(zip(P, frames(P))):
        s = i / (len(P) - 1); a, b = w(s), h(s); c = min(a, b) * corner * 2 * 0.5; ring = []
        for sx, sy, a0 in ((1, 1, 0), (-1, 1, 90), (-1, -1, 180), (1, -1, 270)):
            for k in range(n + 1):
                g = math.radians(a0 + 90 * k / n)
                ring.append(p + u * (sx * (a - c) + c * math.cos(g)) + v * (sy * (b - c) + c * math.sin(g)))
        R.append(ring)
    rings(bm, R); return add(name, bm, material, angle)


def bolt(name, at, r, h, material, side, sides=6, turn=0.3):
    """a hexagon head on the gun's left (side 1) or right (-1)"""
    R = Matrix.Rotation(math.radians(90 * side), 3, "Z")
    return lathe(name, [(0, r), (h, r * .85)] if LO else [(0, r), (h * 0.75, r), (h, r * 0.82)], material, sides, at, R, turn, angle=20)


def Y(side): return Matrix.Rotation(math.radians(90 * side), 3, "Z")


# ---- trigger and guard ----------------------------------------------------------------------------------------------------------------------
P = spline([(9.6, 0, 4.9), (10.35, 0, 3.4), (10.25, 0, 1.4), (9.3, 0, -0.15), (7.7, 0, -0.75), (6.2, 0, -0.1), (5.0, 0, 1.25), (3.6, 0, 1.75), (2.2, 0, 1.95)], 5)
bar("trigger guard", P, lambda t: 0.52, lambda t: 0.15, "gunmetal", 0.6, 2)
F = spline([(6.7, 0, 5.0), (6.35, 0, 4.4), (6.15, 0, 3.2), (6.5, 0, 2.0), (6.85, 0, 1.5)], 4); G = spline([(6.45, 0, 1.42), (5.75, 0, 2.3), (5.45, 0, 3.4), (5.4, 0, 4.4), (5.45, 0, 5.0)], 4)
plate("trigger", [(p.x, p.z) for p in F + G], -0.30, 0.30, "copper", 0.09, 2)

# ---- the grip -------------------------------------------------------------------------------------------------------------------------------
def section(z, grow=0.0, n=28):
    """the handle's outline at a height: leaning back, a little fuller in the palm"""
    t = (z + 6.2) / 11.8; cx = 0.235 * z + 0.05 * math.sin(math.pi * t)
    a = 2.02 + 0.16 * math.cos(math.pi * 2 * t) ** 2 + 0.25 * max(0, 0.22 - t) / 0.22; b = 1.28 + 0.24 * math.sin(math.pi * min(1, t * 1.05)) + 0.16 * max(0, 0.2 - t) / 0.2
    o = []
    for k in range(n):
        g = 2 * math.pi * k / n; c, s = math.cos(g), math.sin(g); e = 2 / 2.5
        gr = grow(k / n, z) if callable(grow) else grow
        o.append(Vector((cx + (a + gr) * math.copysign(abs(c) ** e, c), (b + gr) * math.copysign(abs(s) ** e, s), z)))
    return o
def grip(name, z0, z1, m, grow, material, angle=40, n=28):
    n = few(n, 14) if n == 28 else n
    bm = bmesh.new(); rings(bm, [section(z0 + (z1 - z0) * i / m, grow, n) for i in range(m + 1)]); return add(name, bm, material, angle)
with mark(share=.4): grip("grip core", -5.6, 5.0, 10, -0.06, "bakelite")
W = 1.18                                                                                 # the tape: one turn climbs so much; each lies over the last
def tape(k, z):
    f = ((z + 4.9) / W - k) % 1.0
    return 0.03 + 0.13 * f + (0.03 * math.sin(9 * z + 14 * k) * f)
with mark(share=.75): grip("grip tape", -4.75, 4.55, 32 if LO else 96, tape, "black tape", 50, 14 if LO else 32)
bm = bmesh.new()                                                                          # the copper strip down its back, where the hand charges it
R = []
m = 9 if LO else 24
for i in range(m + 1):
    z = -3.9 + 8.3 * i / m; S = section(z, 0.0, 40); o = []
    for k in (17, 20, 23) if LO else (17, 18, 19, 20, 21, 22, 23): o.append(S[k] + (S[k] - Vector((0.235 * z, 0, z))).normalized() * 0.27)
    for k in (23, 17) if LO else (23, 22, 21, 20, 19, 18, 17): o.append(S[k] + (S[k] - Vector((0.235 * z, 0, z))).normalized() * 0.05)
    R.append(o)
rings(bm, R); add("grip contact", bm, "copper", 40)
for z in (-3.4, 0.2, 3.9):
    lathe("contact rivet %s" % z, [(0, 0.24), (0.08, 0.23), (0.15, 0.14), (0.17, 0)], "brass", 12, (section(z, 0.25, 40)[20].x + 0.02, 0, z), Matrix.Rotation(math.pi, 3, "Y"), angle=70)
for s in (1, -1):
    lathe("grip button %d" % s, [(0, 0.62), (0.12, 0.60), (0.2, 0.46), (0.17, 0)] if LO else [(0, 0.62), (0.12, 0.60), (0.2, 0.46), (0.2, 0.2), (0.15, 0)], "copper", 18 if LO else 20, (1.0, 1.44 * s, 3.55), Y(s))
def cap(k, z): return 0.12 + (0.14 if z > -5.9 else 0.0)
bm = bmesh.new(); n = 14 if LO else 28; rings(bm, [section(z, g, n) for z, g in ((-4.95, .02), (-4.95, .20), (-5.1, .26), (-5.75, .30), (-6.0, .22), (-6.12, .02))]); add("butt cap", bm, "steel", 30)
bm = bmesh.new(); n = 10 if LO else 22; e = 5 if LO else 8; R = [[Vector((-1.55 + (0.62 + 0.115 * math.cos(b)) * math.cos(a), 0.115 * math.sin(b), -6.45 + (0.62 + 0.115 * math.cos(b)) * math.sin(a))) for b in [2 * math.pi * j / e for j in range(e)]] for a in [2 * math.pi * i / n for i in range(n)]]
rings(bm, R, closed=True); add("lanyard ring", bm, "steel", 60)
grip("grip collar", 4.3, 4.95, 2, 0.14, "gunmetal", 30)


# ==== the gun itself =========================================================================================================================
def bent(P, r, n=5):
    """a line with rounded corners, as a pipe bender makes them: straight between, an arc of radius r at each corner"""
    P = [Vector(p) for p in P]; r = r if isinstance(r, (list, tuple)) else [r] * (len(P) - 2); o = [P[0]]; n = few(n, 3)
    for i in range(1, len(P) - 1):
        a, b, c = P[i - 1:i + 2]; u, v = (a - b).normalized(), (c - b).normalized(); th = math.pi - u.angle(v)
        if th < 1e-3: continue
        t = r[i - 1] * math.tan(th / 2); m = b + (u + v).normalized() * (r[i - 1] / math.cos(th / 2)); p0 = b + u * t - m; p1 = b + v * t - m; ax = p0.cross(p1).normalized()
        for k in range(n + 1): o.append(m + Matrix.Rotation(th * k / n, 3, ax) @ p0)
    return o + [P[-1]]


L = {"M": [(0, 0, .06, 1, .5, .3, .95, 1, 1, 0)], "H": [(0, 0, .05, 1), (1, 0, .95, 1), (0, .5, 1, .55)], "z": [(.05, .62, .95, .60, .02, .03, 1, 0)], "1": [(.0, .72, .75, 1, .66, 0)], "4": [(.72, 0, .74, 1, 0, .33, 1, .30)],
     "5": [(.92, 1, .12, .96, .06, .55, .68, .60, .95, .30, .6, 0, 0, .08)], "6": [(.85, 1, .22, .68, .02, .28, .32, 0, .85, .08, .95, .38, .6, .54, .1, .36)], "7": [(0, .96, 1, 1, .36, 0)],
     "8": [(.5, .53, .1, .77, .5, 1, .9, .75, .5, .53, 0, .25, .5, 0, 1, .27, .5, .53)], "2": [(.05, .75, .5, 1, .95, .72, 0, 0, 1, .04)], "3": [(.05, .9, .6, 1, .9, .75, .4, .53, .95, .3, .5, 0, 0, .12)]}
def decal(name, polys, at, R, U, material, h=0.0, along=None):
    """flat pieces (lists of (right, up)) lying on a face at `at`, seen from R x U"""
    at, R, U = Vector(at), Vector(R).normalized(), Vector(U).normalized(); N = R.cross(U); bm = bmesh.new(); st = bm.loops.layers.uv.new("st")
    for p in polys:
        p = [Vector(q) for q in p]
        if sum(p[i - 1].cross(p[i]) for i in range(len(p))) < 0: p = p[::-1]
        f = bm.faces.new([bm.verts.new(at + R * q.x + U * q.y + N * h) for q in p])
        lo, hi = min(q.y for q in p), max(q.y for q in p)
        for l, q in zip(f.loops, p): l[st].uv = ((q.y - lo) / (hi - lo), .5)
    if name == "wave": bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-4)
    me = bpy.data.meshes.new(name); bm.to_mesh(me); bm.free(); me.materials.append(mat(material)); ob = bpy.data.objects.new(name, me); COL.objects.link(ob); own(me); return ob
def strokes(text, x0, z0, w, h, gap, pen):
    """hand-made letters: every stroke one piece of tape, a little crooked"""
    o = []
    for i, c in enumerate(text):
        for s in L.get(c, []):
            q = [Vector((x0 + i * (w + gap) + s[k] * w, z0 + s[k + 1] * h)) for k in range(0, len(s), 2)]
            for a, b in zip(q, q[1:]):
                d = (b - a).normalized() * pen; n = Vector((-d.y, d.x)) * 1.15; o.append([a - d + n, b + d + n * .55, b + d - n * .55, a - d - n])
    return o
def spell(text, x0, z0, h, pen, wide, gaps):
    """a word whose letters have their own widths"""
    o = []
    for i, c in enumerate(text): o += strokes(c, x0, z0, wide[i], h, 0, pen); x0 += wide[i] + (gaps[i] if i < len(gaps) else 0)
    return o
def ribbon(P, pen):
    """one long piece of tape along the points"""
    P = [Vector(p) for p in P]; o = []
    for i in range(len(P)):
        t = (P[min(i + 1, len(P) - 1)] - P[max(i - 1, 0)]).normalized(); o.append((P[i] + Vector((-t.y, t.x)) * pen, P[i] - Vector((-t.y, t.x)) * pen))
    return [[a[0], b[0], b[1], a[1]] for a, b in zip(o, o[1:])]
def bezel(name, at, R, U, w, h, wide, high, material, cut=0.3):
    """a frame round a window w x h: the metal `wide` broad, standing `high` out of the face"""
    at, R, U = Vector(at), Vector(R).normalized(), Vector(U).normalized(); N = R.cross(U); bm = bmesh.new()
    def loop(g, z):
        a, b, c = w / 2 + g, h / 2 + g, cut + g * .45
        return [at + R * x + U * y + N * z for x, y in ((a, b - c), (a - c, b), (c - a, b), (-a, b - c), (-a, c - b), (c - a, -b), (a - c, -b), (a, c - b))]
    rings(bm, [loop(wide, -.05), loop(wide, high * .72), loop(wide * .7, high), loop(wide * .22, high), loop(0, high * .5), loop(0, -.05)], caps=False); add(name, bm, material, 30)
def meter(name, at, R, U, w, h, wide, heights, pitch, scale, moving):
    """a vibrating-reed frequency meter: a row of white reed ends in a dark window; those near the right frequency swing, and their ends blur to bars of light"""
    at, R, U = Vector(at), Vector(R).normalized(), Vector(U).normalized(); N = R.cross(U); n = len(heights); low = -h * .13
    bezel(name + " bezel", at, R, U, w, h, wide, .34, "brass")
    decal(name + " face", [[(-w / 2 - .02, -h / 2 - .02), (w / 2 + .02, -h / 2 - .02), (w / 2 + .02, h / 2 + .02), (-w / 2 - .02, h / 2 + .02)]], at, R, U, "meter face", .06)
    x = lambda i: (i - (n - 1) / 2) * pitch; e = .145 * pitch / .42
    with mark(stack=1): decal(name + " reeds", [[(x(i) - e, low - .1), (x(i) + e, low - .1), (x(i) + e, low + .1), (x(i) - e, low + .1)] for i in range(n) if not heights[i]], at, R, U, "reed white", .10)
    for i in range(n):
        if heights[i]:
            with mark(whole=moving, share=1.6):
                decal(name + " reed glow %d" % i, [[(x(i) - e * 1.1, low - heights[i] / 2), (x(i) + e * 1.1, low - heights[i] / 2), (x(i) + e * 1.1, low + heights[i] / 2), (x(i) - e * 1.1, low + heights[i] / 2)]], at, R, U, "reed", .16)
    o = []; t = []
    with mark(stack=3): decal(name + " mark", [[(x(n // 2) - .16, h / 2 - .60), (x(n // 2) + .16, h / 2 - .60), (x(n // 2) + .02, h / 2 - .78), (x(n // 2) - .02, h / 2 - .78)]], at, R, U, "red paint", .13)          # the right frequency
    for i, s in scale:
        dw = .17 * pitch / .42; o += strokes(s, x(i) - (dw * len(s) + .09 * (len(s) - 1)) / 2, h / 2 - .48, dw, .38, .09, .032)
    for i in range(n): t.append([(x(i) - .022, h / 2 - .74), (x(i) + .022, h / 2 - .74), (x(i) + .022, h / 2 - .62), (x(i) - .022, h / 2 - .62)])
    with mark(stack=1): decal(name + " scale", o + spell("Hz", w / 2 - .78, -h / 2 + .13, .36, .032, (.24, .2), (.08,)) + (t if not LO else []), at, R, U, "scale white", .10)
def weld(name, a, b, r=0.13, n=11):
    a, b = Vector(a), Vector(b); P = [a.lerp(b, i / (n * 3)) for i in range(n * 3 + 1)] if not LO else [a.lerp(b, i / n) for i in range(n + 1)]
    tube(name, P, r, "weld", 7, radius=lambda t: 0.72 + 0.34 * abs(math.sin(t * n * math.pi)))
def ferrule(name, a, b, r, m="brass"):
    a, b = Vector(a), Vector(b); d = (b - a); q = Vector((1, 0, 0)).rotation_difference(d.normalized()).to_matrix(); l = d.length
    lathe(name, [(0, r * 0.95), (0.08, r), (l * 0.6, r), (l * 0.68, r * 0.86), (l, r * 0.86)], m, 14, a, q)
def rivet(name, at, side, r=.19, m="brass"):
    lathe(name, [(0, r), (r * .55, r * .72), (r * .8, 0)] if LO else [(0, r), (r * .4, r * .94), (r * .75, r * .5), (r * .8, 0)], m, 10, at, Y(side), angle=70)
UP = Matrix.Rotation(math.radians(-90), 3, "Y")                                  # a lathe standing up: its x is up
LEAN = 0.235                                                                     # everything that stands leans as the handle does
TILT = Vector((1, 0, 0)).rotation_difference(Vector((LEAN, 0, 1)).normalized()).to_matrix(); K = math.sqrt(1 + LEAN * LEAN)

# ---- the body: the rear housing ------------------------------------------------------------------------------------------------------------
body = [(11.15, 4.6), (12.55, 10.7), (12.2, 11.2), (-5.9, 11.2), (-7.0, 10.6), (-7.35, 9.6), (-7.35, 7.0), (-6.5, 6.05), (-4.3, 5.75), (-2.7, 5.1), (-2.0, 4.6)]
with mark(share=.62): plate("body", body, -1.5, 1.5, "gunmetal", 0.22, 3)
side = [(4.55, 5.25), (5.55, 9.9), (4.9, 10.75), (-5.6, 10.75), (-6.5, 10.2), (-6.85, 9.4), (-6.85, 7.3), (-6.1, 6.5), (-3.9, 6.15), (-2.2, 5.25)]
for s in (1, -1):
    plate("side plate %s" % ("left" if s > 0 else "right"), side, 1.42 * s, 1.75 * s, "yellow paint", 0.07, 2)
    for i, (x, z) in enumerate(((4.1, 5.75), (4.75, 10.2), (-5.35, 10.2), (-5.95, 7.0))): bolt("side bolt %d %d" % (s, i), (x, 1.73 * s, z), .27, .2, "steel", s, turn=.4 + i)
# the transformer: a steel frame bolted through the body, its winding bulging out on both sides
for s in (1, -1):
    plate("core %d" % s, [(5.35, 5.0), (10.75, 5.0), (11.95, 10.3), (11.3, 10.9), (6.75, 10.9)], 1.35 * s, 1.98 * s, "steel", 0.1, 2)
    for i, (x, z) in enumerate(((5.95, 5.5), (10.3, 5.5), (7.15, 10.35), (11.05, 10.35))): bolt("core bolt %d %d" % (s, i), (x, 1.95 * s, z), .27, .22, "brass", s, turn=.2 + i)
bm = bmesh.new(); R = []; n = 9 if LO else 9
for i in range(n * 2 + 1):
    z = 6.1 + 3.75 * i / (n * 2); g = .16 if i % 2 else 0.0; g -= .35 if i in (0, n * 2) else 0; cx = 8.55 + LEAN * (z - 8); R.append([Vector((cx + x * (1.62 + g) / 1.62, y * (2.42 + g) / 2.42, z)) for x, y in
        ((1.62, 1.6), (1.25, 2.2), (.7, 2.42), (-.7, 2.42), (-1.25, 2.2), (-1.62, 1.6), (-1.62, -1.6), (-1.25, -2.2), (-.7, -2.42), (.7, -2.42), (1.25, -2.2), (1.62, -1.6))])
rings(bm, R); add("winding", bm, "winding", 50)
for s in (() if LO else (1, -1)): weld("weld body %d" % s, (-3.0, 1.28 * s, 5.35), (-6.3, 1.28 * s, 6.12), n=9)

# right: its name, in black tape, and what it is about: a wave that gets faster and faster
RT, LT, ZZ = (1, 0, 0), (-1, 0, 0), (0, 0, 1)
with mark(share=.5): decal("name", spell("M16Hz", -5.1, 7.65, 2.2, .15, (1.75, .72, 1.45, 1.5, 1.25), (.52, .62, .62, .52)), (0, -1.75, 0), RT, ZZ, "black mark", .03)
P = []; m = 42 if LO else 110
for i in range(m + 1):
    t = i / m; P.append((-3.7 + 7.1 * t, 6.45 + .52 * math.sin(2 * math.pi * (1.1 * t + 3.4 * t * t))))
decal("wave", ribbon(P, .085), (0, -1.75, 0), RT, ZZ, "black mark", .03)
# left: the first meter in the plate, the name under it
meter("side meter", (-1.0, 1.72, 8.85), LT, ZZ, 6.3, 2.1, .32, (0, 0, 0, .38, .74, 1.10, .74, .38, 0, 0, 0), .50, ((1, "14"), (3, "15"), (5, "16"), (7, "17"), (9, "18")), 0)
with mark(share=.5): decal("name left", spell("M16Hz", -1.75, 5.95, 1.15, .085, (.88, .36, .73, .75, .62), (.27, .32, .31, .26)), (0, 1.75, 0), LT, ZZ, "black mark", .03)

# ---- the big reed meter on top, its face turned to the one who shoots -----------------------------------------------------------------------
a, b = Vector((-7.0, 0, 11.45)), Vector((-5.45, 0, 14.05)); U = (b - a).normalized(); C = (a + b) / 2
plate("meter case", [(-6.6, 10.95), (a.x, a.z), (b.x, b.z), (-4.9, 14.25), (-3.3, 14.25), (-1.9, 12.9), (-1.7, 10.95)], -3.25, 3.25, "bakelite", 0.16, 3)
with mark(share=1.7): meter("rear meter", C + Vector((-.02, 0, .01)), (0, -1, 0), U, 5.5, 2.15, .3, (0, 0, 0, .40, .78, 1.16, .78, .40, 0, 0, 0), .44, ((1, "14"), (3, "15"), (5, "16"), (7, "17"), (9, "18")), 1)
for s in (1, -1):
    for i in range(3):
        with mark(stack=2): decal("case slot %d %d" % (s, i), [[(-4.75 + .0 * i, 11.95 + i * .5), (-2.95 - .32 * max(0, i - 0), 11.95 + i * .5), (-3.05 - .32 * i, 12.17 + i * .5), (-4.65, 12.17 + i * .5)] if s < 0 else [(4.75, 11.95 + i * .5), (4.65, 12.17 + i * .5), (3.05 + .32 * i, 12.17 + i * .5), (2.95 + .32 * i, 11.95 + i * .5)]], (0, 3.25 * s, 0), LT if s > 0 else RT, ZZ, "black mark", .02)
    for i, (x, z) in enumerate(((-5.7, 11.75), (-2.45, 11.6))): bolt("case bolt %d %d" % (s, i), (x, 3.22 * s, z), .24, .16, "brass", s, turn=.7 * i)
    plate("sight jaw %d" % s, [(-4.75, 14.1), (-3.6, 14.1), (-3.6, 14.95), (-4.0, 15.2), (-4.75, 15.0)], .32 * s, .58 * s, "copper", .05, 1)
    plate("case foot %d" % s, [(-6.1, 10.9), (-2.2, 10.9), (-2.2, 11.5), (-6.1, 11.5)], 1.3 * s, 2.3 * s, "steel", .08, 1)

# ---- the plunger: a solenoid's armature with a mushroom button; it jumps back with every shot ------------------------------------------------
lathe("plunger bush", [(-7.9, .55), (-7.9, .98), (-7.75, 1.05), (-7.2, 1.05)], "brass", 18, (0, 0, 10.05))
with mark(whole=1):
    lathe("plunger", [(-10.0, 0), (-9.98, .30), (-9.85, .55), (-9.6, .74), (-9.35, .76), (-9.2, .66), (-9.15, .36), (-9.0, .34), (-3.4, .34), (-3.4, 0)], "plunger", 20, (0, 0, 10.05), angle=45)

# ---- three great glass valves, one for each shot ----------------------------------------------------------------------------------------------
JX = (12.75, 17.05, 21.35); foot = lambda j, z: (JX[j] + LEAN * z, 0, z)
for j in range(3):
    at = foot(j, 0.0); q = lambda *p: [(z * K, r) for z, r in p]
    lathe("valve glass %d" % j, q(*(((-.5, 1.60), (.4, 1.85), (8.7, 1.85), (9.4, 1.70), (9.8, 1.35)) if LO else ((-.5, 1.60), (.1, 1.80), (.6, 1.85), (8.6, 1.85), (9.3, 1.74), (9.8, 1.35)))), "valve glass", 26, at, TILT, angle=60)
    lathe("valve socket %d" % j, q(*(((-2.15, 0), (-2.15, .58), (-1.72, .58), (-1.72, 1.55), (-.35, 1.98), (.15, 1.98), (.15, 1.7)) if LO else ((-2.15, 0), (-2.1, .55), (-1.75, .62), (-1.7, 1.5), (-1.5, 1.72), (-.35, 1.98), (.15, 1.98), (.15, 1.7)))), "brass", 26, at, TILT, angle=32)
    lathe("valve neck %d" % j, q(*(((9.45, 1.5), (9.5, 1.85), (9.95, 1.85), (10.15, 1.42), (10.75, 1.4), (10.9, 1.83), (11.2, 1.8), (11.5, .95)) if LO else ((9.45, 1.5), (9.5, 1.78), (9.75, 1.85), (10.0, 1.78), (10.15, 1.45), (10.75, 1.4), (10.85, 1.75), (11.05, 1.85), (11.25, 1.72), (11.4, 1.1), (11.6, .95)))), "porcelain", 26, at, TILT, angle=50)
    lathe("valve cap %d" % j, q((11.45, .85), (11.5, 1.0), (12.1, 1.0), (12.2, .85), (12.2, 0)), "brass", 16, at, TILT, angle=32)
for s in (1, -1):                                                                  # the two rails that carry them, and the thin ones above
    plate("rail %d" % s, [(10.6, 4.55), (25.6, 4.55), (25.8, 5.45), (10.8, 5.45)], 1.86 * s, 2.32 * s, "gunmetal", .11, 1)
    plate("rail high %d" % s, [(11.9, 9.95), (26.8, 9.95), (27.0, 10.75), (12.1, 10.75)], 1.86 * s, 2.22 * s, "gunmetal", .11, 1)
    for i, x in enumerate((16.05, 20.35, 24.6)):
        if i < 2: lathe("guard rod %d %d" % (s, i), [(5.2 * K, .17), (10.2 * K, .17)], "steel", 8, (JX[i] + 2.15, 2.06 * s, 0), TILT)
        s < 0 and rivet("rail rivet %d %d" % (s, i), (x, 2.3 * s, 5.0), s, .22)
for j in range(3):                                                                 # 1, 2, 3 on little brass tags
    for s in (-1,):
        x = JX[j] + LEAN * 5
        plate("tag %d %d" % (j, s), [(x - .62, 4.5), (x + .42, 4.5), (x + .66, 5.52), (x - .38, 5.52)], 2.24 * s, 2.40 * s, "porcelain", .05, 1)
        with mark(stack=2): decal("tag number %d %d" % (j, s), strokes(str(j + 1), x - .19, 4.66, .42, .70, 0, .065), (0, 2.40 * s, 0), RT if s < 0 else LT, ZZ, "black mark", .02)
z = 12.42                                                                          # the copper bus over the three caps
P = bent([(10.6, 0, 11.35), (11.6, 0, 11.35), (12.9, 0, z), (26.0, 0, z), (27.0, 0, 11.4), (27.9, 0, 11.4)], [.5, .6, .6, .5], 4) if not LO else [Vector((x, 0, q)) for x, q in ((10.6, 11.35), (11.75, 11.35), (12.6, z - .1), (13.1, z), (25.8, z), (26.2, z - .1), (26.95, 11.4), (27.9, 11.4))]
bar("bus", P, lambda t: .62, lambda t: .13, "copper", .5, 1)
for j in range(3): lathe("bus nut %d" % j, [(z + .05, .5), (z + .4, .5), (z + .5, .4), (z + .5, 0)], "steel", 6, (JX[j] + LEAN * 12.2, 0, 0), UP, .3 + j, angle=20)
lathe("bus nut back", [(11.4, .42), (11.75, .42), (11.85, .34), (11.85, 0)], "steel", 6, (10.95, 0, 0), UP, .1, angle=20)

# ---- the front block, the rail under the barrel ------------------------------------------------------------------------------------------------
plate("front block", [(24.5, 3.75), (27.6, 3.75), (28.5, 4.7), (28.5, 10.9), (27.8, 11.5), (26.3, 11.5)], -1.86, 1.86, "gunmetal", .2, 3)
for s in (1, -1):
    plate("front cover %d" % s, [(25.55, 5.75), (27.3, 5.75), (28.0, 6.5), (28.0, 9.0), (27.4, 9.7), (26.45, 9.7)], 1.8 * s, 2.02 * s, "steel", .06, 1)
    for i, (x, z) in enumerate(((26.0, 6.15), (27.45, 6.55), (26.75, 9.25))): rivet("front rivet %d %d" % (s, i), (x, 2.0 * s, z), s)
    for i in range(3): plate("front slot %d %d" % (s, i), [(26.15 + i * .1, 6.85 + i * .72), (27.5, 7.1 + i * .72), (27.5, 7.45 + i * .72), (26.23 + i * .1, 7.2 + i * .72)], 1.9 * s, 2.05 * s, "black mark", 0, 1)
with mark(share=.8): plate("fore rail", [(24.4, 3.4), (35.2, 3.4), (36.2, 4.0), (36.2, 4.9), (24.6, 4.9)], -1.15, 1.15, "gunmetal", .16, 2)
for s in (1, -1): weld("weld fore %d" % s, (28.6, 1.05 * s, 4.98), (30.6, 1.05 * s, 4.98), n=5 if LO else 7)
weld("weld fore end", (28.55, -.95, 5.0), (28.55, .95, 5.0), n=7)
plate("front sight", [(26.45, 11.4), (28.15, 11.4), (27.95, 14.3), (27.6, 14.3)], -.16, .16, "steel", .05, 1)
lathe("sight bead", [(-.3, 0), (-.24, .2), (0, .3), (.24, .2), (.3, 0)], "brass", 12, (27.77, 0, 14.6), angle=80)

# ---- the barrel: a rod through a stack of rings on white stand-offs; the rings come faster and faster, as its wave does --------------------------
lathe("barrel flange", [(28.4, 2.3), (28.95, 2.3), (29.1, 2.12), (29.1, .6)], "steel", 30)
RINGS = ((31.0, 2.95, .62, "copper"), (34.9, 2.80, .56, "steel"), (38.2, 2.62, .52, "copper"), (40.9, 2.44, .47, "steel"), (43.1, 2.26, .43, "copper"))
last = 29.1
for i, (x, r, h, m) in enumerate(RINGS):
    ri = 1.12
    if m == "copper" and LO: prof = [(-h, ri), (-h, r - .16)] + [q for k in range(3) for q in ((-h + 2 * h * (k + .5) / 3, r + .03), (-h + 2 * h * (k + 1) / 3, r - .16))] + [(h, ri)]
    elif m == "copper": prof = [(-h, ri), (-h, r - .22)] + [q for k in range(3) for q in ((-h + (2 * h) * (k + .18) / 3, r), (-h + (2 * h) * (k + .82) / 3, r), (-h + (2 * h) * (k + 1) / 3, r - .22))] + [(h, ri)]
    else: prof = [(-h, ri), (-h, r - .28), (-h + .22, r), (h - .22, r), (h, r - .28), (h, ri)]
    lathe("ring %d" % i, prof, m, 36 if LO else 44, (x, 0, AX), hole=True, angle=38)
    for k in range(3):                                                             # three stand-offs to the ring before
        a = math.radians(90 + 120 * k + (60 if i % 2 else 0)); q = (0, 1.62 * math.cos(a), AX + 1.62 * math.sin(a)); u, v = last - .05, x - h + .05; w = v - u; c = .40 if i < 3 else .36
        pr = [(u, c), (u + w * .22, c), (u + w * .32, c * 1.5), (u + w * .42, c), (u + w * .58, c), (u + w * .68, c * 1.5), (u + w * .78, c), (v, c)] if w > 1.4 and not LO else [(u, c), (u + w * .3, c * 1.5), (u + w * .44, c), (u + w * .7, c * 1.5), (u + w * .84, c), (v, c)] if w > 1.4 else [(u, c), (u + w * .35, c), (u + w * .5, c * 1.45), (u + w * .65, c), (v, c)]
        lathe("stand-off %d %d" % (i, k), pr, "porcelain", 10, q, angle=60)
    last = x + h
lathe("arc rod", [(28.9, .52), (44.6, .52)], "arc rod", 14)
lathe("ring post", [(4.8, .75), (4.95, .75), (5.1, .5), (5.35, .5), (5.5, .78), (5.65, .5), (6.35, .5)], "porcelain", 14, (34.9, 0, 0), UP, angle=55)

# ---- the mouth: a tuning fork laid flat -----------------------------------------------------------------------------------------------------------
lathe("fork hub", [(43.6, 1.0), (43.9, 1.55), (44.7, 1.55), (44.95, 1.35), (45.3, 1.35), (45.5, 1.15), (45.5, 0)], "steel", 24, angle=32)
P = bent([(53.6, 1.72, AX), (45.75, 1.72, AX), (45.75, -1.72, AX), (53.6, -1.72, AX)], 1.70, 7)
S = []                                                                             # (more rings on the straight parts: the heat colours want none, the taper does)
for p, q in zip(P, P[1:]):
    S.append(p)
    if (q - p).length > 3: S += [p.lerp(q, .5)]
S = [S[0], S[0].lerp(S[1], .09)] + S[1:]; S += [S[-1].lerp(P[-1], .91), P[-1]]; tip = lambda t: .62 if t < 1e-6 or t > 1 - 1e-6 else 1
with mark(share=.85): bar("fork", S, lambda t: .50 * tip(t), lambda t: (.92 - .22 * abs(2 * t - 1) ** 2) * tip(t), "bright steel", .45, 2)
for s in (1, -1):                                                                  # the sliding weights that tune it
    bm = bmesh.new(); x = 50.4; rings(bm, [[Vector((x + dx, 1.72 * s + y, AX + z)) for y, z in ((.72 * g, .8 * g), (.5 * g, 1.05 * g), (-.5 * g, 1.05 * g), (-.72 * g, .8 * g), (-.72 * g, -.8 * g), (-.5 * g, -1.05 * g), (.5 * g, -1.05 * g), (.72 * g, -.8 * g))] for dx, g in ((-.62, .9), (-.5, 1), (.5, 1), (.62, .9))])
    add("fork weight %d" % s, bm, "brass", 30)
    lathe("weight screw %d" % s, [(.6, .2), (.95, .2), (1.0, .42), (1.35, .42), (1.42, .3), (1.42, 0)], "steel", 10, (x, 1.72 * s, AX), Y(s), angle=35)
for s in (1, -1):
    P = spline([(44.9, 0, AX + 1.0 * s), (45.7, 0, AX + 1.75 * s), (47.0, 0, AX + 2.45 * s), (48.6, 0, AX + 2.65 * s), (50.0, 0, AX + 2.35 * s)], 5)
    tube("horn %d" % s, P, .46, "bright steel", 13, radius=lambda t: 1 - .68 * t ** 1.4)
    lathe("electrode %d" % s, [(-.12, .2), (.1, .36), (.36, .42), (.62, .32), (.78, 0)], "copper", 14, (52.75, 1.32 * s, AX), Y(-s), angle=80)      # where the arc jumps
    lathe("horn band %d" % s, [(-.32, .5), (-.3, .62), (.3, .62), (.32, .5)], "copper", 12, (45.75, 0, AX + 1.8 * s), Matrix.Rotation(math.radians(-38 * s), 3, "Y"), angle=30)
lathe("arc cup", [(45.4, .95), (46.0, .95), (46.2, .8), (46.35, .55), (46.35, .3)], "porcelain", 16, angle=45)
lathe("arc tip", [(46.2, .34), (47.9, .30), (48.5, .16), (48.7, 0)], "spark", 12)

# ---- the stock: bent conduit, a bicycle saddle for the shoulder, rubber where the cheek lies -----------------------------------------------------
P = bent([(-7.2, 0, 7.75), (-22.6, 0, 8.15), (-22.6, 0, 1.6), (-11.2, 0, 6.35)], [2.3, 1.9], 7)
with mark(share=.75): tube("stock pipe", P, .82, "conduit", 20)
END, DIR_ = P[-1], (P[-1] - P[-2]).normalized()
lathe("stock nut", [(-8.35, .85), (-8.35, 1.3), (-8.2, 1.42), (-7.85, 1.42), (-7.75, 1.3), (-7.75, 1.62), (-7.3, 1.62)], "steel", 6, (0, 0, 7.78), phase=.52, angle=20)
weld("weld stock", (-13.4, 0, 6.52), (-11.2, 0, 7.12), .16, 8)
def wrap(P, r, m, seg, fold=1.15):
    """tape wound round a pipe: each turn lies over the last"""
    R = []; seg = few(seg, 9); l = 0
    for i, (p, (t, u, v)) in enumerate(zip(P, frames(P))):
        l += (P[i] - P[i - 1]).length if i else 0
        R.append([p + (u * math.cos(2 * math.pi * k / seg) + v * math.sin(2 * math.pi * k / seg)) * (r + .16 * ((l / fold - k / seg) % 1.0)) for k in range(seg)])
    bm = bmesh.new(); rings(bm, R); return bm
A, B = Vector((-19.6, 0, 8.072)), Vector((-12.2, 0, 7.88)); n = 18 if LO else 90
bm = wrap([A.lerp(B, i / n) for i in range(n + 1)], .98, 0, 20); add("cheek tape", bm, "red rubber", 50)
for i, t in enumerate((.02, .98)):
    p = A.lerp(B, t); lathe("cheek clamp %d" % i, [(-.24, 1.0), (-.24, 1.22), (.24, 1.22), (.24, 1.0)], "steel", 20, p, angle=30)
# the saddle: broad above, its nose down
R = []; prof = ((-.2, .55, .45, -24.95), (.05, 1.0, .85, -25.0), (.7, 1.28, 1.05, -25.1), (2.0, 1.38, 1.1, -25.2), (3.6, 1.5, 1.1, -25.28), (5.0, 1.78, 1.1, -25.3), (6.2, 2.4, 1.12, -25.3), (7.2, 3.15, 1.18, -25.35), (8.3, 3.75, 1.25, -25.5), (9.6, 3.95, 1.25, -25.7), (10.7, 3.7, 1.12, -25.9), (11.4, 2.9, .85, -26.0), (11.7, 1.6, .45, -26.0))
for z, w, h, x in prof:
    o = []; n = 16 if LO else 36
    for k in range(n):
        g = 2 * math.pi * k / n; c, q = math.cos(g), math.sin(g); y = w * math.copysign(abs(q) ** .8, q); t = min(1, max(0, (z - 1.5) / 5)) * min(1, max(0, (11.6 - z) / 1.5))
        X = x + h * math.copysign(abs(c) ** .8, c) + .085 * y * y                        # its skirts hang towards the gun
        if c < 0: X += .38 * t * math.exp(-(y / .55) ** 2)                                   # the channel down its middle
        o.append(Vector((X, y, z)))
    R.append(o)
bm = bmesh.new(); rings(bm, R)
with mark(share=.75): add("saddle", bm, "leather", 55)
def on_saddle(y, z):
    i = next(i for i in range(1, len(prof)) if prof[i][0] >= z); a, b = prof[i - 1], prof[i]; f = (z - a[0]) / (b[0] - a[0]); w, h, x = (a[k] + (b[k] - a[k]) * f for k in (1, 2, 3)); q = (abs(y) / w) ** 1.25
    return x - h * math.sqrt(max(0, 1 - q * q)) ** .8 + .085 * y * y
for i, (y, z) in enumerate(((-2.75, 9.9), (-1.55, 10.55), (1.55, 10.55), (2.75, 9.9), (0, .9))):              # the leather is held by copper rivets, as good old saddles are
    lathe("saddle rivet %d" % i, [(0, .40), (.10, .38), (.2, .24), (.23, 0)], "copper", 12, (on_saddle(y, z) + .06, y, z), Matrix.Rotation(math.pi, 3, "Y") @ Matrix.Rotation(.12 * y, 3, "Z"), angle=70)
bar("spring bridge", [Vector((-22.75, y, 8.35)) for y in (-2.75, 2.75)], lambda t: .34, lambda t: .5, "steel", .3, 1)
for s in (1, -1):                                                                  # its two old springs
    turns = 3.0 if LO else 3.5; n = int(turns * (7 if LO else 20)); x0, x1 = -24.75, -23.0
    P = [Vector((x0 + (x1 - x0) * i / n, 2.0 * s + .72 * math.cos(2 * math.pi * turns * i / n), 8.35 + .72 * math.sin(2 * math.pi * turns * i / n))) for i in range(n + 1)]; tube("saddle spring %d" % s, P, .16, "bright spring", 7)
    lathe("spring cup %d" % s, [(-24.75, .95), (-24.45, .95), (-24.45, .5)], "steel", 14, (.25, 2.0 * s, 8.35), angle=30)
plate("saddle nose clip", [(-24.6, 1.6), (-22.9, 1.9), (-22.9, 3.3), (-24.6, 3.5)], -.55, .55, "steel", .1, 1)
bolt("nose bolt", (-23.6, -.53, 2.55), .3, .22, "brass", -1); bolt("nose bolt 2", (-23.6, .53, 2.55), .3, .22, "brass", 1)

# ---- wires -------------------------------------------------------------------------------------------------------------------------------------------
P = spline([END - DIR_ * .3, END + DIR_ * .7, (-9.2, 0, 6.3), (-8.0, 0, 6.05), (-6.6, 0, 6.42)], 5)            # out of the pipe's sawn end into the body
tube("stock cable", P, .40, "cloth cable", 11); ferrule("stock cable end", P[0], P[0] + DIR_ * 1.05, .62); ferrule("stock cable gland", (-6.2, 0, 6.55), (-7.75, 0, 6.12), .64)
P = spline([(35.7, 0, 4.2), (37.0, 0, 3.75), (39.2, 0, 3.8), (41.6, 0, 5.0), (43.3, 0, 6.5), (44.15, 0, 7.8)], 6)
tube("cable", P, .38, "cloth cable", 12); ferrule("cable end back", (35.6, 0, 4.25), (36.85, 0, 3.8), .52); ferrule("cable end front", (44.3, 0, 8.05), (43.3, 0, 6.55), .52)
k = int(.5 * (len(P) - 1)); ferrule("cable tape", P[k], P[k] + (P[k + 1] - P[k]).normalized() * .9, .46, "black tape")
for m, dz, dx in (("red wire", .21, 0), ("black wire", -.21, .55)):                                                    # from the side meter along the body and the rail to the front block
    P = spline([(2.1, 1.8, 8.3 + dz * 1.4), (3.0 + dx * .4, 2.02, 7.6 + dz * 1.4), (3.6 + dx * .6, 2.06, 6.3 + dz), (5.0 + dx * .4, 2.1, 5.3 + dz), (7.0, 2.14, 4.98 + dz), (10.5, 2.3, 5.0 + dz)], 5) + [Vector((22.6, 2.45, 5.0 + dz))] + spline([(23.6, 2.45, 5.0 + dz), (25.0, 2.3, 5.25 + dz), (26.0, 2.05, 6.2 + dz * 1.4), (26.3, 1.8, 7.0 + dz * 2)], 4)
    tube(m, P, .14, m, 7)
for i, x in enumerate((12.0, 15.9, 20.2)): plate("wire clip %d" % i, [(x, 4.5), (x + .5, 4.5), (x + .55, 5.5), (x + .05, 5.5)], 2.2, 2.68, "steel", .06, 1)
# old house wiring over the top: two porcelain knobs and a red wire from the meter to the bus
for i, x in enumerate((1.6, 7.2)): lathe("knob %d" % i, [(11.1, .8), (11.2, .92), (11.5, .92), (11.65, .62), (11.85, .62), (12.0, .88), (12.25, .84), (12.4, .5), (12.4, 0)], "porcelain", 18, (x, 0, 0), UP, angle=50)
P = spline([(-1.9, .0, 11.9), (-.4, .55, 11.7), (1.6, .72, 11.75), (3.4, .1, 11.75), (5.4, -.6, 11.75), (7.2, -.72, 11.75), (9.0, -.35, 11.7), (10.4, -.05, 11.62)], 5); tube("top wire", P, .15, "red wire", 7)

# ---- rings for the strap -----------------------------------------------------------------------------------------------------------------------------
def eye(name, at, r, t, m="steel", n=20):
    n = few(n, 10); e = 5 if LO else 7; bm = bmesh.new(); at = Vector(at)
    rings(bm, [[at + Vector(((r + t * math.cos(b)) * math.cos(a), t * math.sin(b), (r + t * math.cos(b)) * math.sin(a))) for b in [2 * math.pi * j / e for j in range(e)]] for a in [2 * math.pi * i / n for i in range(n)]], closed=True); add(name, bm, m, 60)
eye("strap ring back", (-20.2, 0, .95), .8, .15); eye("strap ring front", (35.2, 0, 2.75), .8, .15)

# ---- the second handle: the same outline, an old bicycle grip pulled over it -----------------------------------------------------------------------
FX, FZ = 29.0, -1.5; SH = Vector((FX, 0, FZ))
def grip2(name, prof, material, angle=40, n=28):
    n = few(n, 14); bm = bmesh.new(); rings(bm, [[p + SH for p in section(z, g, n)] for z, g in prof]); return add(name, bm, material, angle)
with mark(share=.5): grip2("fore handle core", [(4.0, -.06), (5.1, -.06)], "bakelite")
prof = [(-5.0, .02)]; n = 8 if LO else 11
for i in range(n):
    z = -4.85 + 8.9 * i / n; d = 8.9 / n; prof += [(z, .02), (z + d * .18, .17), (z + d * .72, .17), (z + d * .9, .02)] if not LO else [(z, .02), (z + d * .25, .17), (z + d * .75, .17)]
with mark(share=.72): grip2("fore handle rubber", prof + [(4.05, .02), (4.1, .3), (4.4, .34), (4.55, .1)], "red rubber", 35)
with mark(share=.7): grip2("fore handle cap", [(-4.95, .02), (-4.95, .20), (-5.1, .26), (-5.65, .28), (-5.9, .18), (-6.0, .02)], "steel", 30)

tri = sum(sum(len(p.vertices) - 2 for p in o.data.polygons) for o in COL.objects)
print("PARTS", len(COL.objects), "TRIANGLES", tri)
bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(OUT), check_existing=False)
