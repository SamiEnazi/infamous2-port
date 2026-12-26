# "Bolt Action": a lightning sniper made of a power line, modelled from zero by this script. Nothing is loaded: no other model, picture, font or game file.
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
COL = bpy.data.collections.new("Bolt Action - parts"); SC.collection.children.link(COL)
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
    if w <= 0 or (LO and w < 0.15): return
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
    bm = bmesh.new(); R = []; round_ = LO and seg > 8; seg = few(seg, min(seg, 6)); angle = max(angle, 360 / seg + 8) if round_ else angle        # (few sides: still smooth round it)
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
    bm = bmesh.new(); R = []; seg = few(seg, 4 if r < 0.22 else 5); angle = max(angle, 360 / seg + 8) if LO else angle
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
    return lathe(name, [(0, r), (h, r * 0.9)] if LO else [(0, r), (h * 0.75, r), (h, r * 0.82)], material, sides, at, R, turn, angle=20)


def Y(side): return Matrix.Rotation(math.radians(90 * side), 3, "Z")

def Q(d): return Vector((1, 0, 0)).rotation_difference(Vector(d).normalized()).to_matrix()


def weld(name, a, b, r=0.13, n=11):
    """a row of beads"""
    a, b = Vector(a), Vector(b); m = 3 if not LO else 1; P = [a.lerp(b, i / (n * m)) for i in range(n * m + 1)]
    tube(name, P, r, "weld", 7, radius=lambda t: 0.72 + 0.34 * abs(math.sin(t * n * math.pi)))


def ringweld(name, x, r, a=0.12, n=30, z=AX):
    """a weld all round, at x"""
    m = 1 if LO else 3; n = n // 2 if LO else n; k = n * m; bm = bmesh.new(); s = few(7, 4); R = []
    for i in range(k):
        g = 2 * math.pi * i / k; q = a * (0.72 + 0.34 * abs(math.sin(math.pi * i / m))) if not LO else a
        R.append([Vector((x + q * math.cos(2 * math.pi * j / s), (r + q * math.sin(2 * math.pi * j / s)) * math.cos(g), z + (r + q * math.sin(2 * math.pi * j / s)) * math.sin(g))) for j in range(s)])
    rings(bm, R, closed=True); add(name, bm, "weld", 40)


def hoop(name, at, axis, R0, r, material, n=24, seg=8):
    """a wire ring round an axis"""
    M = Q(axis); at = Vector(at); n = few(n, 10); seg = few(seg, 5); bm = bmesh.new()
    rings(bm, [[at + M @ Vector((r * math.sin(b), (R0 + r * math.cos(b)) * math.cos(a), (R0 + r * math.cos(b)) * math.sin(a))) for b in [2 * math.pi * j / seg for j in range(seg)]] for a in [2 * math.pi * i / n for i in range(n)]], closed=True)
    add(name, bm, material, 60)


def flat(name, polys, y, side, material, h=0.035):
    bm = bmesh.new()
    for p in polys:
        mx, mz = sum(q[0] for q in p) / len(p), sum(q[1] for q in p) / len(p); p = [(mx + (x - mx) * .999, mz + (z - mz) * .999) for x, z in p]        # (neighbours must not grow together)
        a = [bm.verts.new((x, y * side, z)) for x, z in p]; b = [bm.verts.new((x, (y + h) * side, z)) for x, z in p]
        n = len(p); bm.faces.new(a); bm.faces.new(b)
        for k in range(n): bm.faces.new((a[k], a[(k + 1) % n], b[(k + 1) % n], b[k]))
    add(name, bm, material, 30, smooth=False)


L = {"B": [(0, 0, .04, 1, .75, .96, .85, .75, .6, .55, .1, .52), (.6, .55, 1, .35, .9, .06, 0, 0)], "O": [(.5, 0, 0, .3, .05, .75, .5, 1, .95, .7, 1, .3, .5, 0)], "L": [(.05, 1, 0, 0, .95, .04)],
     "T": [(.5, 0, .5, 1), (0, .95, 1, 1)], "A": [(0, 0, .48, 1, 1, .02), (.2, .36, .82, .4)], "C": [(1, .85, .55, 1, .08, .75, 0, .3, .45, 0, 1, .12)], "I": [(.5, 0, .45, 1)], "N": [(0, 0, .04, 1, .94, .02, 1, 1)],
     "0": [(.5, 0, 0, .3, 0, .7, .5, 1, 1, .7, 1, .3, .5, 0)], "1": [(.2, .75, .55, 1, .55, 0)], "2": [(0, .8, .5, 1, 1, .75, 0, 0, 1, 0)], "3": [(0, 1, 1, 1, .45, .6, 1, .3, .5, 0, 0, .15)], "6": [(.9, 1, .15, .55, 0, .25, .5, 0, 1, .25, .6, .52, .1, .4)],
     "7": [(0, 1, 1, 1, .4, 0)], "K": [(0, 0, 0, 1), (.95, 1, .05, .45, 1, 0)], "V": [(0, 1, .5, 0, 1, 1)], "-": [(.1, .5, .9, .5)]}


def word(name, text, x0, z0, w, h, gap, y, side, material="black mark", fat=0.05, at=None):
    """letters of straight strokes, painted on a side (or on any plane: at(u, v) -> a place)"""
    bm = bmesh.new()
    for i, c in enumerate(text):
        for st in L.get(c, []):
            q = [(x0 + (i * (w + gap) + st[k] * w) * (1 if side < 0 else -1), z0 + st[k + 1] * h) for k in range(0, len(st), 2)]
            for a, b in zip(q, q[1:]):
                a, b = Vector(a), Vector(b); d = (b - a).normalized() * fat; n = Vector((-d.y, d.x)) * 1.15; p = [a - d + n, b + d + n * 0.7, b + d - n * 0.7, a - d - n]
                v = [bm.verts.new(at(s.x, s.y) if at else (s.x, y * side, s.y)) for s in p]; bm.faces.new(v if side > 0 else v[::-1])
    me = bpy.data.meshes.new(name); bm.to_mesh(me); bm.free(); me.materials.append(mat(material)); COL.objects.link(bpy.data.objects.new(name, me)); own(me)


def ferrule(name, a, b, r, m="brass", seg=14):
    a, b = Vector(a), Vector(b); d = b - a; l = d.length
    lathe(name, [(0, r), (l * 0.62, r), (l, r * 0.84)] if LO else [(0, r * 0.95), (0.08, r), (l * 0.6, r), (l * 0.68, r * 0.86), (l, r * 0.86)], m, seg, a, Q(d))


def clamp(name, x, z, r, w=0.8, screw=-1, y=0.0, material="steel", up=0.0):
    """a hose clamp round a pipe that lies along x; its screw box on the right (-1) or the left (1), `up` degrees above the side"""
    lathe(name + " band", [(x - w / 2, r - 0.08), (x - w / 2, r + 0.09), (x + w / 2, r + 0.09), (x + w / 2, r - 0.08)], material, 32, (0, y, z), angle=30)
    g = math.radians(up); o = Vector((0, screw * math.cos(g), math.sin(g))); t = Vector((0, -screw * math.sin(g), math.cos(g))); c = Vector((x, y, z)) + o * (r + 0.22); bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0, matrix=Matrix.Translation(c) @ Matrix(((w * 1.15, 0, 0), (0, o.y * 0.42, t.y * 1.25), (0, o.z * 0.42, t.z * 1.25))).to_4x4()); bevel(bm, 0.07, 1); add(name + " box", bm, material)
    lathe(name + " screw", [(0, 0.19), (0.32, 0.19), (0.38, 0.13)], "brass", 8, c + t * 0.6, Q(t), 0.2, 30)


def rivet(name, at, side, r=0.19, m="brass"):
    lathe(name, [(0, r), (r * 0.5, r * 0.8), (r * 0.75, 0)] if LO else [(0, r), (r * 0.4, r * 0.93), (r * 0.7, r * 0.55), (r * 0.8, 0)], m, 10, at, Y(side) if isinstance(side, int) else Q(side), angle=70)


def poly(P): return [tuple(p) for p in P]


# ---- the breech: a box of welded steel over the handle ----------------------------------------------------------------------------------
plate("breech", [(11.1, 4.6), (11.1, 11.4), (10.3, 12.2), (-1.2, 12.2), (-4.0, 11.6), (-5.6, 10.6), (-5.6, 5.6), (-2.9, 5.6), (-1.9, 4.6)], -1.3, 1.3, "gunmetal", 0.2, 3)
side = [(10.4, 5.15), (10.4, 10.9), (9.7, 11.6), (-1.2, 11.6), (-3.6, 11.1), (-4.7, 10.3), (-4.7, 6.5), (-3.9, 6.0), (-2.4, 6.0), (-1.5, 5.15)]
for s in (1, -1):
    plate("side plate %d" % s, side, 1.22 * s, 1.5 * s, "yellow paint", 0.07, 2)
    for i, (x, z) in enumerate(((9.92, 5.62), (9.75, 10.95), (-4.1, 7.05)) if s < 0 else ((9.85, 5.7), (9.75, 10.95), (-4.1, 7.05), (-3.75, 10.45))):
        bolt("side bolt %d %d" % (s, i), (x, 1.48 * s, z), 0.27, 0.2, "steel", s, turn=0.4 + i)
word("name", "BOLT ACTION", -1.35, 5.58, 0.755, 1.08, 0.245, 1.515, -1, fat=0.085)

# left side: the high voltage triangle and the meter off a house wall: glass over a dial and a counter
cx, cz = 6.6, 8.35
T0 = [(cx + 2.25 * math.sin(math.radians(a)), cz + 2.25 * math.cos(math.radians(a))) for a in (0, 120, 240)]
T1 = [(cx + 1.68 * math.sin(math.radians(a)), cz + 1.68 * math.cos(math.radians(a))) for a in (0, 120, 240)]
B = [(0.14, 0.72), (-0.34, -0.06), (-0.06, -0.06), (-0.2, -0.62), (0.32, 0.16), (0.03, 0.16)]
flat("warning triangle", [[T0[i], T0[(i + 1) % 3], T1[(i + 1) % 3], T1[i]] for i in range(3)], 1.5, 1, "black mark")
flat("warning bolt", [[(cx - x * 1.38, cz - 0.15 + z * 1.38) for x, z in (B[0], B[1], B[2], B[5])], [(cx - x * 1.38, cz - 0.15 + z * 1.38) for x, z in (B[2], B[3], B[4], B[5])]], 1.5, 1, "black mark")
c = (0.35, 1.45, 9.05); R = Y(1)
lathe("meter base", [(0, 2.05), (0.3, 2.05), (0.4, 1.95), (0.4, 1.6)], "zinc", 32, c, R)
lathe("meter ring", [(0.35, 1.72), (0.76, 1.70), (0.84, 1.42), (0.62, 1.38)] if LO else [(0.35, 1.72), (0.72, 1.72), (0.84, 1.62), (0.84, 1.42), (0.62, 1.38), (0.62, 0)], "brass", 32, c, R)
lathe("meter face", [(0.60, 1.4), (0.64, 1.4), (0.64, 0)], "gauge face", 28, c, R)
y = c[1] + 0.64
flat("meter window", [[(c[0] - 0.98, 9.2), (c[0] + 0.98, 9.2), (c[0] + 0.98, 9.9), (c[0] - 0.98, 9.9)]], y, 1, "black mark", 0.02)
word("meter count", "66" if LO else "0066", c[0] + (-0.07 if LO else 0.83), 9.33, 0.3, 0.44, 0.15, y + 0.03, 1, "gauge face", 0.035)
flat("meter wheel", [[(c[0] - 1.02, 8.55), (c[0] + 1.02, 8.55), (c[0] + 1.02, 8.75), (c[0] - 1.02, 8.75)]], y, 1, "zinc", 0.05)
flat("meter mark", [[(c[0] - 0.55, 8.54), (c[0] - 0.2, 8.54), (c[0] - 0.2, 8.76), (c[0] - 0.55, 8.76)]], y + 0.045, 1, "red paint", 0.02)
word("meter unit", "KV", c[0] + 0.32, 7.93, 0.24, 0.3, 0.14, y + 0.02, 1, "black mark", 0.03)

# three neon lamps on the back's right shoulder: what he sees of the charge from behind
for i in range(3):
    x = 0.1 - 1.35 * i; z = 12.2 if x > -1.2 else 12.2 - (-1.2 - x) * 0.214; d = Vector((-0.35, -0.35, 1))
    lathe("lamp foot %d" % i, [(-0.25, 0.47), (0.22, 0.47), (0.3, 0.4), (0.3, 0.2)], "brass", 12, (x, -0.86, z), Q(d))
    lathe("lamp %d" % i, [(0.25, 0.36), (0.62, 0.37), (0.88, 0.24), (0.98, 0)] if LO else [(0.25, 0.36), (0.6, 0.38), (0.84, 0.29), (0.96, 0.13), (0.99, 0)], "neon", 12, (x, -0.86, z), Q(d), angle=80)

# ---- the bolt: a knife switch, hinged at the back ------------------------------------------------------------------------------------------
piv = Vector((-2.35, -2.75, 8.75)); TILT = math.radians(15); d = Vector((math.cos(TILT), 0, math.sin(TILT))); nrm = Vector((-d.z, 0, d.x))
def along(p): return [(lambda q: (q.x, q.z))(piv + d * a + nrm * b) for a, b in p]
plate("switch slate", along([(-1.25, -1.2), (8.1, -1.2), (8.1, 1.15), (-1.25, 1.15)]), -2.05, -1.45, "bakelite", 0.12, 2)
for i, (a, b) in enumerate(((-0.85, 0.75), (-0.85, -0.8), (7.7, 0.75), (7.7, -0.8))):
    p = piv + d * a + nrm * b; lathe("slate screw %d" % i, [(0, 0.2), (0.12, 0.17)] if LO else [(0, 0.2), (0.1, 0.19), (0.13, 0.1), (0.13, 0)], "brass", 10, (p.x, -2.04, p.z), Y(-1), angle=50)
plate("switch blade", along([(-0.42, -0.34), (-0.42, 0.34), (-0.2, 0.46), (8.15, 0.46), (8.15, -0.46), (-0.2, -0.46)]), -2.88, -2.62, "copper", 0.06, 1)
q = Q(d)
lathe("switch ferrule", [(7.9, 0.2), (7.9, 0.5), (8.0, 0.55), (8.45, 0.55), (8.6, 0.45), (8.6, 0.2)], "brass", 14, piv, q)
lathe("switch handle", [(8.5, 0.0), (8.5, 0.42), (8.65, 0.56), (8.95, 0.50), (9.4, 0.52), (10.1, 0.72), (10.8, 0.79), (11.4, 0.68), (11.75, 0.42), (11.85, 0.0)], "red enamel", 24, piv, q, angle=60)
for k, y0 in (("in", -2.58), ("out", -3.14)):                                                                  # its ears and its jaws, either side of the blade
    plate("switch ear " + k, along([(-0.55, -1.0), (0.55, -1.0), (0.5, 0.2), (0.25, 0.5), (-0.25, 0.5), (-0.5, 0.2)]), y0, y0 + 0.22, "copper", 0.05, 1)
    plate("switch jaw " + k, along([(5.7, -1.0), (7.05, -1.0), (7.05, 0.55), (6.75, 0.85), (6.0, 0.85), (5.7, 0.55)]), y0, y0 + 0.22, "copper", 0.05, 1)
plate("switch ear foot", along([(-0.65, -1.02), (0.65, -1.02), (0.65, -0.68), (-0.65, -0.68)]), -3.18, -1.95, "copper", 0.05, 1)
plate("switch jaw foot", along([(5.6, -1.02), (7.15, -1.02), (7.15, -0.68), (5.6, -0.68)]), -3.18, -1.95, "copper", 0.05, 1)
bolt("switch pin", (piv.x, -3.12, piv.z), 0.33, 0.24, "steel", -1); p = piv + d * 6.4; bolt("switch jaw bolt", (p.x, -3.12, p.z + 0.1), 0.24, 0.17, "steel", -1, turn=0.8)

# ---- the transformer: an iron core, a glass tube with lightning in it, five turns of copper -----------------------------------------------
X0, X1 = 11.0, 27.2; ZB, ZT = 4.7, 13.3
plate("core back", [(X0, ZB), (13.3, ZB), (13.3, ZT), (X0, ZT)], -2.0, 2.0, "iron core", 0.12, 1)
plate("core front", [(24.9, ZB), (X1, ZB), (X1, ZT), (24.9, ZT)], -2.0, 2.0, "iron core", 0.12, 1)
plate("core top", [(13.2, 12.15), (25.0, 12.15), (25.0, ZT - 0.02), (13.2, ZT - 0.02)], -1.98, 1.98, "iron core", 0.12, 1)
plate("core bottom", [(13.2, ZB + 0.02), (25.0, ZB + 0.02), (25.0, 5.85), (13.2, 5.85)], -1.98, 1.98, "iron core", 0.12, 1)
for s in (1, -1):                                                                                               # the angle irons that hold it together
    for k, z0, z1, zl in (("top", 12.45, 13.55, 13.3), ("bottom", 4.45, 5.5, 4.45)):
        plate("core iron %s %d" % (k, s), [(X0 - 0.3, z0), (X1 + 0.3, z0), (X1 + 0.3, z1), (X0 - 0.3, z1)], 1.96 * s, 2.24 * s, "gunmetal", 0.07, 1)
        if k == "top": plate("core lip %d" % s, [(X0 - 0.3, zl), (X1 + 0.3, zl), (X1 + 0.3, zl + 0.25), (X0 - 0.3, zl + 0.25)], 1.2 * s, 2.2 * s, "gunmetal", 0.07, 1)
        for i, x in enumerate((12.1, 26.1)): bolt("core bolt %s %d %d" % (k, s, i), (x, 2.22 * s, (z0 + z1) / 2), 0.36, 0.3, "steel", s, turn=0.2 + i + s)
lathe("coil end back", [(13.2, 3.16), (13.75, 3.16), (13.85, 3.06), (13.85, 2.0)], "bakelite", 32)
lathe("coil end front", [(24.35, 2.0), (24.35, 3.06), (24.45, 3.16), (25.0, 3.16)], "bakelite", 32)
lathe("glass", [(13.8, 2.62), (24.4, 2.62)], "fuse glass", 36)
turns, x0, x1 = 5, 14.75, 23.45; n = turns * (11 if LO else 30)
P = [Vector((x0 + (x1 - x0) * i / n, 2.84 * math.cos(2 * math.pi * turns * i / n - 1.9), AX + 2.84 * math.sin(2 * math.pi * turns * i / n - 1.9))) for i in range(n + 1)]
tube("coil", P, 0.27, "copper", 10)
for k, x in (("back", 14.35), ("front", 23.85)):                                                                 # caps of the tube
    lathe("glass cap " + k, [(x - 0.55, 2.6), (x - 0.55, 2.74), (x + 0.3 * (1 if k == "back" else -1) + 0.25, 2.74), (x + 0.3 * (1 if k == "back" else -1) + 0.25, 2.6)], "brass", 36)
for s in () if LO else (1, -1):
    weld("weld core back %d" % s, (10.95, 1.42 * s, 5.0), (10.95, 1.42 * s, 11.2), 0.16, n=7 if LO else 15)
plate("breech strap", [(8.4, 12.1), (12.2, 13.2), (12.9, 13.2), (12.9, 13.62), (12.0, 13.62), (8.4, 12.62)], -0.75, 0.75, "steel", 0.08, 1)

# ---- the stock: a piece of an old utility pole, its brace, the shoulder ------------------------------------------------------------------
def pole(name, x0, x1, material, grow=0.0, m=9, n=26, caps=True):
    n = few(n, 14); m = few(m, 4) if m > 3 else m; bm = bmesh.new(); R = []
    for i in range(m + 1):
        x = x0 + (x1 - x0) * i / m; ring = []
        for k in range(n):
            a = 2 * math.pi * k / n; r = poler(x) + grow
            if not grow: r *= 1 + 0.018 * math.sin(3 * a + 1.0 + x * 0.05) + 0.012 * math.sin(7 * a + x * 0.11) + 0.01 * math.sin(x * 0.7 + 2 * a)
            ring.append(Vector((x, r * math.cos(a), polez(x) + r * math.sin(a))))
        R.append(ring)
    rings(bm, R, caps=caps); return add(name, bm, material, 40)
polez = lambda x: 8.1 + (x + 5) * 0.03; poler = lambda x: 2.5 - (x + 5) * 0.017
pole("log", -5.9, -28.6, "pole wood", n=30)
pole("log socket", -5.4, -9.9, "gunmetal", 0.24, 2); pole("log socket lip", -9.4, -10.2, "steel", 0.4, 1)
ringweld("socket weld", -5.6, 2.7, 0.15, 30, polez(-5.6))
x = -7.5
for s in (1, -1):                                                                                                # the bolt through it, with its square washers
    lathe("through washer %d" % s, [(0, 1.15), (0.16, 1.15), (0.2, 1.08), (0.2, 0)], "rusty iron", 4, (x, 2.62 * s, polez(x)), Y(s), math.pi / 4, 20)
    bolt("through nut %d" % s, (x, 2.8 * s, polez(x)), 0.6, 0.45, "rusty iron", s, turn=0.5)
    lathe("through end %d" % s, [(0, 0.3), (0.78, 0.3), (0.86, 0.22), (0.86, 0)], "rusty iron", 8, (x, 2.8 * s, polez(x)), Y(s))
pole("log band", -24.9, -26.3, "rusty iron", 0.16, 1)                                                            # an iron band where it began to split
plate("band ear", [(-26.25, 10.7), (-24.95, 10.7), (-24.95, 11.75), (-26.25, 11.75)], -0.62, -0.32, "rusty iron", 0.06, 1); plate("band ear 2", [(-26.25, 10.7), (-24.95, 10.7), (-24.95, 11.75), (-26.25, 11.75)], 0.32, 0.62, "rusty iron", 0.06, 1)
lathe("band bolt", [(-1.0, 0), (-1.0, 0.36), (-0.62, 0.36), (-0.62, 0.2), (0.62, 0.2), (0.62, 0.36), (1.0, 0.36), (1.0, 0)], "steel", 6, (-25.6, 0, 11.3), Y(1), angle=20)
# the shoulder: a steel plate, a tyre's rubber on it
butt = [(-28.4, 10.6), (-28.4, -2.6), (-28.9, -3.3), (-29.2, -3.3), (-29.2, 10.9), (-28.8, 10.9)]
plate("butt plate", butt, -1.55, 1.55, "steel", 0.1, 2)
bz = lambda t: -29.95 + 0.75 * (2 * t - 1) ** 2 * (1 if t < .5 else .8)                                              # hollow, for the shoulder
Z = [-3.75 + 15.0 * i / (8 if LO else 16) for i in range((8 if LO else 16) + 1)]
plate("butt rubber", [(-29.1, -3.75), (-29.1, 11.25)] + [(-29.75 - 0.55 * abs(2 * (z + 3.75) / 15.0 - 1) ** 2, z) for z in Z[::-1]], -1.95, 1.95, "tyre rubber", 0.28, 3)
for i in range(6):
    z = -2.2 + i * 2.35; plate("butt tread %d" % i, [(-30.12 - 0.3 * abs(i / 2.5 - 1) ** 2, z), (-29.6, z), (-29.6, z + 1.15), (-30.12 - 0.3 * abs(i / 2.5 - 1) ** 2, z + 1.15)], -1.6, 1.6, "tyre rubber", 0.09, 1)
P = [Vector((-10.6, 0, 5.35)), Vector((-13.2, 0, 4.55)), Vector((-26.4, 0, -1.7)), Vector((-28.6, 0, -2.3))]                 # the crossarm's brace: a strap of flat iron
P = spline(P, 4); bar("brace", P, lambda t: 0.8, lambda t: 0.42, "zinc", 0.4, 2)
plate("brace foot", [(-10.0, 5.1), (-10.0, 5.75), (-12.6, 5.85), (-12.6, 5.25), (-11.6, 4.75)], -0.7, 0.7, "zinc", 0.08, 1)
weld("weld brace", (-28.3, -0.8, -1.95), (-28.3, 0.8, -1.95), 0.17, 6)
for x in (-14.6, -25.6):
    t = min(P, key=lambda p: abs(p.x - x)); rivet("brace rivet %d" % x, (t.x, 0, t.z + 0.4), (0.4, 0, 1), 0.3, "steel")
plate("butt web", [(-28.6, 5.6), (-28.6, 1.4), (-28.1, 1.4), (-26.0, 5.0)], -0.28, 0.28, "gunmetal", 0.06, 1)
# the pole's number, on tin, with two nails; the copper earth wire that runs down every pole, its staples
TX = -15.2; TR = poler(TX) + 0.1
def on(u, v, up=0.0): a = v / TR; return Vector((u, -(TR + up) * math.cos(a), polez(u) + (TR + up) * math.sin(a)))
bm = bmesh.new(); m = 2 if LO else 6; u0, u1, v0, v1 = TX - 2.6, TX + 2.6, -1.3, 1.45
rings(bm, [[on(u0 + 0.12 * (k in (0, m)), v0 + (v1 - v0) * k / m, up) for k, up in [(k, 0.03) for k in range(m + 1)] + [(k, -0.12) for k in range(m, -1, -1)]]] + [[on(u, v0 + (v1 - v0) * k / m, up) for k, up in [(k, 0.03) for k in range(m + 1)] + [(k, -0.12) for k in range(m, -1, -1)]] for u in (u0 + 0.12, u1 - 0.12, u1)])
add("pole tag", bm, "tin", 30)
word("tag number", "1207", TX - 1.75, 0.05, 0.62, 0.86, 0.3, 0, -1, "black mark", 0.06, at=lambda u, v: on(u, v, 0.10)); word("tag line", "66 KV", TX - 1.45, -0.95, 0.42, 0.6, 0.22, 0, -1, "black mark", 0.045, at=lambda u, v: on(u, v, 0.10))
for u in (TX - 2.25, TX + 2.25): p = on(u, 0.05, 0.0); rivet("tag nail %.1f" % u, p, (0, p.y, p.z - polez(u)), 0.17, "rusty iron")
def wire(x, a, up=0.08): a = math.radians(a); r = poler(x) + up; return (x, -r * math.cos(a), polez(x) + r * math.sin(a))
P = spline([wire(-9.6, 52, .36), wire(-10.6, 50, .3), wire(-12, 47), wire(-16, 50), wire(-20, 46), wire(-23.8, 49), wire(-24.8, 49, .28), wire(-26.5, 48, .28), wire(-27.6, 47), wire(-28.9, 46, .25)], 3)
tube("earth wire", P[::2] if LO else P, 0.13, "copper", 6)
for x, a in () if LO else ((-12.6, 47), (-19.4, 46.5), (-23.2, 48.5)):
    tube("staple %d" % x, [Vector(wire(x + 0.05 * k, a + g, u)) for k, (g, u) in enumerate(((-8, -.1), (-7, .2), (0, .3), (7, .2), (8, -.1)))], 0.08, "rusty iron", 5)
# a lineman's climbing step, driven through from below: the sling hangs on it
P = spline([(-18.3, 0, 5.6), (-18.3, 0, 4.2), (-18.25, 0, 3.4), (-17.6, 0, 2.85), (-15.6, 0, 2.85), (-15.1, 0, 3.1), (-15.0, 0, 3.6)], 3)
tube("climbing step", P, 0.33, "rusty iron", 9); lathe("step collar", [(0, 0.75), (0.2, 0.75), (0.28, 0.6), (0.28, 0.2)], "rusty iron", 4, (-18.3, 0, 5.1), Matrix.Rotation(math.radians(90), 3, "Y"), math.pi / 4, 20)

# ---- fore-end: a block of a crossarm, two U-bolts over the barrel ---------------------------------------------------------------------------
plate("block", [(27.3, 4.95), (39.4, 4.95), (39.9, 5.5), (39.9, 7.1), (39.4, 7.7), (27.3, 7.7)], -1.6, 1.6, "pole wood", 0.28, 2)
plate("block end", [(39.7, 5.0), (40.3, 5.2), (40.3, 10.0), (39.7, 10.0)], -1.15, 1.15, "gunmetal", 0.1, 1)
plate("block floor", [(28.4, 4.5), (38.2, 4.5), (38.6, 5.05), (28.0, 5.05)], -1.25, 1.25, "gunmetal", 0.1, 1)
lathe("sleeve", [(27.1, 1.45), (27.9, 1.45), (28.0, 1.1), (39.8, 1.1)], "steel", 24)
lathe("sleeve tape", [(32.2, 1.09), (32.3, 1.21), (33.3, 1.22), (33.4, 1.3), (34.6, 1.28), (34.7, 1.09)] if LO else [(32.2, 1.08), (32.25, 1.2), (33.3, 1.22), (33.35, 1.3), (34.6, 1.28), (34.65, 1.21), (35.3, 1.2), (35.35, 1.08)], "black tape", 24, angle=30)
for i, x in enumerate((29.6, 37.4)):
    P = [Vector((x, 1.3 * s, z)) for s, z in ((1, 5.6), (1, AX))] + [Vector((x, 1.3 * math.cos(a), AX + 1.3 * math.sin(a))) for a in [math.pi * k / 8 for k in range(1, 8)]] + [Vector((x, -1.3, AX)), Vector((x, -1.3, 5.6))]
    P = [p + Vector((0, 0.42 * (1 if p.y > 0 else -1) * max(0, min(1, (8.2 - p.z) / .8)), 0)) for p in P]
    tube("U bolt %d" % i, P, 0.24, "zinc", 8)
    for s in (1, -1): plate("U plate %d %d" % (i, s), [(x - 0.6, 5.4), (x + 0.6, 5.4), (x + 0.6, 6.6), (x - 0.6, 6.6)], 1.5 * s, 1.72 * s, "zinc", 0.05, 1); lathe("U nut %d %d" % (i, s), [(6.0, 0.44), (6.5, 0.44), (6.58, 0.36)], "zinc", 6, (x, 1.72 * s, 0), Matrix.Rotation(math.radians(-90), 3, "Y"), angle=20)

# ---- the barrel: a string of insulators on a steel rod ----------------------------------------------------------------------------------------
lathe("rod", [(39.5, 0.95), (42.5, 0.95), (42.7, 0.62), (80.2, 0.62)], "bright steel", 16)
def bell(name, x, p, R, m):
    """one insulator: an iron cap, a skirt of porcelain with two ribs inside, open to the front"""
    c = 0.95 + 0.17 * R
    lathe("cap " + name, [(x, c * 0.72), (x + 0.14 * p, c), (x + 0.52 * p, c * 1.08)] if LO else [(x, c * 0.72), (x + 0.14 * p, c), (x + 0.44 * p, c * 1.02), (x + 0.5 * p, c * 1.12), (x + 0.56 * p, c * 1.1)], "zinc", 18, angle=40)
    F = [(0.46, c * 1.02), (0.50, 0.46 * R + 0.42), (0.60, 0.76 * R), (0.76, 0.95 * R), (0.86, R), (0.96, 0.985 * R), (0.95, 0.90 * R), (0.78, 0.76 * R), (0.94, 0.68 * R), (0.92, 0.62 * R), (0.78, 0.5 * R), (0.86, 0.6)]
    if LO: F = [(0.46, c * 1.02), (0.51, 0.46 * R + 0.42), (0.66, 0.84 * R), (0.86, R), (0.96, 0.97 * R), (0.79, 0.76 * R), (0.93, 0.65 * R), (0.80, 0.6)]
    lathe("bell " + name, [(x + a * p, b) for a, b in F], m, 36 if R > 2.5 or not LO else 30, angle=75 if LO else 50)
def string(name, x, k, p, R, m):
    for i in range(k): bell("%s%d" % (name, i), x + i * p, p, R - 0.09 * i, m)
    e = x + k * p; c = 0.72 + 0.1 * R
    lathe("end " + name, [(e - 0.3 * p, c * 0.8), (e + 0.25, c * 0.8), (e + 0.32, c), (e + 0.95, c), (e + 1.1, 0.75), (e + 1.6, 0.72)], "zinc", 16, angle=40)
    return e
string("a", 41.6, 4, 3.1, 3.85, "porcelain"); string("b", 60.0, 3, 2.7, 2.95, "brown glaze"); string("c", 73.4, 2, 2.2, 2.15, "porcelain")

# ---- the muzzle: a spark gap in glass, a needle, a corona ring --------------------------------------------------------------------------------
lathe("gap cap back", [(79.2, 0.75), (79.3, 0.95), (79.9, 0.95), (80.0, 0.8)], "brass", 16); lathe("gap cap front", [(81.6, 0.8), (81.7, 0.95), (82.3, 0.95), (82.5, 0.7), (82.9, 0.55)], "brass", 16)
lathe("gap glass", [(79.9, 0.74), (81.7, 0.74)], "gap glass", 16)
lathe("needle", [(82.4, 0.44), (84.5, 0.40), (88.5, 0.27), (91.3, 0.12), (92.0, 0.0)], "needle", 12, angle=60)
hoop("corona ring", (85.6, 0, AX), (1, 0, 0), 2.05, 0.24, "copper", 32, 9)
for k in range(3):
    a = math.radians(90 + 120 * k); u = Vector((0, math.cos(a), math.sin(a)))
    tube("corona spoke %d" % k, spline([Vector((82.0, 0, AX)) + u * 0.8, Vector((83.2, 0, AX)) + u * 1.35, Vector((85.5, 0, AX)) + u * 2.0], 3), 0.12, "copper", 6)

# ---- the scope: a brass telescope with a camera's lens in front, held by hose clamps on porcelain --------------------------------------------
SZ = 16.0; S = (0, 0, SZ)
SS = 38
lathe("eyecup", [(-4.3, 1.42), (-5.4, 1.78), (-6.75, 2.14), (-6.85, 2.03), (-5.6, 1.45), (-5.2, 1.25)] if LO else [(-4.3, 1.42), (-4.9, 1.62), (-6.0, 1.98), (-6.7, 2.14), (-6.85, 2.05), (-6.6, 1.85), (-5.6, 1.45), (-5.2, 1.34), (-5.2, 1.1)], "tyre rubber", SS, S, angle=60)
lathe("eye lens", [(-5.05, 1.36), (-5.2, 0.9), (-5.28, 0.45), (-5.3, 0)], "lens", SS, S, angle=80)
lathe("scope draw", [(-4.6, 1.3), (0.4, 1.3)], "brass", SS, S)
lathe("scope collar", [(0.0, 1.35), (0.05, 1.82), (0.25, 1.92), (0.8, 1.92), (1.0, 1.78)], "brass", SS, S)
lathe("scope tube", [(0.9, 1.7), (15.4, 1.7)], "brass", SS, S)
lathe("scope wrap", [(5.6, 1.72), (5.65, 1.86), (10.95, 1.86), (11.0, 1.72)], "leather", SS, S)
lathe("lens mount", [(14.6, 1.8), (14.7, 2.1), (15.6, 2.1), (15.8, 2.3), (16.4, 2.3)], "gunmetal", SS, S)
lathe("focus ring", [(16.3, 2.3), (16.4, 2.52), (18.9, 2.52), (19.0, 2.3)], "focus ring", SS, S)
lathe("lens scale", [(18.9, 2.28), (20.3, 2.28)], "brass", SS, S)
lathe("lens front", [(20.2, 2.3), (20.4, 2.55), (23.3, 2.72), (23.4, 2.45), (21.9, 2.15)] if LO else [(20.2, 2.3), (20.4, 2.55), (23.2, 2.72), (23.4, 2.62), (23.3, 2.42), (21.9, 2.25), (21.9, 2.0)], "gunmetal", SS, S)
lathe("lens glass", [(21.8, 2.3), (22.2, 1.7), (22.45, 0.9), (22.52, 0)], "lens", SS, S, angle=80)
for n_, x, z0 in (("back", 3.2, 12.15), ("front", 13.4, 13.3)):
    h = SZ - 1.75 - z0
    lathe("standoff " + n_, [(0, 0.95), (h * .12, 1.0), (h * .3, 1.0), (h * .36, 0.72), (h * .46, 0.72), (h * .52, 0.95), (h * .7, 0.95), (h * .76, 0.68), (h, 0.68)] if h > 1.6 else [(0, 1.1), (h * .5, 1.1), (h * .7, .8), (h, .8)], "brown glaze" if h > 1.6 else "steel", 18, (x, 0, z0), Matrix.Rotation(math.radians(-90), 3, "Y"), angle=40)
    plate("saddle " + n_, [(x - 1.1, SZ - 1.95), (x + 1.1, SZ - 1.95), (x + 1.1, SZ - 1.5), (x - 1.1, SZ - 1.5)], -0.95, 0.95, "copper", 0.07, 1)
    clamp("scope clamp " + n_, x, SZ, 1.76, 0.95, -1, up=55)
lathe("scope knob", [(0, 0.55), (0.45, 0.55), (0.5, 0.85), (0.62, 0.92), (1.15, 0.92), (1.25, 0.82), (1.25, 0)], "brass", 20, (12.4 - 4.2, 0, SZ + 1.6), Matrix.Rotation(math.radians(-90), 3, "Y"), angle=30)

# ---- cables ---------------------------------------------------------------------------------------------------------------------------------
a = Vector((26.2, -1.9, 11.9)); d = Vector((0.62, -0.62, 0.48)).normalized()                                       # the way out of the transformer: a small bushing
lathe("bushing foot", [(-0.3, 1.0), (0.35, 1.0), (0.45, 0.85)], "steel", 16, a, Q(d))
lathe("bushing", [(0.35, 0.72), (0.5, 0.8), (0.75, 1.22), (0.95, 1.22), (1.15, 0.72), (1.35, 0.7), (1.6, 1.1), (1.8, 1.1), (2.0, 0.64), (2.4, 0.6)], "porcelain", 18, a, Q(d), angle=45)
b = a + d * 2.3
P = spline([b + d * 0.2, b + d * 1.4 + Vector((0.5, 0, 0)), (32.2, -4.35, 14.3), (35.4, -3.9, 13.3), (38.3, -2.75, 11.4), (40.2, -1.75, 10.1)], 7)
tube("cable", P, 0.5, "cloth cable", 14)
ferrule("cable end back", b - d * 0.1, b + d * 1.5, 0.66, seg=16); e = (P[-1] - P[-4]).normalized(); ferrule("cable end front", P[-1] + e * 0.7, P[-1] - e * 0.9, 0.66, seg=16)
lathe("cable lug", [(40.2, 1.0), (40.3, 1.5), (41.2, 1.5), (41.35, 1.3), (41.35, 0.9)], "copper", 20); plate("cable tongue", [(40.25, 9.1), (41.25, 9.1), (41.25, 10.7), (40.25, 10.7)], -2.0, -0.8, "copper", 0.1, 1)
for t in (0.42, 0.72):
    k = int(t * (len(P) - 1)); ferrule("cable tape %d" % k, P[k], P[k] + (P[k + 1] - P[k]).normalized() * 1.1, 0.58, "black tape", 16)
P = spline([(0.9, 1.75, 7.35), (1.5, 1.95, 6.95), (3.2, 1.68, 6.75), (6.2, 1.66, 6.35), (9.4, 1.7, 6.6), (11.2, 2.12, 7.3), (12.2, 2.2, 7.6)], 5); tube("red wire", P, 0.14, "red wire", 8)
P = spline([(-0.1, 1.75, 7.3), (0.7, 1.95, 6.6), (3.0, 1.65, 6.35), (6.4, 1.65, 5.95), (9.6, 1.7, 6.05), (11.2, 2.12, 6.2), (12.2, 2.2, 6.35)], 5); tube("black wire", P, 0.14, "black wire", 8)
P = spline([(3.2, -2.0, 9.0), (4.6, -2.1, 8.05), (7.2, -1.75, 7.6), (9.6, -1.75, 7.9), (11.2, -2.12, 8.5), (12.2, -2.2, 9.0)], 5)
for i, (y, z) in enumerate(((2.0, 7.65), (2.0, 6.35), (-2.0, 9.05))): lathe("terminal %d" % i, [(0, 0.42), (0.14, 0.4), (0.5, 0.24)] if LO else [(0, 0.42), (0.12, 0.42), (0.16, 0.3), (0.42, 0.3), (0.5, 0.2), (0.5, 0)], "brass", 12, (12.35, y, z), Y(1 if y > 0 else -1), angle=30)
tube("switch wire", P, 0.17, "red wire", 8)

# ---- the bipod: wire, folded under the string ------------------------------------------------------------------------------------------------
lathe("bipod collar", [(56.6, 0.62), (56.65, 1.05), (58.3, 1.05), (58.35, 0.62)], "gunmetal", 18)
plate("bipod lug", [(56.8, 7.0), (58.1, 7.0), (58.1, 8.3), (56.8, 8.3)], -0.55, 0.55, "gunmetal", 0.1, 1)
for s in (1, -1):
    bolt("bipod pin %d" % s, (57.45, 0.5 * s, 7.5), 0.42, 0.3, "steel", s)
    P = spline([(57.45, 0.95 * s, 7.45), (58.9, 1.15 * s, 6.4), (60.5, 1.3 * s, 5.75), (69.5, 1.3 * s, 6.05), (75.6, 1.0 * s, 6.55)], 4 if LO else 6); tube("bipod leg %d" % s, P, 0.2, "steel", 7)
    ferrule("bipod foot %d" % s, P[-1] + Vector((0.4, 0, 0)), P[-1] - Vector((1.3, 0, 0.09)), 0.36, "tyre rubber", 10)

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
grip("grip tape", -4.75, 4.55, 33 if LO else 96, tape, "black tape", 50, few(32))
bm = bmesh.new()                                                                          # the copper strip down its back, where the hand charges it
R = []
N_ = 8 if LO else 24
for i in range(N_ + 1):
    z = -3.9 + 8.3 * i / N_; S = section(z, 0.0, 40); o = []
    for k in (17, 18, 20, 22, 23) if LO else (17, 18, 19, 20, 21, 22, 23): o.append(S[k] + (S[k] - Vector((0.235 * z, 0, z))).normalized() * 0.27)
    for k in (23, 20, 17) if LO else (23, 22, 21, 20, 19, 18, 17): o.append(S[k] + (S[k] - Vector((0.235 * z, 0, z))).normalized() * 0.05)
    R.append(o)
rings(bm, R); add("grip contact", bm, "copper", 40)
for z in (-3.4, 0.2, 3.9):
    lathe("contact rivet %s" % z, [(0, 0.24), (0.08, 0.23), (0.15, 0.14), (0.17, 0)], "brass", 12, (section(z, 0.25, 40)[20].x + 0.02, 0, z), Matrix.Rotation(math.pi, 3, "Y"), angle=70)
for s in (1, -1):
    lathe("grip button %d" % s, [(0, 0.62), (0.13, 0.59), (0.2, 0.44), (0.17, 0)] if LO else [(0, 0.62), (0.12, 0.60), (0.2, 0.46), (0.2, 0.2), (0.15, 0)], "copper", 20, (1.0, 1.44 * s, 3.55), Y(s))
def cap(k, z): return 0.12 + (0.14 if z > -5.9 else 0.0)
bm = bmesh.new(); rings(bm, [section(a, b, 16 if LO else 28) for a, b in ((-4.95, 0.02), (-4.95, 0.20), (-5.1, 0.26), (-5.75, 0.30), (-6.0, 0.22), (-6.12, 0.02))]); add("butt cap", bm, "steel", 30)
bm = bmesh.new(); n = 12 if LO else 22; J_ = 5 if LO else 8; R = [[Vector((-1.55 + (0.62 + 0.115 * math.cos(b)) * math.cos(a), 0.115 * math.sin(b), -6.45 + (0.62 + 0.115 * math.cos(b)) * math.sin(a))) for b in [2 * math.pi * j / J_ for j in range(J_)]] for a in [2 * math.pi * i / n for i in range(n)]]
rings(bm, R, closed=True); add("lanyard ring", bm, "steel", 60)
grip("grip collar", 4.3, 4.95, 2, 0.14, "gunmetal", 30)

# ---- the second handle: the same shape, for his other hand ---------------------------------------------------------------------------------
FORE = Vector((33.0, 0, -1.0)); n0 = len(COL.objects)
W = 1.3
def strap(k, z):                                                                          # a leather belt wound round it
    f = ((z + 4.9) / W - k) % 1.0
    return 0.05 + 0.10 * min(1, f * 5) * min(1, (1 - f) * 9) + 0.02 * f
grip("fore core", -5.6, 5.0, 8, -0.06, "bakelite")
grip("fore wrap", -4.75, 4.55, 15 if LO else 72, strap, "leather", 50, few(32))
bm = bmesh.new(); rings(bm, [section(a, b, 16 if LO else 28) for a, b in ((-4.95, 0.02), (-4.95, 0.20), (-5.1, 0.26), (-5.75, 0.30), (-6.0, 0.22), (-6.12, 0.02))]); add("fore cap", bm, "zinc", 30)
grip("fore collar", 4.4, 5.75, 1 if LO else 2, 0.22, "gunmetal", 30)
for s in (1, -1): lathe("fore button %d" % s, [(0, 0.62), (0.13, 0.59), (0.2, 0.44), (0.17, 0)] if LO else [(0, 0.62), (0.12, 0.60), (0.2, 0.46), (0.2, 0.2), (0.15, 0)], "copper", 20, (1.0, 1.44 * s, 3.55), Y(s))
for o in list(COL.objects)[n0:]: o.data.transform(Matrix.Translation(FORE))

WEIGHT = (("name", 1.7), ("side plate -1", 1.45), ("switch", 1.6), ("tag", 1.5), ("pole tag", 1.5), ("lamp", 1.6), ("eye", 1.5), ("scope draw", 1.35), ("scope", 1.25), ("lens g", 1.2), ("glass cap", 1.0), ("glass", 1.45), ("coil", 1.1), ("meter", 1.45), ("warning", 1.4),
          ("breech", 1.2), ("log", 1.2), ("butt", .85), ("fore", .8), ("grip", 1.05), ("block", .8), ("sleeve", .8), ("bell a", .72), ("bell", .8), ("cap ", .7), ("end ", .7), ("bipod", .6), ("needle", 1.1), ("gap glass", 1.4), ("brace", .7), ("core lip", 1.2), ("core bottom", .6), ("core", 1.0), ("rod", .8))
for o in COL.objects:
    n = o.name; w = next((v for k, v in WEIGHT if n.startswith(k)), 1.0); m = 1 if n == "trigger" else 2 if n in ("switch blade", "switch ferrule", "switch handle") else 0
    a = o.data.attributes.new("room", "FLOAT", "FACE"); a.data.foreach_set("value", [w] * len(o.data.polygons)); a = o.data.attributes.new("moves", "INT", "FACE"); a.data.foreach_set("value", [m] * len(o.data.polygons))
tri = sum(sum(len(p.vertices) - 2 for p in o.data.polygons) for o in COL.objects)
print("PARTS", len(COL.objects), "TRIANGLES", tri)
bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(OUT), check_existing=False)
