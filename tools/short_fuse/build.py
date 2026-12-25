# "Short Fuse": a lightning revolver, modelled from zero by this script. Nothing is loaded: no other model, picture, font or game file.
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
COL = bpy.data.collections.new("Short Fuse - parts"); SC.collection.children.link(COL)
AX = 9.0                                    # the barrel's and the cylinder's height
MAT = {}


def mat(name):
    if name not in MAT:
        MAT[name] = bpy.data.materials.new(name)
    return MAT[name]


def own(me):
    a = me.attributes.new("part", "FLOAT", "FACE"); x = (len(COL.objects) * 0.6180339) % 1.0
    a.data.foreach_set("value", [x] * len(me.polygons))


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
        bm.edges.get((a[0], b[0])).seam = True; far += step; since += step
    if closed:
        for k in range(n): bm.edges.get((V[0][k], V[0][(k + 1) % n])).seam = True
    elif caps:
        for v in (V[0][::-1], V[-1]):
            bm.faces.new(v)
            for k in range(n): bm.edges.get((v[k], v[(k + 1) % n])).seam = True
    bm.faces.layers.int.new("ring")
    for f in bm.faces: f[bm.faces.layers.int["ring"]] = 1


def lathe(name, prof, material, seg=32, at=(0, 0, AX), turn=None, phase=0.0, angle=35, wave=None):
    """profile [(x, r)] turned about x, moved to `at`; r = 0 closes an end"""
    bm = bmesh.new(); R = []; seg = few(seg, 6)
    for x, r in prof:
        R.append([Vector((x, (r * (wave(k / seg, x) if wave else 1)) * math.cos(phase + 2 * math.pi * k / seg),
                          (r * (wave(k / seg, x) if wave else 1)) * math.sin(phase + 2 * math.pi * k / seg))) for k in range(seg)])
    rings(bm, R)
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
    rings(bm, R); return add(name, bm, material, angle)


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
    return lathe(name, [(0, r), (h * 0.75, r), (h, r * 0.82)], material, sides, at, R, turn, angle=20)


def Y(side): return Matrix.Rotation(math.radians(90 * side), 3, "Z")


# ---- the frame: pieces of steel welded together ----------------------------------------------------------------------------------------
back = [(1.85, 5.35), (1.85, 12.0), (-1.3, 12.0), (-2.5, 11.6), (-3.2, 10.7), (-3.45, 9.4), (-3.55, 8.3), (-4.1, 7.6), (-4.9, 7.15), (-4.95, 6.8), (-4.2, 6.55), (-2.9, 6.35), (-1.9, 5.35)]
plate("frame back", back, -1.3, 1.3, "gunmetal", 0.2, 3)
plate("frame top strap", [(-1.6, 11.8), (10.3, 11.8), (10.3, 12.3), (9.6, 12.65), (-0.9, 12.65), (-1.6, 12.35)], -0.78, 0.78, "gunmetal", 0.13)
plate("frame lower bar", [(1.0, 5.35), (10.2, 5.35), (10.2, 6.15), (1.0, 6.15)], -0.82, 0.82, "gunmetal", 0.13)
plate("frame front", [(8.05, 5.35), (9.9, 5.35), (10.75, 6.4), (10.75, 11.6), (10.0, 12.45), (8.05, 12.45)], -1.35, 1.35, "gunmetal", 0.2, 3)
for s in (1, -1):
    plate("front cover %d" % s, [(8.45, 6.2), (9.6, 6.2), (10.3, 6.95), (10.3, 11.3), (9.75, 11.95), (8.45, 11.95)], 1.3 * s, 1.5 * s, "steel", 0.06, 1)
    for i in range(4):
        z = 7.9 + i * 0.75
        plate("front slot %d %d" % (s, i), [(8.85, z), (9.9, z + 0.28), (9.9, z + 0.62), (8.85, z + 0.34)], 1.42 * s, 1.53 * s, "black mark", 0, 1)
    for i, (x, z) in enumerate(((8.8, 6.6), (9.85, 7.25), (8.8, 11.55), (9.8, 11.2))):
        lathe("front rivet %d %d" % (s, i), [(0, 0.19), (0.07, 0.18), (0.13, 0.1), (0.15, 0)], "brass", 10, (x, 1.49 * s, z), Y(s), angle=70)
for i in range(5):
    z = 7.95 + i * 0.62; x = -3.45 if i < 3 else (-3.3 if i == 3 else -2.95)
    plate("back rib %d" % i, [(x - 0.22, z), (x + 0.5, z), (x + 0.5, z + 0.3), (x - 0.22, z + 0.3)], -1.05, 1.05, "gunmetal", 0.08, 1)
lathe("recoil shield", [(1.0, 1.4), (1.25, 2.45), (1.75, 2.62), (2.05, 2.62), (2.05, 0.4)], "gunmetal", 36)
for i in range(7):                                                                                   # vents of the top strap
    plate("strap rib %d" % i, [(2.6 + i * 0.8, 12.55), (2.95 + i * 0.8, 12.55), (2.95 + i * 0.8, 12.85), (2.6 + i * 0.8, 12.85)], -0.6, 0.6, "gunmetal", 0.07, 1)
plate("front sight", [(8.7, 12.5), (10.1, 12.5), (9.95, 13.35), (9.55, 13.4)], -0.14, 0.14, "brass", 0.05, 1)

# the welds: a row of beads
def weld(name, a, b, r=0.13, n=11):
    a, b = Vector(a), Vector(b); P = [a.lerp(b, i / (n * 3)) for i in range(n * 3 + 1)] if not LO else [a.lerp(b, i / n) for i in range(n + 1)]
    tube(name, P, r, "weld", 7, radius=lambda t: 0.72 + 0.34 * abs(math.sin(t * n * math.pi)))
for s in (1, -1):
    weld("weld top %d" % s, (1.88, 0.8 * s, 11.85), (1.88, 1.25 * s, 9.6 + 1.9), n=4)
    weld("weld back %d" % s, (1.75, 0.95 * s, 6.12), (3.3, 0.8 * s, 6.12), n=7)
    weld("weld front %d" % s, (8.02, 1.2 * s, 6.1), (8.02, 1.2 * s, 7.0), n=5)
    weld("weld strap %d" % s, (8.0, 0.8 * s, 12.0), (10.0, 0.8 * s, 12.5), n=9)

# ---- the side plates, painted -----------------------------------------------------------------------------------------------------------
side = [(1.45, 6.0), (1.45, 11.45), (-1.2, 11.5), (-2.2, 11.15), (-2.75, 10.4), (-2.95, 9.3), (-3.0, 8.1), (-3.3, 7.5), (-2.6, 6.95), (-1.5, 6.0)]
for s in (1, -1):
    plate("side plate %s" % ("left" if s > 0 else "right"), side, 1.22 * s, 1.5 * s, "yellow paint", 0.07, 2)
    for i, (x, z) in enumerate(((1.0, 6.45), (1.0, 11.0), (-1.75, 10.95), (-2.62, 7.6))):
        bolt("side bolt %d %d" % (s, i), (x, 1.48 * s, z), 0.27, 0.2, "steel", s, turn=0.4 + i)

# right side: the high voltage triangle, cut from black tape, and the name, scratched in
def flat(name, polys, y, side, material, h=0.035):
    bm = bmesh.new()
    for p in polys:
        a = [bm.verts.new((x, y * side, z)) for x, z in p]; b = [bm.verts.new((x, (y + h) * side, z)) for x, z in p]
        n = len(p); bm.faces.new(a); bm.faces.new(b)
        for k in range(n): bm.faces.new((a[k], a[(k + 1) % n], b[(k + 1) % n], b[k]))
    add(name, bm, material, 30, smooth=False)
cx, cz = -0.75, 9.55
T0 = [(cx + 1.5 * math.sin(math.radians(a)), cz + 1.5 * math.cos(math.radians(a))) for a in (0, 120, 240)]
T1 = [(cx + 1.12 * math.sin(math.radians(a)), cz + 1.12 * math.cos(math.radians(a))) for a in (0, 120, 240)]
B = [(0.14, 0.72), (-0.34, -0.06), (-0.06, -0.06), (-0.2, -0.62), (0.32, 0.16), (0.03, 0.16)]
flat("warning triangle", [[T0[i], T0[(i + 1) % 3], T1[(i + 1) % 3], T1[i]] for i in range(3)], 1.5, -1, "black mark")
flat("warning bolt", [[(cx + x * 0.92, cz - 0.1 + z * 0.92) for x, z in (B[0], B[1], B[2], B[5])], [(cx + x * 0.92, cz - 0.1 + z * 0.92) for x, z in (B[2], B[3], B[4], B[5])]], 1.5, -1, "black mark")
L = {"S": [(1, .95, .3, 1, 0, .75, .15, .55, .85, .42, 1, .2, .7, 0, 0, .08)], "H": [(0, 0, 0.05, 1), (1, 0, .95, 1), (0, .5, 1, .55)], "O": [(.5, 0, 0, .3, .05, .75, .5, 1, .95, .7, 1, .3, .5, 0)],
     "R": [(0, 0, .05, 1, .8, .95, .9, .65, .1, .5, 1, 0)], "T": [(.5, 0, .5, 1), (0, .95, 1, 1)], "F": [(0, 0, .05, 1, 1, .97), (0, .5, .75, .53)], "U": [(0, 1, .05, .2, .5, 0, .95, .2, 1, 1)],
     "E": [(1, 0, 0, .03, .05, 1, 1, .97), (0, .5, .8, .52)]}
def word(text, x0, z0, w, h, gap, y, side):
    bm = bmesh.new()
    for i, c in enumerate(text):
        for st in L.get(c, []):
            q = [(x0 + (i * (w + gap) + st[k] * w) * (1 if side < 0 else -1), z0 + st[k + 1] * h) for k in range(0, len(st), 2)]
            for a, b in zip(q, q[1:]):
                a, b = Vector(a), Vector(b); d = (b - a).normalized() * 0.05; n = Vector((-d.y, d.x))*1.15; p = [a - d + n, b + d + n * 0.5, b + d - n * 0.5, a - d - n]
                v = [bm.verts.new((s.x, y * side, s.y)) for s in p]; bm.faces.new(v if side > 0 else v[::-1])
    return bm
bm = word("SHORT", -2.12, 7.22, 0.45, 0.58, 0.17, 1.51, -1); me = bpy.data.meshes.new("name scratched"); bm.to_mesh(me); bm.free()
bm = word("FUSE", -1.72, 6.42, 0.45, 0.58, 0.17, 1.51, -1); me2 = bpy.data.meshes.new("name scratched 2"); bm.to_mesh(me2); bm.free()
for m in (me, me2):
    m.materials.append(mat("black mark")); COL.objects.link(bpy.data.objects.new(m.name, m)); own(m)

# left side: the voltmeter
c = (-0.75, 1.42, 9.0); R = Y(1)
lathe("gauge case", [(0, 1.42), (0.5, 1.42), (0.62, 1.34), (0.62, 1.16), (0.46, 1.12), (0.46, 0)], "brass", 32, c, R)
lathe("gauge face", [(0.44, 1.14), (0.475, 1.14), (0.475, 0)], "gauge face", 28, c, R)
P = []
for i in range(9):
    a = math.radians(205 - i * 28.75); u, v = Vector((math.cos(a), math.sin(a))), Vector((-math.sin(a), math.cos(a))); r0 = 0.74 if i % 2 == 0 else 0.84; w = 0.035 if i % 2 else 0.05
    P.append([tuple(Vector((c[0], c[2])) + u * r + v * k) for r, k in ((r0, -w), (0.98, -w), (0.98, w), (r0, w))])
flat("gauge ticks", P[:6], c[1] + 0.475, 1, "black mark", 0.012); flat("gauge red ticks", P[6:], c[1] + 0.475, 1, "red paint", 0.012)
a = math.radians(-8); u, v = Vector((math.cos(a), math.sin(a))), Vector((-math.sin(a), math.cos(a)))
flat("gauge needle", [[tuple(Vector((c[0], c[2])) + u * r + v * k) for r, k in ((-0.25, -0.05), (0.92, -0.012), (0.92, 0.012), (-0.25, 0.05))]], c[1] + 0.5, 1, "red paint", 0.02)
lathe("gauge pin", [(0.47, 0.13), (0.56, 0.12), (0.58, 0)], "brass", 12, c, R)

# ---- the cylinder: a cage with six glass fuses --------------------------------------------------------------------------------------------
sc = lambda k, x: 1.0 - 0.085 * max(0.0, math.cos(2 * math.pi * 6 * k + math.pi)) ** 1.5
for n, x in (("rear", 2.2), ("front", 7.15)):
    lathe("cylinder plate " + n, [(x, 0.3), (x, 2.42), (x + 0.1, 2.55), (x + 0.55, 2.55), (x + 0.65, 2.42), (x + 0.65, 0.3)], "steel", 72, wave=sc, angle=28)
lathe("cylinder axle", [(1.9, 0.42), (8.2, 0.42)], "gunmetal", 16)
for i in range(6):
    a = math.radians(60 * i + 30); q = lambda r: (0, r * math.cos(a), AX + r * math.sin(a))
    lathe("fuse glass %d" % i, [(3.2, 0.60), (3.3, 0.66), (6.7, 0.66), (6.8, 0.60)], "fuse glass", 18, q(1.58), phase=a)
    for j, (x0, x1) in enumerate(((2.75, 3.38), (6.62, 7.25))):
        lathe("fuse cap %d %d" % (i, j), [(x0, 0.70), (x0 + 0.05, 0.74), (x1 - 0.05, 0.74), (x1, 0.70), (x1, 0.55)] if j == 0 else [(x0, 0.55), (x0, 0.70), (x0 + 0.05, 0.74), (x1 - 0.05, 0.74), (x1, 0.70)], "brass", 18, q(1.58), phase=a)
    b = a + math.radians(30); rr = 2.2
    lathe("cylinder rod %d" % i, [(2.6, 0.16), (7.4, 0.16)], "steel", 8, (0, rr * math.cos(b), AX + rr * math.sin(b)))
    lathe("fuse end %d" % i, [(2.05, 0), (2.1, 0.36), (2.21, 0.4)], "brass", 12, q(1.58))

# ---- the coil, the insulator, the fork ----------------------------------------------------------------------------------------------------
lathe("barrel collar", [(10.6, 1.9), (10.7, 2.05), (11.25, 2.05), (11.35, 1.9), (11.35, 1.2)], "steel", 32)
lathe("coil core", [(11.2, 1.5), (14.9, 1.5)], "bakelite", 28)
turns, x0, x1 = 6.5, 11.65, 14.45
n = int(turns * few(26)); P = [Vector((x0 + (x1 - x0) * i / n, 1.74 * math.cos(2 * math.pi * turns * i / n - 1.57), AX + 1.74 * math.sin(2 * math.pi * turns * i / n - 1.57))) for i in range(n + 1)]
tube("coil", P, 0.215, "copper", 9)
lathe("insulator", [(14.6, 1.3), (14.65, 1.6), (14.8, 1.68), (14.95, 1.7), (15.1, 2.2), (15.22, 2.42), (15.4, 2.46), (15.52, 2.3), (15.6, 1.75), (15.72, 1.62), (15.9, 1.62), (16.05, 2.05), (16.17, 2.26), (16.35, 2.3), (16.47, 2.14),
                    (16.55, 1.7), (16.67, 1.58), (16.9, 1.58), (17.0, 1.5), (17.0, 1.2)], "porcelain", 36, angle=50)
lathe("fork head", [(16.95, 1.75), (17.05, 1.9), (17.75, 1.9), (17.95, 1.7), (17.95, 0)], "steel", 32)
for s in (1, -1):
    P = spline([(17.4, 0, AX + 1.28 * s), (19.0, 0, AX + 1.5 * s), (21.4, 0, AX + 1.62 * s), (23.6, 0, AX + 1.38 * s), (25.3, 0, AX + 0.86 * s)], 6)
    bar("prong %s" % ("top" if s > 0 else "bottom"), P, lambda t: 0.70 - 0.46 * t ** 2.2, lambda t: 0.58 - 0.34 * t ** 1.6, "bright steel", 0.55, 3)
    for i, x in enumerate((18.35, 18.95, 19.55)):                                          # copper bands round its root
        z = 1.28 + (x - 17.4) * 0.135 - 0.004 * i
        bar("prong band %d %d" % (s, i), [Vector((x, 0, AX + z * s)), Vector((x + 0.3, 0, AX + (z + 0.035) * s))], lambda t: 0.79, lambda t: 0.68, "copper", 0.55, 3)
    lathe("electrode %d" % s, [(-0.46, 0.0), (-0.42, 0.18), (-0.24, 0.38), (0.0, 0.46), (0.24, 0.38), (0.42, 0.18), (0.46, 0.0)], "copper", 16, (25.5, 0, AX + 0.72 * s), Matrix.Rotation(math.radians(90), 3, "Y"), angle=80)
lathe("spark rod holder", [(17.9, 0.62), (18.25, 0.62), (18.4, 0.48), (18.4, 0.2)], "brass", 18)
lathe("spark rod", [(18.3, 0.27), (20.6, 0.25), (20.95, 0.12), (21.05, 0)], "spark", 14)

# the hose clamp that holds the coil's front
lathe("clamp band", [(14.32, 1.98), (14.32, 2.05), (14.72, 2.05), (14.72, 1.98)], "steel", 36)
plate("clamp screw box", [(14.24, 10.9), (14.8, 10.9), (14.8, 11.42), (14.24, 11.42)], -0.55, 0.42, "steel", 0.08, 1)
lathe("clamp screw", [(0, 0.2), (0.3, 0.2), (0.34, 0.15)], "brass", 8, (14.52, 0.4, 11.17), Y(1))

# ---- wires ----------------------------------------------------------------------------------------------------------------------------------
P = spline([(9.3, 0, 5.5), (9.9, 0, 4.75), (11.3, 0, 4.35), (13.6, 0, 4.7), (15.6, 0, 5.7), (17.3, 0, 7.15)], 8)
tube("cable", P, 0.36, "cloth cable", 12)
def ferrule(name, a, b, r, m="brass"):
    a, b = Vector(a), Vector(b); d = (b - a); q = Vector((1, 0, 0)).rotation_difference(d.normalized()).to_matrix(); l = d.length
    lathe(name, [(0, r * 0.95), (0.08, r), (l * 0.6, r), (l * 0.68, r * 0.86), (l, r * 0.86)], m, 14, a, q)
ferrule("cable end back", (9.15, 0, 5.75), P[0].lerp(P[-1], 0) + Vector((0.45, 0, -0.62)), 0.5); ferrule("cable end front", (17.45, 0, 7.3), (16.3, 0, 6.27), 0.5)
for t in (0.35, 0.65):
    k = int(t * (len(P) - 1)); ferrule("cable tape %d" % k, P[k], P[k] + (P[k + 1] - P[k]).normalized() * 0.85, 0.43, "black tape")
P = spline([(-0.2, 1.5, 7.75), (0.6, 1.75, 6.7), (2.4, 1.35, 5.75), (5.2, 1.0, 5.85), (8.2, 1.55, 6.2), (9.6, 1.72, 7.4), (10.9, 1.85, 8.1), (11.6, 1.95, 8.6)], 7)
tube("red wire", P, 0.13, "red wire", 8)
P = spline([(-1.3, 1.5, 7.75), (-0.6, 1.72, 6.55), (2.2, 1.3, 5.45), (5.0, 1.02, 5.5), (8.4, 1.5, 5.8), (9.7, 1.6, 6.6), (10.8, 1.7, 7.5)], 7)
tube("black wire", P, 0.13, "black wire", 8)
for x in (4.1, 6.6):
    plate("wire clip %d" % x, [(x, 5.28), (x + 0.4, 5.28), (x + 0.4, 6.22), (x, 6.22)], 0.7, 1.22, "steel", 0.06, 1)

# ---- the hammer: a breaker's knife switch -------------------------------------------------------------------------------------------------
piv = Vector((-1.75, 0, 12.35)); d = Vector((-0.80, 0, 0.60)).normalized(); nrm = Vector((-d.z, 0, d.x))
def along(p): return [(lambda q: (q.x, q.z))(piv + d * a + nrm * b) for a, b in p]
plate("hammer base", [(-2.55, 11.3), (-0.7, 11.8), (-0.7, 12.72), (-2.3, 12.5)], -0.72, 0.72, "bakelite", 0.12)
plate("hammer blade", along([(-0.45, -0.28), (2.5, -0.34), (2.5, 0.34), (-0.45, 0.32)]), -0.15, 0.15, "copper", 0.05, 1)
for s in (1, -1):
    plate("hammer ear %d" % s, [(-2.25, 12.2), (-1.25, 12.2), (-1.35, 12.95), (-1.75, 13.1), (-2.15, 12.95)], 0.19 * s, 0.40 * s, "copper", 0.05, 1)
    bolt("hammer pin %d" % s, (-1.75, 0.38 * s, 12.62), 0.22, 0.16, "steel", s)
    plate("switch jaw %d" % s, [(0.1, 12.55), (0.95, 12.55), (0.95, 13.35), (0.55, 13.55), (0.1, 13.35)], 0.15 * s, 0.34 * s, "copper", 0.05, 1)
q = Vector((1, 0, 0)).rotation_difference(d).to_matrix()
lathe("hammer handle", [(2.3, 0.0), (2.3, 0.36), (2.42, 0.46), (2.65, 0.42), (3.0, 0.44), (3.5, 0.60), (3.95, 0.64), (4.3, 0.52), (4.48, 0.28), (4.53, 0)], "red enamel", 24, piv, q, angle=60)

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
grip("grip core", -5.6, 5.0, 10, -0.06, "bakelite")
W = 1.18                                                                                 # the tape: one turn climbs so much; each lies over the last
def tape(k, z):
    f = ((z + 4.9) / W - k) % 1.0
    return 0.03 + 0.13 * f + (0.03 * math.sin(9 * z + 14 * k) * f)
grip("grip tape", -4.75, 4.55, few(96), tape, "black tape", 50, few(32))
bm = bmesh.new()                                                                          # the copper strip down its back, where the hand charges it
R = []
for i in range(25):
    z = -3.9 + 8.3 * i / 24; S = section(z, 0.0, 40); o = []
    for k in (17, 18, 19, 20, 21, 22, 23): o.append(S[k] + (S[k] - Vector((0.235 * z, 0, z))).normalized() * 0.27)
    for k in (23, 22, 21, 20, 19, 18, 17): o.append(S[k] + (S[k] - Vector((0.235 * z, 0, z))).normalized() * 0.05)
    R.append(o)
rings(bm, R); add("grip contact", bm, "copper", 40)
for z in (-3.4, 0.2, 3.9):
    lathe("contact rivet %s" % z, [(0, 0.24), (0.08, 0.23), (0.15, 0.14), (0.17, 0)], "brass", 12, (section(z, 0.25, 40)[20].x + 0.02, 0, z), Matrix.Rotation(math.pi, 3, "Y"), angle=70)
for s in (1, -1):
    lathe("grip button %d" % s, [(0, 0.62), (0.12, 0.60), (0.2, 0.46), (0.2, 0.2), (0.15, 0)], "copper", 20, (1.0, 1.44 * s, 3.55), Y(s))
def cap(k, z): return 0.12 + (0.14 if z > -5.9 else 0.0)
bm = bmesh.new(); rings(bm, [section(-4.95, 0.02), section(-4.95, 0.20), section(-5.1, 0.26), section(-5.75, 0.30), section(-6.0, 0.22), section(-6.12, 0.02)]); add("butt cap", bm, "steel", 30)
bm = bmesh.new(); n = 22; R = [[Vector((-1.55 + (0.62 + 0.115 * math.cos(b)) * math.cos(a), 0.115 * math.sin(b), -6.45 + (0.62 + 0.115 * math.cos(b)) * math.sin(a))) for b in [2 * math.pi * j / 8 for j in range(8)]] for a in [2 * math.pi * i / n for i in range(n)]]
rings(bm, R, closed=True); add("lanyard ring", bm, "steel", 60)
grip("grip collar", 4.3, 4.95, 2, 0.14, "gunmetal", 30)

LOW = -0.75                                                                               # the upper part sits this much lower on the hand
for o in COL.objects:
    if not o.name.startswith(("grip", "contact", "butt", "lanyard", "trigger")):
        o.data.transform(Matrix.Translation((0, 0, LOW)))
tri = sum(sum(len(p.vertices) - 2 for p in o.data.polygons) for o in COL.objects)
print("PARTS", len(COL.objects), "TRIANGLES", tri)
bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(OUT), check_existing=False)
