# "ColeRay": an X-ray tube, a car's headlight and a fan, made into a ray pistol; modelled from zero by this script. Nothing is loaded: no other model, picture, font or game file.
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
COL = bpy.data.collections.new("ColeRay - parts"); SC.collection.children.link(COL)
AX = 9.5                                    # the tube's and the dish's height
MAT = {}


def mat(name):
    if name not in MAT:
        MAT[name] = bpy.data.materials.new(name)
    return MAT[name]


def own(me):
    a = me.attributes.new("part", "FLOAT", "FACE"); x = (len(COL.objects) * 0.6180339) % 1.0
    a.data.foreach_set("value", [x] * len(me.polygons))


def add(name, bm, material, angle=35, smooth=True, inside=False):
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    if all(len(e.link_faces) == 2 for e in bm.edges) and bm.calc_volume(signed=True) < 0: bmesh.ops.reverse_faces(bm, faces=bm.faces)
    if inside: bmesh.ops.reverse_faces(bm, faces=bm.faces)          # seen from within: only its far wall shows, and what stands in it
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


def lathe(name, prof, material, seg=32, at=(0, 0, AX), turn=None, phase=0.0, angle=35, wave=None, inside=False, caps=True):
    """profile [(x, r)] turned about x, moved to `at`; r = 0 closes an end"""
    bm = bmesh.new(); R = []; seg = few(seg, 6)
    for x, r in prof:
        R.append([Vector((x, (r * (wave(k / seg, x) if wave else 1)) * math.cos(phase + 2 * math.pi * k / seg),
                          (r * (wave(k / seg, x) if wave else 1)) * math.sin(phase + 2 * math.pi * k / seg))) for k in range(seg)])
    rings(bm, R, caps=caps)
    M = Matrix.Translation(Vector(at)) @ (turn.to_4x4() if turn else Matrix.Identity(4)); bm.transform(M)
    return add(name, bm, material, angle, inside=inside)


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


def bar(name, P, w, h, material, corner=0.3, n=2, angle=30, square=False):
    """a flat or square bar along a line in the side view: w(t) half its width (y), h(t) half its height"""
    bm = bmesh.new(); R = []; n = 1 if LO else n
    for i, (p, (t, u, v)) in enumerate(zip(P, frames(P))):
        s = i / (len(P) - 1); a, b = w(s), h(s); c = min(a, b) * corner * 2 * 0.5; ring = []
        for sx, sy, a0 in ((1, 1, 0), (-1, 1, 90), (-1, -1, 180), (1, -1, 270)):
            if LO and square: ring.append(p + u * sx * a + v * sy * b); continue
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


import random
rnd = random.Random(11)
polar = lambda r, deg: (r * math.cos(math.radians(deg)), AX + r * math.sin(math.radians(deg)))          # (y, z) at an angle round the tube: 90 = up, 0 = the gun's left


def spin(ob, deg):
    """turn a part round the tube's axis (made at the top, 90)"""
    ob.data.transform(Matrix.Translation((0, 0, AX)) @ Matrix.Rotation(math.radians(deg - 90), 4, "X") @ Matrix.Translation((0, 0, -AX))); return ob


def weld(name, a, b, r=0.13, n=11):
    a, b = Vector(a), Vector(b); P = [a.lerp(b, i / (n * 3)) for i in range(n * 3 + 1)] if not LO else [a.lerp(b, i / n) for i in range(n + 1)]
    return tube(name, P, r, "weld", 7, radius=lambda t: 0.72 + 0.34 * abs(math.sin(t * n * math.pi)))


# ---- the frame: a welded box over the handle, a beam under the tube, two end plates cut with the angle grinder, four rods --------------------
back = [(1.95, 4.6), (1.95, 13.35), (1.0, 13.9), (-2.2, 13.6), (-3.5, 12.85), (-4.25, 11.6), (-4.25, 7.3), (-3.75, 6.1), (-2.9, 5.35), (-2.0, 4.6)]
plate("frame box", back, -1.9, 1.9, "gunmetal", 0.25, 3)
plate("frame beam", [(1.5, 4.6), (19.4, 4.6), (20.3, 5.5), (1.5, 5.5)], -0.85, 0.85, "gunmetal", 0.13)
for n, x0 in (("rear", 1.9), ("front", 18.7)):
    lathe("end plate " + n, [(x0, 0.9), (x0, 5.0), (x0 + 0.12, 5.13), (x0 + 0.6, 5.13), (x0 + 0.72, 5.0), (x0 + 0.72, 0.9)], "plate steel", 8 if not LO else 16, phase=math.radians(22.5), angle=20)
for i, a in enumerate((45, 135, 225, 315)):
    y, z = polar(4.22, a)
    lathe("cage rod %d" % a, [(2.5, 0.21), (18.8, 0.21)], "steel", 12, (0, y, z), phase=0.4 + i)
    lathe("cage nut %d" % a, [(2.6, 0.45), (3.0, 0.45), (3.08, 0.36), (3.08, 0.2)], "brass", 12 if LO else 6, (0, y, z), phase=0.3 + i, angle=20)
    lathe("cage nut front %d" % a, [(18.22, 0.2), (18.22, 0.36), (18.3, 0.45), (18.72, 0.45)], "brass", 12 if LO else 6, (0, y, z), phase=0.8 + i, angle=20)
    lathe("cage bolt %d" % a, [(19.4, 0.42), (19.7, 0.42), (19.78, 0.33), (19.78, 0)], "steel", 12 if LO else 6, (0, y, z), phase=0.1 + i, angle=20)
for s in (1, -1):
    weld("weld box %d" % s, (1.93, 1.88 * s, 5.4), (1.93, 1.88 * s, 6.6), n=6)
    weld("weld beam %d" % s, (2.62, 0.86 * s, 5.35), (5.2, 0.86 * s, 5.5), n=9)
    weld("weld front %d" % s, (18.68, 0.8 * s, 5.45), (17.0, 0.86 * s, 5.45), n=6)

# ---- the motor behind it: a bell of sheet steel with a window, and the fan in the open --------------------------------------------------------
lathe("motor bell", [(-2.95, 1.5), (-2.95, 2.5), (-3.3, 3.2), (-3.85, 3.62), (-4.75, 3.78), (-4.95, 3.7), (-4.95, 3.4), (-4.72, 3.3)], "steel", 40, angle=30, caps=False)
lathe("motor band", [(-4.5, 3.7), (-4.5, 3.9), (-4.05, 3.9), (-4.05, 3.62)], "copper", 40, angle=30)
lathe("motor window", [(-4.72, 3.32), (-4.72, 1.0), (-4.74, 0.0)], "window", 32)
lathe("motor boss", [(-4.98, 0.5), (-4.9, 0.95), (-4.7, 1.05)], "brass", 16)
BL, RT = 6, 3.12
for i in range(BL):
    bm = bmesh.new(); R = []; m = 3 if LO else 7; a0 = 2 * math.pi * i / BL + 0.2
    for k in range(m + 1):
        t = k / m; r = 0.55 + (RT - 0.55) * t; c = 0.55 + 0.75 * t ** 0.8; p = math.radians(56 - 24 * t); th = 0.055
        a = a0 + 0.22 * t * t; o = Vector((-6.0, r * math.cos(a), AX + r * math.sin(a))); T = Vector((0, -math.sin(a), math.cos(a))); X = Vector((1, 0, 0))
        d = T * math.cos(p) + X * math.sin(p); q = d.cross(Vector((0, math.cos(a), math.sin(a))))
        R.append([o + d * c + q * th, o - d * c + q * th, o - d * c - q * th, o + d * c - q * th])
    rings(bm, R); add("rotor blade %d" % i, bm, "blade", 40)
    if i % 2 == 0:                                                                                      # what makes it heavy: copper slugs bolted on
        r, a = 2.45, a0 + 0.16; y, z = r * math.cos(a), AX + r * math.sin(a)
        lathe("rotor weight %d" % i, [(-0.62, 0.0), (-0.62, 0.34), (-0.54, 0.42), (0.42, 0.42), (0.5, 0.34), (0.5, 0.0)], "copper", 14, (-6.0, y, z), angle=30)
lathe("rotor hub", [(-7.0, 0), (-6.97, 0.3), (-6.78, 0.52), (-6.55, 0.62), (-6.5, 0.86), (-5.55, 0.9), (-5.4, 0.7), (-5.08, 0.45), (-5.08, 0)], "brass", 20, angle=30)
a = 0.2 + 2 * math.pi * 3 / BL + 0.17; r = 2.55                                                          # and a nut, to balance it: he had only one that fitted
lathe("rotor odd nut", [(-0.5, 0.16), (-0.5, 0.34), (-0.1, 0.34), (-0.1, 0.16)], "steel", 12 if LO else 6, (-5.95, r * math.cos(a), AX + r * math.sin(a)), angle=20)

# ---- lead sheets and signs on the box ------------------------------------------------------------------------------------------------------
lead = [(1.7, 4.95), (1.72, 12.8), (0.9, 13.35), (-2.1, 13.1), (-3.05, 12.5), (-3.35, 11.5), (-3.3, 9.0), (-3.42, 7.2), (-3.0, 6.05), (-2.1, 4.98)]
for s in (1, -1):
    plate("lead sheet %d" % s, lead, 1.86 * s, 2.1 * s, "lead", 0.1, 2)
sign = [(1.42, 7.35), (1.5, 12.35), (1.1, 12.7), (-2.05, 12.62), (-2.5, 12.1), (-2.58, 7.7), (-2.2, 7.3)]
plate("sign", sign, -2.08, -2.2, "yellow paint", 0.05, 1)
for i, (x, z) in enumerate(((1.08, 7.7), (1.13, 12.32), (-2.1, 12.22), (-2.2, 7.68))): bolt("sign bolt %d" % i, (x, -2.18, z), 0.21, 0.16, "steel", -1, turn=0.4 + i)
P_ = [(1.55, 5.15), (1.57, 6.98), (-3.1, 7.02), (-3.2, 6.1), (-2.35, 5.17)]
plate("name plate", P_, -2.08, -2.2, "enamel", 0.05, 1)
for i, (x, z) in enumerate(((1.38, 6.82), (1.38, 5.32))): lathe("name nail %d" % i, [(0, 0.13), (0.06, 0.12), (0.1, 0)], "brass", 10, (x, -2.19, z), Y(-1), angle=70)
def flat(name, polys, y, side, material, h=0.035):
    bm = bmesh.new()
    for p in polys:
        if LO:                                                    # for games only what is seen: the face
            f = bm.faces.new([bm.verts.new((x, (y + h) * side, z)) for x, z in p]); f.normal_update()
            if f.normal.y * side < 0: f.normal_flip()
            continue
        a = [bm.verts.new((x, y * side, z)) for x, z in p]; b = [bm.verts.new((x, (y + h) * side, z)) for x, z in p]
        n = len(p); bm.faces.new(a); bm.faces.new(b)
        for k in range(n): bm.faces.new((a[k], a[(k + 1) % n], b[(k + 1) % n], b[k]))
    if not LO: return add(name, bm, material, 30, smooth=False)
    me = bpy.data.meshes.new(name); bm.to_mesh(me); bm.free(); me.materials.append(mat(material)); COL.objects.link(bpy.data.objects.new(name, me)); own(me)
L = {"S": [(1, .95, .3, 1, 0, .75, .15, .55, .85, .42, 1, .2, .7, 0, 0, .08)], "H": [(0, 0, 0.05, 1), (1, 0, .95, 1), (0, .5, 1, .55)], "O": [(.5, 0, 0, .3, .05, .75, .5, 1, .95, .7, 1, .3, .5, 0)],
     "R": [(0, 0, .05, 1, .8, .95, .9, .65, .1, .5, 1, 0)], "T": [(.5, 0, .5, 1), (0, .95, 1, 1)], "F": [(0, 0, .05, 1, 1, .97), (0, .5, .75, .53)], "U": [(0, 1, .05, .2, .5, 0, .95, .2, 1, 1)],
     "E": [(1, 0, 0, .03, .05, 1, 1, .97), (0, .5, .8, .52)]}

L.update({"C": [(1, .82, .6, 1, .1, .75, 0, .3, .4, 0, 1, .14)], "L": [(.05, 1, 0, 0, 1, .06)], "A": [(0, 0, .45, 1, 1, 0), (.2, .36, .82, .33)], "Y": [(0, 1, .5, .5, 1, 1), (.5, .5, .47, 0)], "X": [(0, 0, 1, 1), (0, 1, 1, 0)]})


def letters(name, text, x0, z0, w, h, gap, y, side, thick=0.07, material="black mark"):
    """strokes of a brush, a little thicker than Short Fuse's scratches"""
    bm = bmesh.new()
    for i, c in enumerate(text):
        for st in L[c]:
            q = [Vector((x0 + (i * (w + gap) + st[k] * w) * (1 if side < 0 else -1), z0 + st[k + 1] * h)) for k in range(0, len(st), 2)]
            for a, b in zip(q, q[1:]):
                d = (b - a).normalized() * thick; n = Vector((-d.y, d.x)); p = [a - d * .7 + n, b + d * .7 + n * .9, b + d * .7 - n * .9, a - d * .7 - n]
                v = [bm.verts.new((s.x, y * side, s.y)) for s in p]; bm.faces.new(v if side > 0 else v[::-1])
    me = bpy.data.meshes.new(name); bm.to_mesh(me); bm.free(); me.materials.append(mat(material)); COL.objects.link(bpy.data.objects.new(name, me)); own(me)


letters("name printed", "RAY", -0.72, 5.53, 0.56, 1.1, 0.19, 2.206, -1, 0.09)                                 # an X-ray machine's plate ...
bm = bmesh.new(); R = []                                                                                # ... with a strip of tape over its X, and his name on it (the X is up on the sign now)
for i in range(5):
    x = -3.3 + 2.33 * i / 4; z = 6.05 + 0.035 * i; y = 2.225 + 0.02 * math.sin(i * 2.1); w = 0.42 + 0.012 * math.sin(i * 3)
    R.append([Vector((x + 0.05 * (i in (0, 4)), -y, z + w)), Vector((x, -y, z - w)), Vector((x, -y + 0.05, z - w)), Vector((x, -y + 0.05, z + w))])
rings(bm, R); add("name tape", bm, "paper tape", 30, smooth=False)
letters("name written", "COLE", -3.14, 5.8, 0.42, 0.6, 0.12, 2.262, -1, 0.068)


def bone(cx, cz, half, deg, w=0.24):
    """a dog's bone as an outline"""
    o = []; k = 7 if LO else 9
    for e in (1, -1):
        for j, (a, b) in ((1, (205, -48)), (-1, (48, -205))):
            for i in range(k + 1):
                g = math.radians(a + (b - a) * i / k); o.append((e * (half + 0.33 * math.cos(g)), e * (j * 0.27 + 0.33 * math.sin(g))))
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg)); return [(cx + x * c - z * s, cz + x * s + z * c) for x, z in o]


for i, g in enumerate((47, -45)): flat("sign bone %d" % i, [bone(-0.53, 10.0, 1.5, g)], 2.2 + 0.012 * i, -1, "black mark", 0.03)
for i, g in enumerate((90, 0, 180, 270)):                                                               # and what comes out of it: a flash between the bones, four times
    c, s = math.cos(math.radians(g)), math.sin(math.radians(g)); q = [(0.62, -0.03), (1.18, 0.27), (1.06, 0.05), (1.62, 0.04), (1.02, -0.24), (1.12, -0.05)]
    flat("sign flash %d" % i, [[(-0.53 + (x * c - z * s) * 1.0, 10.0 + (x * s + z * c) * 1.18) for x, z in q[:3] + q[5:]], [(-0.53 + (x * c - z * s) * 1.0, 10.0 + (x * s + z * c) * 1.18) for x, z in q[2:]]], 2.2, -1, "black mark", 0.03)

for i, (x, z) in enumerate(((1.3, 5.4), (1.32, 12.45), (-2.0, 12.6), (-2.75, 11.4))): bolt("sheet bolt %d" % i, (x, 2.08, z), 0.23, 0.16, "steel", 1, turn=0.4 + i)
L["#"] = [(0, .05, .04, 1), (.22, 0, .25, .97), (.45, .04, .47, 1), (.68, 0, .7, .95), (-.12, .2, .86, .8)]                       # how many it was good for, scratched into the lead
letters("tally 1", "##", 1.45, 7.55, 0.62, 0.62, 0.2, 2.106, 1, 0.03, "scratched")
# left: the gas valve he turns, a gauge, a pipe to the front
V0 = (-1.0, 2.1, 10.75)
lathe("valve foot", [(0, 0.72), (0.22, 0.72), (0.3, 0.55), (0.75, 0.5), (0.82, 0.34), (1.05, 0.3), (1.05, 0)], "brass", 18, V0, Y(1), angle=30)
bm = bmesh.new(); n = 48 if not LO else 24; w = lambda a: 1.5 + 0.055 * math.cos(8 * a)
rings(bm, [[Vector((V0[0] + (w(a) + 0.21 * math.cos(b)) * math.cos(a), 3.52 + 0.19 * math.sin(b), V0[2] + (w(a) + 0.21 * math.cos(b)) * math.sin(a))) for b in [2 * math.pi * j / few(12) for j in range(few(12))]] for a in [2 * math.pi * i / n for i in range(n)]], closed=True); add("wheel rim", bm, "red enamel", 60)
for i in range(3):
    a = 2 * math.pi * i / 3 + 0.5; d = Vector((math.cos(a), 0, math.sin(a))); bar("wheel spoke %d" % i, [Vector((V0[0], 3.4, V0[2])) + d * 0.2, Vector((V0[0], 3.45, V0[2])) + d * 0.8, Vector((V0[0], 3.52, V0[2])) + d * 1.45], lambda t: 0.09, lambda t: 0.2 - 0.05 * t, "red enamel", 0.4, 2)
lathe("wheel hub", [(1.08, 0), (1.08, 0.4), (1.5, 0.4), (1.55, 0.24), (1.75, 0.24), (1.78, 0)], "red enamel", 14, V0, Y(1), angle=30)
a = 0.5 + 2 * math.pi / 3; lathe("wheel knob", [(1.45, 0.16), (1.72, 0.16), (1.8, 0.3), (2.35, 0.34), (2.5, 0.2), (2.5, 0)], "copper", 12, (V0[0] + 1.5 * math.cos(a), V0[1], V0[2] + 1.5 * math.sin(a)), Y(1), angle=40)
c = (-1.0, 2.45, 6.95); R = Y(1); k = 0.76
tube("valve pipe", [Vector((-1.0, 2.5, 10.3)), Vector((-1.0, 2.5, 7.0))], 0.2, "copper", 10)
lathe("gauge case", [(-0.3, 1.0), (0, 1.42 * k), (0.42, 1.42 * k), (0.52, 1.34 * k), (0.52, 1.16 * k), (0.4, 1.12 * k), (0.4, 0)], "brass", 28, c, R)
lathe("gauge face", [(0.38, 1.14 * k), (0.41, 1.14 * k), (0.41, 0)], "gauge face", 24, c, R)
P = []
for i in range(9):
    a = math.radians(205 - i * 28.75); u, v = Vector((math.cos(a), math.sin(a))), Vector((-math.sin(a), math.cos(a))); r0 = 0.70 if i % 2 == 0 else 0.82; w = 0.045 if i % 2 else 0.065
    P.append([tuple(Vector((c[0], c[2])) + (u * r + v * q) * k) for r, q in ((r0, -w), (0.98, -w), (0.98, w), (r0, w))])
flat("gauge ticks", P[3:], c[1] + 0.41, 1, "black mark", 0.012); flat("gauge red ticks", P[:3], c[1] + 0.41, 1, "red paint", 0.012)
a = math.radians(168); u, v = Vector((math.cos(a), math.sin(a))), Vector((-math.sin(a), math.cos(a)))
flat("gauge needle", [[tuple(Vector((c[0], c[2])) + (u * r + v * q) * k) for r, q in ((-0.25, -0.07), (0.92, -0.02), (0.92, 0.02), (-0.25, 0.07))]], c[1] + 0.43, 1, "red paint", 0.02)
lathe("gauge pin", [(0.41, 0.12), (0.5, 0.11), (0.52, 0)], "brass", 10, c, R)
Q = lambda x, r, a: (x, *polar(r, a))
P = spline([(-0.2, 2.5, 6.85), (0.7, 2.6, 6.75), (1.7, 3.1, 6.5), (2.7, 3.35, 6.4), (3.4, 3.5, 6.35), Q(4.5, 4.98, 319), Q(6.6, 4.93, 318), Q(11.0, 4.98, 318), Q(15.0, 4.93, 318), Q(16.9, 4.98, 319), (18.0, 3.42, 6.4), (18.9, 3.36, 6.4)], 3)
tube("gas pipe", P, 0.2, "copper", 10)
for x0, x1 in ((2.6, 3.05), (18.25, 18.72)): lathe("pipe nut %s" % x0, [(x0, 0.24), (x0, 0.4), (x1, 0.4), (x1, 0.24)], "brass", 12 if LO else 6, (0, 3.36, 6.4), angle=20)


def saddle(name, x, a0, a1, r0, r1):
    """a strip of tin bent over what it holds"""
    q = [polar(r, a) for a, r in ((a0, r0), (a0 * .82 + a1 * .18, r0 + 0.04), (a0 * .72 + a1 * .28, r1), (a0 * .28 + a1 * .72, r1), (a0 * .18 + a1 * .82, r0 + 0.04), (a1, r0))]
    bar(name, [Vector((x, y, z)) for y, z in q], lambda t: 0.05, lambda t: 0.24, "steel", 0.2, 1, square=True)


for x in (6.6, 15.0): saddle("pipe clip %s" % x, x, 328, 308, 4.66, 5.2)

# ---- the tube: a glass bulb with two necks, the cathode's cup, the slanted copper anode, and the spark between them ---------------------------
BX, BR = 10.7, 3.75


def glass(grow=0.0, n=22):
    o = [(3.6, 1.3 + grow), (5.7, 1.3 + grow), (6.5, 1.38 + grow), (7.05, 1.62 + grow)]
    for i in range(n + 1):
        g = math.radians(150 - 120 * i / n); o.append((BX + (BR + grow) * math.cos(g), (BR + grow) * math.sin(g)))
    return o + [(2 * BX - x, r) for x, r in reversed(o[1:4])] + [(17.9, 1.3 + grow)]


lathe("tube glass", glass(0, 9 if LO else 24), "tube glass", 48 if not LO else 36, inside=True, angle=80)
if not LO: lathe("clear glass", glass(0.03, 30), "clear glass", 72, angle=80)
if LO:                                                                                                  # a game draws no clear glass: two window lights on it say where it is
    gl = lambda x, a, h=0.03: Vector((BX - (BR + h) * math.sin(math.radians(x)), (BR + h) * math.cos(math.radians(x)) * math.cos(math.radians(a)), AX + (BR + h) * math.cos(math.radians(x)) * math.sin(math.radians(a))))
    for n, mid, wide, half, lift in (("a", 60, 2.6, 34, 0), ("b", 120, 2.6, 34, 0), ("c", 50, 1.5, 12, 0), ("d", 130, 1.5, 12, 0)):       # crescents, along the gun, high on both shoulders
        bm = bmesh.new(); m = 6; V = [[bm.verts.new(gl(-half + 2 * half * i / m, mid + e * wide * max(.02, math.sin(math.pi * i / m)))) for e in (-1, 1)] for i in range(m + 1)]
        for i in range(m): bm.faces.new((V[i][0], V[i][1], V[i + 1][1], V[i + 1][0]))
        bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
        if sum((f.normal.dot(f.calc_center_median() - Vector((BX, 0, AX))) for f in bm.faces)) < 0: bmesh.ops.reverse_faces(bm, faces=bm.faces)
        me = bpy.data.meshes.new("glint " + n); bm.to_mesh(me); bm.free(); me.shade_smooth(); me.materials.append(mat("glint")); COL.objects.link(bpy.data.objects.new("glint " + n, me)); own(me)
lathe("tube cap rear", [(2.6, 1.8), (3.2, 1.8), (3.32, 1.62), (4.1, 1.55), (4.2, 1.42), (4.2, 1.25)], "brass", 26, angle=30)
lathe("tube cap front", [(17.1, 1.25), (17.1, 1.44), (17.2, 1.56), (18.0, 1.62), (18.1, 1.82), (18.75, 1.82)], "copper", 26, angle=30)
for n, x, d in (("rear", 2.62, 1), ("front", 18.7, -1)): lathe("insulator " + n, [(x, 2.75), (x + .22 * d, 2.8), (x + .36 * d, 2.62), (x + .4 * d, 2.3), (x + .62 * d, 2.2), (x + .72 * d, 2.05), (x + .72 * d, 1.6)], "porcelain", 28, angle=50)
lathe("cathode stem", [(4.0, 0.34), (7.4, 0.34)], "inner steel", 12)
lathe("cathode ring", [(5.2, 0.34), (5.2, 0.9), (5.45, 0.9), (5.45, 0.34)], "inner steel", 16, angle=30)
lathe("cathode cup", [(6.7, 0.34), (7.1, 1.05), (7.35, 1.26), (8.25, 1.36), (8.32, 1.24), (8.2, 0.96), (7.85, 0.7)], "inner steel", 22, angle=30)
lathe("filament", [(7.88, 0.72), (7.92, 0.35), (8.0, 0.0)], "arc", 14)
seg = few(24, 14); AXC = 12.75                                                                          # the anode's face leans back and looks up: he sees it glow
bm = bmesh.new(); ring = lambda x, r, lean=0.0: [Vector((x + lean * r * math.sin(2 * math.pi * i / seg), r * math.cos(2 * math.pi * i / seg), AX + r * math.sin(2 * math.pi * i / seg))) for i in range(seg)]
rings(bm, [ring(17.4, 0.7), ring(15.2, 0.7), ring(14.85, 0.95), ring(14.6, 1.34), ring(AXC + 0.1, 1.42, 0.85), ring(AXC, 1.32, 0.85)]); add("anode", bm, "inner copper", 35)
q = Vector((1, 0, 0)).rotation_difference(Vector((-1, 0, 0.85)).normalized()).to_matrix()
lathe("anode target", [(0.0, 0.74), (0.05, 0.7), (0.06, 0)], "arc", 16, (AXC, 0, AX), q, angle=60)


def jag(name, a, b, r, wild, n, seed, material="arc"):
    """a flash: each piece is broken in its middle, again and again, half as far each time"""
    g = random.Random(seed); P = [Vector(a), Vector(b)]
    for k in range(3 if LO else 5):
        w = wild * 0.55 ** k; Q = [P[0]]
        for p, q in zip(P, P[1:]): Q += [(p + q) / 2 + Vector((g.uniform(-.35, .35), g.uniform(-1, 1), g.uniform(-1, 1))) * w, q]
        P = Q
    return tube(name, P, r, material, 6, radius=lambda t: 1.0 - 0.45 * math.sin(3.1416 * t))


jag("spark 1", (7.95, 0.0, AX), (AXC - 0.05, 0.05, AX + 0.1), 0.11, 0.55, 8, 4)
jag("spark 2", (7.95, 0.35, AX + 0.2), (AXC + 0.2, -0.35, AX + 0.45), 0.055, 0.85, 8, 10)
jag("spark 3", (7.95, -0.35, AX - 0.2), (AXC - 0.35, 0.3, AX - 0.3), 0.055, 0.85, 8, 17)

# the lead trough under it: what keeps the rays off his fingers
bm = bmesh.new(); R = []; m = 9 if LO else 24; X = [4.0 + 13.6 * i / (5 if LO else 28) for i in range((5 if LO else 28) + 1)]
def beat(x, a): return 0.05 * math.sin(2.3 * x + 1.7 * a) + 0.045 * math.sin(3.9 * a - 1.1 * x + 1)
for i, x in enumerate(X):
    e = 58 + 2.5 * math.sin(x * 0.9) + (-7 if i == 0 else 0); A = [math.radians(270 - e + 2 * e * j / m) for j in range(m + 1)]
    R.append([Vector((x, (4.62 + beat(x, a)) * math.cos(a), AX + (4.62 + beat(x, a)) * math.sin(a))) for a in A] + [Vector((x, (4.46 + beat(x, a)) * math.cos(a), AX + (4.46 + beat(x, a)) * math.sin(a))) for a in A[::-1]])
rings(bm, R); add("lead trough", bm, "lead", 40)
for s in (1, -1):
    for i, x in enumerate((4.6, 10.8, 17.0)):
        y, z = polar(4.6, 270 + 51 * s); q = Vector((1, 0, 0)).rotation_difference(Vector((0, y, z - AX)).normalized()).to_matrix()
        lathe("trough rivet %d %d" % (s, i), [(0, 0.24), (0.1, 0.22), (0.18, 0.12), (0.2, 0)], "brass", 10, (x, y, z), q, angle=70)

# ---- the front: cooling fins along the anode's end, three straps, the car's headlight, a ball on three arms ----------------------------------
NF = 16; bm = bmesh.new(); R = []
for x, g in ((19.45, 0.92), (19.7, 1.0), (23.5, 1.0), (23.75, 0.92)):
    o = []
    for i in range(NF):
        for da, r in ((-0.125, 2.2), (-0.05, 3.85), (0.05, 3.85), (0.125, 2.2)): a = 2 * math.pi * (i + 0.5) / NF + da; rr = r * g if r > 3 else r; o.append(Vector((x, rr * math.cos(a), AX + rr * math.sin(a))))
    R.append(o)
if LO: R = R[1:3]
rings(bm, R); add("cooler", bm, "copper", 30)
lathe("cooler end", [(23.7, 3.1), (23.8, 3.2), (24.15, 3.2), (24.3, 3.0), (24.7, 2.0)], "steel", 28, angle=30)

F0, F1, FR = 24.4, 31.4, 6.75
dish = lambda r: F0 + (F1 - F0) * (r / FR) ** 2.25
def ding(p, c, size, push):
    d = (p - c).length / size; return push * (1 - d * d) ** 2 if d < 1 else Vector()
D1, D2, D3 = Vector((28.6, -3.6, AX + 3.6)), Vector((31.6, -6.7, AX - 1.2)), Vector((29.2, 4.6, AX + 2.9))
def bent(ob):
    """the dents, the same for all sheets of the dish"""
    for v in ob.data.vertices: v.co = v.co + ding(v.co, D1, 2.7, Vector((0.35, 0.5, -0.5))) + ding(v.co, D2, 3.6, Vector((-0.55, 0.75, 0.1))) + ding(v.co, D3, 1.9, Vector((0.2, -0.35, -0.2)))
    ob.data.update(); return ob
RD = [1.4, 2.2, 3.0, 3.35, 3.42, 3.75, 3.82, 4.6, 5.3, 5.95, 6.45, FR] if not LO else [1.6, 2.9, 4.1, 5.2, 6.05, FR]
up = lambda r: 0.17 if 3.4 < r < 3.8 and not LO else 0.0                                                   # a rib pressed into the sheet
bent(lathe("dish shell", [(dish(r) - up(r), r + up(r) * .6) for r in RD], "enamel", 72 if not LO else 64, angle=50, caps=False))
RD = [1.4, 2.2, 3.0, 3.8, 4.6, 5.3, 5.95, 6.45, FR] if not LO else [1.6, 3.0, 4.2, 5.5, FR]
RI = [0.0, 1.0] + [r * 0.965 for r in RD[1:]]
bent(lathe("dish mirror", [(dish(r) + 0.42 if r else F0 + 0.45, r) for r in RI][::-1], "mirror", 72 if not LO else 64, angle=50, caps=False, inside=True))
bent(lathe("dish rim", [(F1 - 0.35, FR - 0.1), (F1 - 0.3, FR + 0.22), (F1 - 0.05, FR + 0.38), (F1 + 0.3, FR + 0.36), (F1 + 0.52, FR + 0.12), (F1 + 0.5, FR - 0.18), (F1 + 0.15, FR - 0.36), (F1 - 0.2, FR - 0.5)], "bright steel", 72 if not LO else 64, angle=60, caps=False))
Rx = lambda x: FR * ((x - F0) / (F1 - F0)) ** (1 / 2.25)                                                  # how wide the dish is at x
for i, a in enumerate((90, 225, 315)):
    P = spline([(18.75, 0, AX + 4.9), (19.7, 0, AX + 4.9), (22.0, 0, AX + 4.96), (24.6, 0, AX + 5.03), (26.9, 0, AX + 5.1), (27.75, 0, AX + Rx(27.75) + 0.14), (28.6, 0, AX + Rx(28.6) + 0.12), (29.7, 0, AX + Rx(29.7) + 0.11)], 4)
    spin(bar("strap %d" % i, P, lambda t: 0.62, lambda t: 0.12, "gunmetal", 0.3, 1, square=True), a)
    for n, x, z, q in (("bolt", 28.9, Rx(28.9) + 0.2, (-0.45, 0, 1)), ("foot", 19.12, 5.0, (0, 0, 1))):
        spin(lathe("strap %s %d" % (n, i), [(0, 0.34), (0.2, 0.34), (0.26, 0.26), (0.26, 0)], "steel", 12 if LO else 6, (x, 0, AX + z), Vector((1, 0, 0)).rotation_difference(Vector(q).normalized()).to_matrix(), angle=20), a)
for i, a in enumerate((90, 210, 330)):
    P = spline([(31.75, 0, AX + 6.72), (32.2, 0, AX + 5.7), (32.3, 0, AX + 4.2), (32.1, 0, AX + 2.6), (32.3, 0, AX + 0.75)], 5)
    bent(spin(tube("arm %d" % i, P, 0.19, "bright steel", 10, radius=lambda t: 1.15 - 0.45 * t), a))
    bent(spin(lathe("arm foot %d" % i, [(-0.42, 0.0), (-0.42, 0.3), (0.35, 0.3), (0.45, 0.2)], "brass", 12, (31.72, 0, AX + 6.72), Vector((1, 0, 0)).rotation_difference(Vector((0.5, 0, -1)).normalized()).to_matrix(), angle=30), a))
    spin(lathe("arm claw %d" % i, [(0, 0.22), (0.1, 0.3), (0.55, 0.26), (0.7, 0.16)], "copper", 10, (32.3, 0, AX + 0.8), Vector((1, 0, 0)).rotation_difference(Vector((0, 0, 1))).to_matrix(), angle=30), a)
spin(lathe("rim clamp", [(-0.75, 0.0), (-0.75, 0.2), (-0.3, 0.2), (-0.3, 0.34), (0.3, 0.34), (0.3, 0.2), (0.75, 0.2), (0.75, 0)], "steel", 10, (31.35, 0, AX + FR + 0.42), Y(1), angle=30), 270)


def stick(name, a, b, w, material, lift=0.04, m=18):
    """a strip of tape laid over the dish from (r, angle) to (r, angle), dents and all"""
    m = 5 if LO else m; R = []; at = lambda r, g, h: (lambda q: Vector((dish(r) - h * .7, q[0], q[1])))(polar(r + h * .7, g)); pt = lambda t: at(a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, 0)
    for i in range(m + 1):
        t = i / m; p = pt(t); d = (pt(min(1, t + .05)) - pt(max(0, t - .05))).normalized(); y, z = p.y, p.z - AX; n = Vector((-0.6, y / math.hypot(y, z), z / math.hypot(y, z))); s_ = d.cross(n).normalized() * w; e = 0.06 * math.sin(i * 2.3)
        def on(q, h): r = math.hypot(q.y, q.z - AX); return at(r, math.degrees(math.atan2(q.z - AX, q.y)), h)
        R.append([on(p + s_ * (1 + e), lift), on(p + s_ * .5, lift), on(p, lift), on(p - s_ * .5, lift), on(p - s_ * (1 - e), lift), on(p - s_, -0.05), on(p + s_, -0.05)] if not LO else [on(p + s_ * (1 + e), lift), on(p, lift), on(p - s_ * (1 - e), lift), on(p, -0.2)])
    bm = bmesh.new(); rings(bm, R); return bent(add(name, bm, material, 50))


stick("patch 1", (4.05, 122), (6.55, 146), 0.62, "patch", 0.09); stick("patch 2", (4.1, 157), (6.45, 119), 0.62, "patch", 0.13)               # an X of tape over the worst dent

lathe("ball", [(-0.95 * math.cos(math.pi * i / (8 if LO else 18)), 0.95 * math.sin(math.pi * i / (8 if LO else 18))) for i in range((8 if LO else 18) + 1)], "ball", 28, (32.7, 0, AX), angle=80)
lathe("nozzle stone", [(24.7, 1.35), (25.2, 1.35), (25.4, 0.95), (25.75, 0.9), (25.9, 1.12), (26.2, 1.1), (26.35, 0.7), (26.9, 0.62), (26.95, 0.3)], "porcelain", 22, angle=40)
lathe("nozzle", [(26.8, 0.34), (28.0, 0.3), (28.9, 0.1), (28.95, 0)], "arc", 10)
jag("dish spark 1", (28.8, 0, AX), (31.9, 0.1, AX + 0.1), 0.085, 0.4, 6, 21); jag("dish spark 2", (28.4, 0.1, AX), (32.05, -0.4, AX + 0.45), 0.055, 0.6, 6, 33)

# ---- sights: a washer on a bent rod, a screw on the dish -------------------------------------------------------------------------------------
SZ = 17.45
P = [Vector((-0.9, 1.0, 13.5)), Vector((-0.9, 0.95, 14.0)), Vector((-0.8, 0.45, 16.1)), Vector((-0.75, 0.33, 16.9))]
for s in (1, -1): tube("sight rod %d" % s, [Vector((p.x, p.y * s, p.z)) for p in P], 0.13, "steel", 9); lathe("sight foot %d" % s, [(0, 0.3), (0.16, 0.3), (0.22, 0.18)], "weld", 10, (-0.9, 0.97 * s, 13.68), Matrix.Rotation(math.radians(-90), 3, "Y"), angle=40)
bm = bmesh.new(); n = 28 if not LO else 16
rings(bm, [[Vector((-0.75 + x, r * math.cos(a), SZ + r * math.sin(a))) for x, r in ((-0.09, 0.36), (-0.09, 0.78), (0.09, 0.78), (0.09, 0.36))] for a in [2 * math.pi * i / n for i in range(n)]], closed=True); add("sight washer", bm, "brass", 30)
lathe("front sight", [(0, 0.24), (0.3, 0.24), (0.36, 0.12), (0.72, 0.11), (0.74, 0.17), (0.92, 0.17), (0.98, 0)], "brass", 12, (31.45, 0, AX + FR + 0.3), Matrix.Rotation(math.radians(-90), 3, "Y"), angle=30)

# on the box, under the sight: one of Short Fuse's glass fuses in its clips
fz = 14.52
lathe("fuse glass", [(-1.9, 0.44), (-1.85, 0.5), (0.85, 0.5), (0.9, 0.44)], "fuse glass", 18, (0, 0, fz))
for j, (x0, x1) in enumerate(((-2.35, -1.75), (0.75, 1.35))): lathe("fuse cap %d" % j, [(x0, 0.0), (x0, 0.5), (x0 + 0.06, 0.57), (x1 - 0.06, 0.57), (x1, 0.5), (x1, 0.3)] if j == 0 else [(x0, 0.3), (x0, 0.5), (x0 + 0.06, 0.57), (x1 - 0.06, 0.57), (x1, 0.5), (x1, 0.0)], "brass", 18, (0, 0, fz), angle=30)
for j, x in enumerate((-2.2, 0.9)): plate("fuse clip %d" % j, [(x, 13.4), (x + 0.32, 13.4), (x + 0.32, 14.35), (x, 14.35)], -0.68, 0.68, "copper", 0.05, 1)

# ---- wires: right side, two along the trough; under it, a telephone's cord ------------------------------------------------------------------
for n, (y, z), (y1, z1), m in (("red", (-3.5, 6.95), polar(4.94, 214.5), "red wire"), ("black", (-3.05, 6.3), polar(4.94, 226), "black wire")):
    f = 0.1 if n == "red" else -0.08
    P = spline([(2.5, y, z), (3.1, y - 0.12, z), (4.1, y1, z1 + 0.05), (5.6, y1 - 0.02, z1 - 0.05), (8.2, y1, z1 - 0.05 - f), (10.8, y1 + 0.04, z1 - 0.1 + f), (13.4, y1, z1 - 0.04), (16.4, y1, z1), (17.6, y + 0.05 - 0.3, z), (18.8, y, z)], 3)
    tube(n + " wire", P, 0.18, m, 9)
    for x0, x1 in ((2.6, 2.86), (18.44, 18.72)): lathe("%s grommet %s" % (n, x0), [(x0, 0.2), (x0, 0.34), (x1, 0.34), (x1, 0.2)], "black wire", 12, (0, y - 0.03, z), angle=40)
for x in (6.4, 15.3): saddle("wire clip %s" % x, x, 205, 236, 4.66, 5.18)
way = spline([(11.4, 0, 4.0), (12.3, 0, 2.95), (14.5, 0, 2.05), (17.5, 0, 1.55), (20.5, 0, 1.7), (23.2, 0, 2.75), (25.5, 0, 4.55)], 8)
S = [0.0]
for a, b in zip(way, way[1:]): S.append(S[-1] + (b - a).length)
def on(s):
    for i in range(len(S) - 1):
        if s <= S[i + 1] or i == len(S) - 2: return way[i].lerp(way[i + 1], (s - S[i]) / (S[i + 1] - S[i])), (way[i + 1] - way[i]).normalized()
turns = 30; m = 6 if LO else 16; P = []
for i in range(turns * m + 1):
    t = i / (turns * m); s = S[-1] * (t - 0.055 * math.sin(2 * math.pi * t)); p, d = on(s); u = Vector((0, 1, 0)); v = d.cross(u); g = 2 * math.pi * turns * t; r = 0.55 * min(1, 0.45 + 9 * min(t, 1 - t))
    P.append(p + (u * math.cos(g) + v * math.sin(g)) * r)
if LO:
    bm = bmesh.new(); rings(bm, [[p + (u * math.cos(2.0944 * k + .5) + v * math.sin(2.0944 * k + .5)) * 0.15 for k in range(3)] for p, (t, u, v) in zip(P, frames(P))]); add("cord", bm, "cord", 180)
else: tube("cord", P, 0.135, "cord", 8, angle=80)
def ferrule(name, a, b, r, m="brass"):
    a, b = Vector(a), Vector(b); d = (b - a); q = Vector((1, 0, 0)).rotation_difference(d.normalized()).to_matrix(); l = d.length
    lathe(name, [(0, r * 0.95), (0.08, r), (l * 0.6, r), (l * 0.68, r * 0.86), (l, r * 0.86), (l, 0)], m, 14, a, q, angle=30)
ferrule("cord end back", (11.15, 0, 4.75), (11.65, 0, 3.75), 0.5, "bakelite"); ferrule("cord end front", (26.4, 0, 5.8), (25.4, 0, 4.55), 0.5, "bakelite")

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
grip("grip tape", -4.75, 4.55, 40 if LO else 96, tape, "leather", 50, few(32))
bm = bmesh.new()                                                                          # the copper strip down its back, where the hand charges it
R = []
NC = 8 if LO else 24
for i in range(NC + 1):
    z = -3.9 + 8.3 * i / NC; S = section(z, 0.0, 40); o = []
    for k in (17, 18, 20, 22, 23) if LO else (17, 18, 19, 20, 21, 22, 23): o.append(S[k] + (S[k] - Vector((0.235 * z, 0, z))).normalized() * 0.27)
    for k in (23, 17) if LO else (23, 22, 21, 20, 19, 18, 17): o.append(S[k] + (S[k] - Vector((0.235 * z, 0, z))).normalized() * 0.05)
    R.append(o)
rings(bm, R); add("grip contact", bm, "copper", 40)
for z in (-3.4, 0.2, 3.9):
    lathe("contact rivet %s" % z, [(0, 0.24), (0.08, 0.23), (0.15, 0.14), (0.17, 0)], "brass", 12, (section(z, 0.25, 40)[20].x + 0.02, 0, z), Matrix.Rotation(math.pi, 3, "Y"), angle=70)
for s in (1, -1):
    lathe("grip button %d" % s, [(0, 0.62), (0.12, 0.60), (0.2, 0.46), (0.2, 0.2), (0.15, 0)], "copper", 20, (1.0, 1.44 * s, 3.55), Y(s))
def cap(k, z): return 0.12 + (0.14 if z > -5.9 else 0.0)
bm = bmesh.new(); nb = 16 if LO else 28; rings(bm, [section(-4.95, 0.02, nb), section(-4.95, 0.20, nb), section(-5.1, 0.26, nb), section(-5.75, 0.30, nb), section(-6.0, 0.22, nb), section(-6.12, 0.02, nb)]); add("butt cap", bm, "steel", 30)
bm = bmesh.new(); n = 10 if LO else 22; nr = 4 if LO else 8; R = [[Vector((-1.55 + (0.62 + 0.115 * math.cos(b)) * math.cos(a), 0.115 * math.sin(b), -6.45 + (0.62 + 0.115 * math.cos(b)) * math.sin(a))) for b in [2 * math.pi * j / nr for j in range(nr)]] for a in [2 * math.pi * i / n for i in range(n)]]
rings(bm, R, closed=True); add("lanyard ring", bm, "steel", 60)
grip("grip collar", 4.3, 4.95, 2, 0.14, "gunmetal", 30)


tri = sum(sum(len(p.vertices) - 2 for p in o.data.polygons) for o in COL.objects)
print("PARTS", len(COL.objects), "TRIANGLES", tri)
for n, w in (("A", "rotor"), ("B", "wheel"), ("trigger", "trigger")):                       # the boxes of what moves
    q = [v.co for o in COL.objects if o.name.startswith(w) and o.name != "trigger guard" for v in o.data.vertices]; print("BOX", n, [round(min(p[i] for p in q), 2) for i in range(3)], [round(max(p[i] for p in q), 2) for i in range(3)])
q = [v.co for o in COL.objects for v in o.data.vertices]; print("ALL", [round(min(p[i] for p in q), 2) for i in range(3)], [round(max(p[i] for p in q), 2) for i in range(3)])
big = sorted(((sum(len(p.vertices) - 2 for p in o.data.polygons), o.name) for o in COL.objects), reverse=True); print("BIG", big[:26])
bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(OUT), check_existing=False)
