# Paints the parts, joins them into one object and bakes its pictures. All patterns are made here by rules: no picture is loaded.
#   blender -b <parts.blend> --python paint.py -- <out folder> <name> <picture size> [samples]
import bpy, bmesh, sys, os, math, time, random
from mathutils import Vector
from mathutils.bvhtree import BVHTree
A = sys.argv[sys.argv.index("--") + 1:]; DIR, NAME, SIZE = os.path.abspath(A[0]), A[1], int(A[2]); SAMPLES = int(A[3]) if len(A) > 3 else 24
os.makedirs(DIR, exist_ok=True); T0 = time.time(); say = lambda *a: print("[paint %5.1f]" % (time.time() - T0), *a, flush=True)
SC = bpy.context.scene; PARTS = [o for o in bpy.data.objects if o.type == "MESH"]


# ---- the materials ----------------------------------------------------------------------------------------------------------------------
def lin(h):
    c = [int(h[i:i + 2], 16) / 255 for i in (0, 2, 4)]; return tuple(x / 12.92 if x <= .04045 else ((x + .055) / 1.055) ** 2.4 for x in c) + (1.0,)


class Net:
    """short words for the shader's nodes"""
    def __init__(s, m):
        m.use_nodes = True; s.t = m.node_tree; s.t.nodes.clear(); s.o = s.t.nodes.new("ShaderNodeTexCoord").outputs["Object"]
        a = s.t.nodes.new("ShaderNodeAttribute"); a.attribute_name = "part"; s.part = a.outputs["Fac"]
        u = s.t.nodes.new("ShaderNodeUVMap"); u.uv_map = "st"; x = s.t.nodes.new("ShaderNodeSeparateXYZ"); s.t.links.new(u.outputs[0], x.inputs[0]); s.along, s.round = x.outputs[0], x.outputs[1]
        p = s.t.nodes.new("ShaderNodeSeparateXYZ"); s.t.links.new(s.o, p.inputs[0]); s.x, s.y, s.z = p.outputs[:3]
    def put(s, sock, v):
        if isinstance(v, bpy.types.NodeSocket): s.t.links.new(v, sock)
        else: sock.default_value = v
    def m(s, op, a, b=0.0, c=None):
        n = s.t.nodes.new("ShaderNodeMath"); n.operation = op; s.put(n.inputs[0], a); s.put(n.inputs[1], b)
        if c is not None: s.put(n.inputs[2], c)
        return n.outputs[0]
    def add(s, a, b): return s.m("ADD", a, b)
    def mul(s, a, b): return s.m("MULTIPLY", a, b)
    def sub(s, a, b): return s.m("SUBTRACT", a, b)
    def step(s, v, lo, hi, a=0.0, b=1.0):
        n = s.t.nodes.new("ShaderNodeMapRange"); n.interpolation_type = "SMOOTHSTEP"
        for i, q in enumerate((v, lo, hi, a, b)): s.put(n.inputs[i], q)
        return n.outputs[0]
    def mix(s, f, a, b):
        n = s.t.nodes.new("ShaderNodeMix"); n.data_type = "RGBA"; s.put(n.inputs[0], f); s.put(n.inputs[6], a); s.put(n.inputs[7], b); return n.outputs[2]
    def lerp(s, f, a, b): return s.add(s.mul(s.sub(1.0, f), a), s.mul(f, b))
    def noise(s, scale, detail=4.0, rough=0.55, stretch=None, shift=0.0, warp=0.0, turn=None):
        g = s.t.nodes.new("ShaderNodeMapping"); s.t.links.new(s.o, g.inputs[0]); g.inputs[3].default_value = stretch or (1, 1, 1)
        if turn:                                                  # turn first, then stretch: lines that run across the gun at an angle
            k = s.t.nodes.new("ShaderNodeVectorRotate"); k.rotation_type = "EULER_XYZ"; k.inputs["Rotation"].default_value = turn; s.t.links.new(s.o, k.inputs[0]); s.t.links.new(k.outputs[0], g.inputs[0])
        q = s.t.nodes.new("ShaderNodeCombineXYZ"); w = s.add(s.mul(s.part, 57.0), shift); [s.put(q.inputs[i], w) for i in range(3)]; s.t.links.new(q.outputs[0], g.inputs[1])
        n = s.t.nodes.new("ShaderNodeTexNoise"); s.t.links.new(g.outputs[0], n.inputs["Vector"]); n.inputs["Scale"].default_value = scale; n.inputs["Detail"].default_value = detail
        n.inputs["Roughness"].default_value = rough; n.inputs["Distortion"].default_value = warp; return n.outputs[0]
    def hid(s, dist, inside=False):
        n = s.t.nodes.new("ShaderNodeAmbientOcclusion"); n.samples = 12; n.inside = inside; n.inputs["Distance"].default_value = dist; return s.sub(1.0, n.outputs["AO"])


CH = {}                                                        # material -> its channels


def make(name, base, under="8c8f94", metal=0.0, under_metal=1.0, rough=0.5, under_rough=0.35, wear=0.5, dirt=0.6, grime="1d1610", vary=0.25, edge=0.12, scratch=0.4, bump=0.35, extra=None):
    m = bpy.data.materials.get(name)
    if not m: return
    n = Net(m); big, mid, fine = n.noise(0.35, 3), n.noise(1.6, 7, 0.65), n.noise(9.0, 4, 0.6)
    c = n.mix(n.mul(n.step(big, .3, .7), vary), lin(base), tuple(x * 0.55 for x in lin(base)[:3]) + (1,)); c = n.mix(n.mul(n.step(mid, .45, .75), vary * .6), c, tuple(min(1, x * 1.35) for x in lin(base)[:3]) + (1,))
    h = n.mul(n.sub(fine, .5), bump * .4); w = 0.0
    if wear:
        e = n.step(n.add(n.mul(n.hid(edge, True), 1.5), n.mul(n.sub(mid, .5), 1.4)), .75 - .45 * wear, .95 - .35 * wear) if edge else 0.0
        chips = n.step(n.add(mid, n.mul(big, .5)), 1.02 - .18 * wear, 1.05 - .18 * wear)
        where = n.step(n.noise(.8, 2, .5, None, 21.0), .5, .62)                     # scratches come in patches, in two directions
        lines = n.mul(n.mul(n.step(n.noise(1.0, 2, .5, (.7, 13, 13), 3.0, .25, (.35, .62, .5)), .665, .70), scratch), where)
        lines2 = n.mul(n.step(n.noise(1.0, 2, .5, (.9, 17, 17), 9.0, .3, (-.4, -.95, .8)), .70, .73), scratch * .8)
        w = n.m("MINIMUM", n.m("MAXIMUM", n.m("MAXIMUM", e, chips), n.m("MAXIMUM", lines, lines2)), 1.0)
        c = n.mix(w, c, lin(under)); h = n.sub(h, n.mul(w, bump))
    r = n.add(n.lerp(w, rough, under_rough) if wear else rough, n.mul(n.sub(mid, .5), .28)); k = n.lerp(w, metal, under_metal) if wear else metal
    glow = None
    if extra:
        q = extra(n, dict(c=c, r=r, k=k, h=h, big=big, mid=mid, fine=fine, w=w)); c, r, k, h, glow = (q.get(x, y) for x, y in (("c", c), ("r", r), ("k", k), ("h", h), ("glow", None)))
    ao = n.hid(2.2)
    if dirt:
        d = n.mul(n.step(n.add(n.mul(ao, 1.25), n.mul(n.sub(mid, .5), 1.0)), .42, 1.0), dirt); c = n.mix(d, c, lin(grime)); r = n.lerp(d, r, .85); k = n.mul(k, n.sub(1.0, n.mul(d, .85)))
    r = n.m("MINIMUM", n.m("MAXIMUM", r, .08), .97)
    b = n.t.nodes.new("ShaderNodeBsdfPrincipled"); bv = n.t.nodes.new("ShaderNodeBevel"); bv.inputs["Radius"].default_value = .035; bv.samples = 6
    bu = n.t.nodes.new("ShaderNodeBump"); bu.inputs["Distance"].default_value = .05; n.put(bu.inputs["Height"], h); n.t.links.new(bv.outputs[0], bu.inputs["Normal"])
    n.put(b.inputs["Base Color"], c); n.put(b.inputs["Roughness"], r); n.put(b.inputs["Metallic"], k); n.t.links.new(bu.outputs[0], b.inputs["Normal"])
    if glow is not None: n.put(b.inputs["Emission Color"], glow); b.inputs["Emission Strength"].default_value = 1.0
    out = n.t.nodes.new("ShaderNodeOutputMaterial"); n.t.links.new(b.outputs[0], out.inputs[0])
    orm = n.t.nodes.new("ShaderNodeCombineColor"); n.put(orm.inputs[0], n.m("MAXIMUM", n.sub(1.0, n.mul(ao, 1.15)), 0.0)); n.put(orm.inputs[1], r); n.put(orm.inputs[2], k)
    em = n.t.nodes.new("ShaderNodeEmission"); CH[m] = dict(t=n.t, out=out, bsdf=b, em=em, color=c, orm=orm.outputs[0], glow=glow if glow is not None else (0, 0, 0, 1))


def veins(n, at=0.0, thick=0.05, scale=1.3):                      # thin lines where a noise crosses its middle
    v = n.noise(scale, 3, .55, (.55, 1.25, 1.25), at, .8); return n.step(n.m("ABSOLUTE", n.sub(v, .5)), 0.0, thick, 1.0, 0.0)


def bolt(n, seed, wild, times=3, round_=4.15, scale=1.5):          # how far (cm) a point of the glass is from the nearest bolt; round_ = the tube's way round
    t = n.mul(n.round, float(times)); cell = n.m("FLOOR", t); f = n.sub(n.sub(t, cell), .5); near = 9.0
    for j in (-1.0, 0.0, 1.0):
        v = n.t.nodes.new("ShaderNodeCombineXYZ"); n.put(v.inputs[0], n.x); n.put(v.inputs[1], n.add(n.mul(n.m("FLOORED_MODULO", n.add(cell, j), float(times)), 13.7), seed)); n.put(v.inputs[2], n.mul(n.part, 91.0))
        k = n.t.nodes.new("ShaderNodeTexNoise"); n.t.links.new(v.outputs[0], k.inputs["Vector"]); k.inputs["Scale"].default_value = scale; k.inputs["Detail"].default_value = 5; k.inputs["Roughness"].default_value = .6
        near = n.m("MINIMUM", near, n.m("ABSOLUTE", n.sub(n.sub(f, j), n.mul(n.sub(k.outputs[0], .5), wild))))
    return n.mul(near, round_ / times)


def living(x0, x1, round_, times, scale, fat, bright):               # a glass tube with lightning in it, along x from x0 to x1
    def paint(n, q):
        d, e = bolt(n, 3.0, 1.9, times, round_, scale), bolt(n, 47.0, 2.8, times + 1, round_, scale * 1.3); gate = n.step(n.noise(.5, 1, .5, (1, .4, .4), 11.0), .42, .54)
        core = n.m("MAXIMUM", n.step(d, .02 * fat, .085 * fat, 1, 0), n.mul(n.mul(n.step(e, .01 * fat, .055 * fat, 1, 0), gate), .8)); halo = n.m("MAXIMUM", n.m("POWER", n.step(d, 0, .8 * fat, 1, 0), 1.5), n.mul(n.mul(n.step(e, 0, .33 * fat, 1, 0), gate), .6))
        w = (x1 - x0) / 2; end = n.step(n.m("ABSOLUTE", n.sub(n.x, (x0 + x1) / 2)), w * .55, w * .98); mist = n.mul(n.step(n.noise(.5, 3, .6, None, 31.0), .45, .8), .22)
        g = n.mix(n.m("MINIMUM", n.add(n.mul(halo, .85), mist), 1.0), lin("052239"), lin("1682d6")); g = n.mix(n.mul(end, .5), g, lin("49bdf5")); g = n.mix(core, g, lin("f4fdff"))
        s = n.t.nodes.new("ShaderNodeVectorMath"); s.operation = "SCALE"; n.t.links.new(g, s.inputs[0]); s.inputs["Scale"].default_value = bright
        return dict(c=n.mix(core, n.mix(halo, lin("0d3350"), lin("2a7fb8")), lin("d8f4ff")), r=.1, k=0.0, h=0.0, glow=s.outputs[0])
    return paint


BLACK = (0, 0, 0, 1)
def away(n, y=0.0, z=16.0): return n.m("SQRT", n.add(n.m("POWER", n.sub(n.y, y), 2.0), n.m("POWER", n.sub(n.z, z), 2.0)))
def heat(n, q):                                                   # the rod: warm colours towards the muzzle
    t = n.add(n.x, n.mul(n.sub(q["mid"], .5), 5.0)); c = n.mix(n.step(t, 62, 70, 0, .55), q["c"], lin("a9793a")); c = n.mix(n.step(t, 69, 75, 0, .7), c, lin("5b3a6e")); return dict(c=n.mix(n.step(t, 74, 80, 0, .75), c, lin("2c5fa0")))
def needle(n, q):                                                 # blue from the heat, and its last bit shines
    t = n.add(n.x, n.mul(n.sub(q["mid"], .5), 1.6)); c = n.mix(n.step(t, 82.5, 85.5, .8, .0), q["c"], lin("5b3a6e")); c = n.mix(n.step(t, 84.5, 87.0, 0, .75), c, lin("2c5fa0")); s = n.step(n.x, 87.0, 91.2)
    return dict(c=n.mix(s, c, lin("cdeeff")), k=n.mul(q["k"], n.sub(1.0, s)), glow=n.mix(n.step(n.x, 86.0, 88.8), BLACK, n.mix(s, lin("0f5fa8"), lin("e8fbff"))))
def neon(n, q): return dict(c=lin("2a7fb8"), r=.12, k=0.0, h=0.0, glow=n.mix(n.step(n.hid(.5), .0, .35, 1, 0), lin("063f7a"), lin("2f9fe4")))
def lens(n, q):                                                   # coated glass; the one at the eye has the sight's cross in it
    a = away(n); back = n.step(n.x, 0.0, 1.0, 1, 0); c = n.mix(n.step(a, .2, 2.0), lin("141a4a"), lin("37215e")); c = n.mix(n.step(a, 1.5, 2.2), c, lin("0a5560"))
    glare = n.mul(n.step(n.m("ABSOLUTE", n.sub(away(n, .5, 16.6), .95)), 0, .32, 1, 0), n.step(n.z, 16.3, 17.2)); c = n.mix(n.mul(glare, .55), c, lin("9fc6ff"))
    line = n.mul(n.m("MAXIMUM", n.step(n.m("ABSOLUTE", n.y), .025, .055, 1, 0), n.step(n.m("ABSOLUTE", n.sub(n.z, 16.0)), .025, .055, 1, 0)), n.step(a, .16, .20)); ring = n.step(n.m("ABSOLUTE", n.sub(a, .55)), .02, .05, 1, 0)
    x = n.mul(n.m("MAXIMUM", line, ring), back); g = n.mix(back, lin("0b1130"), n.mix(n.step(a, .2, 1.15), lin("1f7fc0"), lin("06203a"))); return dict(c=n.mix(x, c, lin("08131c")), r=.06, k=0.0, h=0.0, glow=n.mix(x, g, lin("020508")))
def ribs(n, q):                                                   # the rubber ring of a camera's lens
    s = n.step(n.m("SINE", n.mul(n.round, 6.28318 * 34)), -.25, .35); m = n.step(n.m("ABSOLUTE", n.sub(n.x, 17.65)), .95, 1.05); s = n.mul(s, n.sub(1.0, m)); return dict(c=n.mix(s, lin("0a0a0b"), lin("37373a")), h=n.add(q["h"], n.mul(s, .9)), r=.65)
def sheets(n, q):                                                 # an iron core is a pile of thin sheets
    s = n.step(n.m("COSINE", n.mul(n.sub(n.m("ABSOLUTE", n.y), 2.0), 6.28318 * 2.5)), -.9, -.35); g = n.mul(n.step(n.add(q["mid"], n.mul(q["big"], .4)), .82, .95), .6)
    return dict(c=n.mix(g, n.mix(s, lin("0e0e11"), q["c"]), lin("6b3a1c")), h=n.add(q["h"], n.mul(s, .7)), k=n.mul(q["k"], n.sub(1.0, n.mul(g, .9))), r=n.lerp(g, q["r"], .9))
def wood(n, q):                                                   # sixty years of weather: silver grain, long cracks, tar at the foot
    fibre = n.noise(1.0, 6, .7, (.16, 4.5, 4.5), 4.0, .15); broad = n.noise(1.0, 3, .55, (.05, .9, .9), 14.0, .3); c = n.mix(n.step(fibre, .32, .68), lin("3b2f25"), lin("8d7d6a")); c = n.mix(n.mul(n.step(broad, .48, .66), .55), c, lin("a89c8b")); c = n.mix(n.mul(n.step(broad, .5, .34), .6), c, lin("5e4026"))
    k1 = n.step(n.m("ABSOLUTE", n.sub(n.noise(1.0, 3, .5, (.055, 1.15, 1.15), 24.0, .1), .5)), .004, .024, 1, 0); k2 = n.mul(n.step(n.m("ABSOLUTE", n.sub(n.noise(1.0, 3, .5, (.09, 2.3, 2.3), 54.0, .1), .47)), .003, .018, 1, 0), .8); gate = n.step(n.noise(1.0, 2, .5, (.12, .8, .8), 71.0), .36, .5)
    crack = n.mul(n.m("MAXIMUM", k1, k2), gate); c = n.mix(crack, c, lin("0f0b08"))
    tar = n.mul(n.step(n.add(n.mul(n.x, -1.0), n.add(n.mul(n.sub(q["mid"], .5), 9.0), n.mul(n.sub(fibre, .5), 9.0))), 21.5, 26.5), n.step(n.x, 0, 1, 1, 0)); blot = n.step(n.add(q["mid"], n.mul(q["big"], .5)), .86, .93); tar = n.m("MAXIMUM", tar, n.mul(blot, .85))
    c = n.mix(n.mul(tar, .88), c, lin("15100d")); return dict(c=c, r=n.lerp(tar, n.add(.78, n.mul(n.sub(fibre, .5), .3)), .38), h=n.add(n.mul(n.sub(fibre, .5), 1.3), n.add(n.mul(crack, -2.6), n.mul(tar, .25))), k=0.0)
def hide(n, q):                                                   # leather: rubbed pale where it stands out, fine folds; on the second handle the belt's edges and their thread
    f = n.noise(5.0, 5, .65); c = n.mix(n.mul(n.step(q["mid"], .52, .76), .35), q["c"], lin("7d4b28")); on = n.step(n.z, 4.0, 5.0, 1, 0)
    t = n.m("FRACT", n.sub(n.m("DIVIDE", n.add(n.z, 5.9), 1.3), n.round)); edge = n.mul(n.m("MAXIMUM", n.step(t, .0, .07, 1, 0), n.step(t, .95, 1.0)), on)
    sew = n.mul(n.mul(n.step(n.m("ABSOLUTE", n.sub(t, .19)), .02, .04, 1, 0), n.step(n.m("SINE", n.mul(n.round, 6.28318 * 22)), -.1, .2)), on); top = n.mul(n.step(n.z, 12, 13), n.mul(n.step(n.m("ABSOLUTE", n.sub(n.m("ABSOLUTE", n.sub(n.x, 8.3)), 2.35)), .04, .07, 1, 0), n.step(n.m("SINE", n.mul(n.round, 6.28318 * 24)), -.1, .2)))
    sew = n.m("MAXIMUM", sew, top); c = n.mix(n.mul(edge, .9), c, lin("0d0603")); return dict(c=n.mix(n.mul(sew, .85), c, lin("b89a6a")), h=n.add(q["h"], n.add(n.mul(n.sub(f, .5), .9), n.add(n.mul(edge, -2.2), n.mul(sew, .5)))))
def oxide(n, q):
    g = n.step(q["mid"], .38, .62); c = n.mix(g, lin("3a1d12"), lin("7d4320")); c = n.mix(n.mul(n.step(q["fine"], .58, .72), .6), c, lin("a8622c")); return dict(c=n.mix(q["w"], c, lin("6d655f")), h=n.add(q["h"], n.mul(n.sub(q["fine"], .5), 1.1)), k=n.mul(q["w"], .8), r=n.lerp(q["w"], .88, .45))
def spangle(n, q):                                                # zinc: grey flowers, white bloom, a little rust under it
    v = n.t.nodes.new("ShaderNodeTexVoronoi"); n.t.links.new(n.o, v.inputs["Vector"]); v.inputs["Scale"].default_value = 2.6; s = n.t.nodes.new("ShaderNodeSeparateColor"); n.t.links.new(v.outputs["Color"], s.inputs[0])
    c = n.mix(n.mul(s.outputs[0], .5), q["c"], lin("6f757a")); c = n.mix(n.mul(n.step(q["mid"], .58, .76), .3), c, lin("aeb2b2")); c = n.mix(n.mul(n.step(q["mid"], .45, .3), .5), c, lin("4c5054")); g = n.mul(n.step(n.add(q["mid"], n.mul(q["big"], .4)), .84, .95), .7); return dict(c=n.mix(g, c, lin("7a4524")), k=n.mul(q["k"], n.sub(1.0, n.mul(g, .9))), r=n.add(q["r"], n.mul(s.outputs[1], .12)))
def stained(n, q):
    g = n.mul(n.step(n.noise(1.0, 4, .6, (2.4, 2.4, .35), 5.0), .5, .72), .5); return dict(c=n.mix(g, q["c"], lin("120805")), r=n.lerp(g, q["r"], .5))


def cloth(n, q):
    a, b = n.mul(n.along, 13.0), n.mul(n.round, 8 * 6.28318); s = n.mul(n.m("SINE", n.add(a, b)), n.m("SINE", n.sub(a, b)))
    f = n.step(n.m("SINE", n.add(n.mul(n.along, 6.5), n.mul(n.round, 6.28318 * 2))), .72, .85)
    return dict(c=n.mix(n.mul(n.step(s, -.3, .5), .55), n.mix(f, q["c"], lin("c9912b")), lin("0c0b0a")), h=n.add(q["h"], n.mul(s, -.45)), r=.85)
def bead(n, q):
    c = n.mix(n.step(q["mid"], .4, .6), q["c"], lin("6d5a34")); return dict(c=n.mix(n.mul(n.step(q["mid"], .55, .7), .8), c, lin("34507f")), h=n.add(q["h"], n.mul(n.m("SINE", n.mul(n.along, 60.0)), .15)))
def coil(n, q):
    g = n.mul(n.step(n.add(q["mid"], n.mul(n.sub(n.hid(.5), .5), .6)), .55, .8), .55); return dict(c=n.mix(g, q["c"], lin("4f7a63")), k=n.mul(q["k"], n.sub(1.0, n.mul(g, .7))), r=n.lerp(g, q["r"], .75))
def rust(n, q):
    g = n.mul(n.step(n.add(q["mid"], n.mul(q["big"], .4)), .80, .92), .7); return dict(c=n.mix(g, q["c"], lin("6b3a1c")), k=n.mul(q["k"], n.sub(1.0, n.mul(g, .9))), r=n.lerp(g, q["r"], .9), h=n.add(q["h"], n.mul(g, .1)))
def tape(n, q):                                                   # on the handle: the edge of every turn, dark, a little dust in front of it
    on = n.mul(n.step(n.z, 4.7, 4.9, 1, 0), n.step(n.x, 8, 9, 1, 0)); t = n.m("FRACT", n.sub(n.m("DIVIDE", n.add(n.z, 4.9), 1.18), n.round)); edge = n.mul(n.step(t, 0, .11, 1, 0), on); lit = n.mul(n.step(t, .72, .97), on)
    c = n.mix(n.mul(n.step(q["mid"], .52, .75), .35), q["c"], lin("5a554d")); c = n.mix(n.mul(lit, .35), c, lin("55514b")); return dict(c=n.mix(n.mul(edge, .85), c, lin("050505")), h=n.add(q["h"], n.add(n.mul(n.noise(3.0, 5, .6, (1, 1, 5)), .5), n.mul(edge, -1.6))))
def drip(n, q):
    g = n.mul(n.step(n.noise(1.0, 4, .6, (2.4, 2.4, .35), 5.0), .46, .68), .75); return dict(c=n.mix(g, q["c"], lin("6b4f2e")), r=n.lerp(g, q["r"], .6))
def paper(n, q): return dict(c=n.mix(n.mul(n.step(n.hid(.5), .1, .6), .6), q["c"], lin("8a6a35")), glow=n.mix(.90, lin("c98f3c"), (0, 0, 0, 1)))
def plate(n, q):
    g = n.mul(n.step(n.noise(1.0, 5, .62, (2.2, 2.2, .3), 5.0), .50, .70), .6); return dict(c=n.mix(n.mul(g, n.sub(1.0, q["w"])), q["c"], lin("55380f")), r=n.lerp(g, q["r"], .75))


make("gunmetal", "30343b", "9a9da3", metal=.75, rough=.46, under_rough=.3, wear=.55, dirt=.55, extra=rust)
make("steel", "777b80", "c9ccd0", metal=1, rough=.42, under_rough=.24, wear=.6, dirt=.65, extra=rust)
make("bright steel", "a4a8ae", "dfe2e6", metal=1, rough=.28, under_rough=.18, wear=.55, dirt=.35, extra=heat)
make("weld", "6b6d70", "a0a3a8", metal=1, rough=.45, wear=.3, dirt=.5, scratch=0, extra=bead)
make("copper", "b4683c", "f0ad7f", metal=1, rough=.34, under_rough=.2, wear=.55, dirt=.6, grime="2a150b", vary=.35, extra=coil)
make("brass", "a57d36", "efd08a", metal=1, rough=.36, under_rough=.2, wear=.5, dirt=.65, grime="241a0c", vary=.35)
make("porcelain", "cfc3a4", "9c8058", metal=0, under_metal=0, rough=.16, under_rough=.75, wear=.34, dirt=1.0, grime="21180f", vary=.35, scratch=0, bump=.15, extra=drip)
make("yellow paint", "d99a12", "7e8186", metal=0, rough=.42, under_rough=.38, wear=.72, dirt=.8, grime="1f160b", scratch=.8, vary=.4, extra=plate)
make("black mark", "100e0d", "a87b1c", metal=0, under_metal=0, rough=.55, under_rough=.5, wear=.22, dirt=0, edge=0, scratch=.3, bump=.05)
make("red enamel", "9a120c", "2a1410", metal=0, under_metal=0, rough=.2, under_rough=.6, wear=.42, dirt=.45, scratch=.3)
make("red paint", "b01208", wear=0, dirt=0, rough=.4, bump=.03)
make("gauge face", "e6dcb8", wear=0, dirt=.3, rough=.5, bump=.03, extra=paper)
make("bakelite", "3a1c12", "6b4632", metal=0, under_metal=0, rough=.3, under_rough=.6, wear=.4, dirt=.5)
make("black tape", "1b1b1d", "4c4a47", metal=0, under_metal=0, rough=.62, under_rough=.8, wear=.32, dirt=.35, grime="3a332a", scratch=0, extra=tape)
make("cloth cable", "2b2521", wear=0, dirt=.4, rough=.85, extra=cloth)
make("red wire", "8e1510", wear=0, dirt=.5, rough=.38, bump=.1)
make("black wire", "161618", wear=0, dirt=.35, rough=.4, bump=.1, grime="3a332a")
make("fuse glass", "2a80b0", wear=0, dirt=0, extra=living(13.8, 24.4, 16.5, 4, .42, 2.0, 1.0))
make("gap glass", "2a80b0", wear=0, dirt=0, extra=living(79.9, 81.7, 4.65, 2, 1.9, 1.3, 1.25))
make("neon", "9fdcf5", wear=0, dirt=0, extra=neon)
make("needle", "a4a8ae", "dfe2e6", metal=1, rough=.25, under_rough=.18, wear=.4, dirt=0, extra=needle)
make("lens", "141a4a", wear=0, dirt=0, extra=lens)
make("focus ring", "1a1a1c", wear=0, dirt=.4, rough=.6, grime="3a332a", extra=ribs)
make("iron core", "44484f", "8b8e93", metal=.8, rough=.5, under_rough=.35, wear=.4, dirt=.6, extra=sheets)
make("pole wood", "6e6153", wear=0, dirt=.55, grime="14100c", extra=wood)
make("leather", "45230f", "7f5230", metal=0, under_metal=0, rough=.52, under_rough=.7, wear=.45, dirt=.75, grime="120a06", scratch=.5, extra=hide)
make("tyre rubber", "0d0d0f", "3b3936", metal=0, under_metal=0, rough=.72, under_rough=.85, wear=.35, dirt=.4, grime="3a332a", scratch=.3)
make("rusty iron", "5a2f1a", "8b8178", metal=.1, under_metal=.8, rough=.88, under_rough=.45, wear=.25, dirt=.5, scratch=.2, extra=oxide)
make("zinc", "797f85", "c9ccd0", metal=1, rough=.44, under_rough=.28, wear=.4, dirt=.6, extra=spangle)
make("tin", "b9bcbd", "e8eaec", metal=1, rough=.38, under_rough=.24, wear=.4, dirt=.45, scratch=.7)
make("brown glaze", "46190b", "9c8058", metal=0, under_metal=0, rough=.12, under_rough=.75, wear=.25, dirt=.7, grime="0f0805", vary=.5, scratch=0, bump=.12, extra=stained)
left = [m.name for m in bpy.data.materials if m.users and m not in CH]; assert not left, left


# ---- one object: copy, take away what nobody can see, lay the skin out flat --------------------------------------------------------------
bpy.ops.object.select_all(action="DESELECT"); C = []
for o in PARTS:
    c = o.copy(); c.data = o.data.copy(); SC.collection.objects.link(c); C.append(c)
    for q in ("st",):
        if q not in c.data.uv_layers: c.data.uv_layers.new(name=q)
    if "ring" not in c.data.attributes: c.data.attributes.new("ring", "INT", "FACE")
    c.data.uv_layers.new(name="UVMap"); c.data.uv_layers.active = c.data.uv_layers["UVMap"]; c.data.uv_layers["UVMap"].active_render = True
    c.select_set(True)
bpy.context.view_layer.objects.active = C[0]; bpy.ops.object.join(); G = bpy.context.view_layer.objects.active; G.name = NAME; G.data.name = NAME
bm = bmesh.new(); bm.from_mesh(G.data); bmesh.ops.triangulate(bm, faces=[f for f in bm.faces if len(f.verts) > 4]); bm.faces.ensure_lookup_table(); bm.normal_update()
tree = BVHTree.FromBMesh(bm); rnd = random.Random(5); DIRS = []; NEED = 4 if len(bm.faces) < 16000 else 1            # (the game's version: a face that hardly anybody could see goes too)
while len(DIRS) < 160:
    v = Vector((rnd.gauss(0, 1), rnd.gauss(0, 1), rnd.gauss(0, 1)))
    if v.length > .01: DIRS.append(v.normalized())
def seen(f):
    n = f.normal; mid = f.calc_center_median(); V = [v.co for v in f.verts]; P = [mid] + [mid.lerp(v, .9) for v in V] + [mid.lerp((V[k] + V[k - 1]) / 2, .9) for k in range(len(V))]
    for _ in range(min(300, int(f.calc_area() / .04))):                         # a large face: a place every 2 mm
        k = rnd.randrange(1, len(V) - 1); a, b = rnd.random(), rnd.random(); a, b = (1 - a, 1 - b) if a + b > 1 else (a, b); P.append(V[0] + (V[k] - V[0]) * a + (V[k + 1] - V[0]) * b)
    hits = 0
    for p in P:
        p = p + n * .003
        for d in DIRS:
            if d.dot(n) > .02 and tree.ray_cast(p, d, 200.0)[0] is None:
                hits += 1
                if hits >= NEED: return True
    return False
tape = [i for i, m in enumerate(G.data.materials) if m.name == "black tape"]                       # (its folds are narrow: a hole there would show)
gone = [f for f in bm.faces if f.material_index not in tape and not seen(f)]; say("faces", len(bm.faces), "of them never seen", len(gone)); bmesh.ops.delete(bm, geom=gone, context="FACES")
bmesh.ops.triangulate(bm, faces=bm.faces); bm.to_mesh(G.data); bm.free()
ring = G.data.attributes["ring"]
def pick(want):
    bpy.ops.object.mode_set(mode="OBJECT"); v = [0] * len(G.data.polygons); G.data.attributes["ring"].data.foreach_get("value", v); G.data.polygons.foreach_set("select", [bool(x) == want for x in v]); G.data.update(); bpy.ops.object.mode_set(mode="EDIT")
bpy.ops.object.mode_set(mode="EDIT"); bpy.ops.mesh.select_mode(type="FACE")
pick(False); bpy.ops.uv.smart_project(angle_limit=math.radians(62), island_margin=.001)
pick(True); bpy.ops.uv.unwrap(method="ANGLE_BASED", margin=.001)
bpy.ops.mesh.select_all(action="SELECT"); bpy.ops.uv.select_all(action="SELECT"); bpy.ops.uv.average_islands_scale(); say("unwrapped")
bpy.ops.object.mode_set(mode="OBJECT"); bm = bmesh.new(); bm.from_mesh(G.data); L_ = bm.loops.layers.uv["UVMap"]; W_ = bm.faces.layers.float["room"]; done = set(); isles = 0
key = lambda l: (l.vert.index, round(l[L_].uv.x, 6), round(l[L_].uv.y, 6))
for f0 in bm.faces:                                                               # every island of the skin as large as its part deserves
    if f0.index in done: continue
    done.add(f0.index); stack = [f0]; isle = []; isles += 1
    while stack:
        f = stack.pop(); isle.append(f)
        for l in f.loops:
            for g in l.edge.link_faces:
                if g.index not in done and g != f and {key(x) for x in g.loops if x.vert in l.edge.verts} == {key(x) for x in f.loops if x.vert in l.edge.verts}: done.add(g.index); stack.append(g)
    w = sum(f[W_] * f.calc_area() for f in isle) / max(1e-9, sum(f.calc_area() for f in isle)); q = [l[L_] for f in isle for l in f.loops]; m = sum((u.uv for u in q), Vector((0, 0))) / len(q)
    for u in q: u.uv = m + (u.uv - m) * w
bm.to_mesh(G.data); bm.free(); say("islands", isles); bpy.ops.object.mode_set(mode="EDIT"); bpy.ops.mesh.select_all(action="SELECT"); bpy.ops.uv.select_all(action="SELECT")
bpy.ops.uv.pack_islands(rotate=True, scale=True, margin_method="FRACTION", margin=3.0 / SIZE, shape_method="CONCAVE"); bpy.ops.object.mode_set(mode="OBJECT"); say("packed")
uv = G.data.uv_layers["UVMap"].data; area = 0.0; world = 0.0
for p in G.data.polygons:
    a, b, c = (uv[i].uv for i in p.loop_indices); area += abs((b - a).cross(c - a)) / 2; world += p.area
say("skin fills %.0f%% of the picture, %.0f cm2, %.0f points a cm" % (area * 100, world, SIZE * math.sqrt(area / world)))

if os.environ.get("COUNT"):                                                        # who has the points of the finished file
    import collections, re
    names = {round((((k + 1) * .6180339) % 1.0), 4): o.name for k, o in enumerate(bpy.data.collections["Bolt Action - parts"].objects)}; G.data.update(); N_ = G.data.corner_normals; pa = G.data.attributes["part"].data; seen_ = collections.defaultdict(set); tr = collections.Counter()
    for p in G.data.polygons:
        n = re.sub(r"[-\d. ]+$", "", names.get(round(pa[p.index].value, 4), "?")); tr[n] += 1
        for l in p.loop_indices: seen_[n].add((G.data.loops[l].vertex_index, tuple(round(x, 3) for x in N_[l].vector), tuple(round(x, 5) for x in uv[l].uv)))
    say("POINTS", sum(len(x) for x in seen_.values())); say(", ".join("%s %d/%d" % (n, len(x), tr[n]) for n, x in sorted(seen_.items(), key=lambda t: -len(t[1])))); sys.exit()

# ---- bake --------------------------------------------------------------------------------------------------------------------------------
SC.render.engine = "CYCLES"; cy = SC.cycles; cy.samples = SAMPLES; cy.use_denoising = False
try:
    pr = bpy.context.preferences.addons["cycles"].preferences
    for kind in ("OPTIX", "CUDA"):
        pr.compute_device_type = kind; pr.get_devices(); use = [d for d in pr.devices if d.type == kind]
        if use:
            for d in pr.devices: d.use = d.type == kind
            cy.device = "GPU"; break
except Exception as e: say("no card:", e)
bpy.ops.object.select_all(action="DESELECT"); G.select_set(True); bpy.context.view_layer.objects.active = G
for o in PARTS: o.hide_render = True
IM = {}
def bake(what, kind, data, sock=None):
    im = bpy.data.images.new("%s %s" % (NAME, what), SIZE, SIZE, float_buffer=False); im.colorspace_settings.name = "Non-Color" if data else "sRGB"
    for m, q in CH.items():
        t = q["t"]; nd = t.nodes.new("ShaderNodeTexImage"); nd.image = im; [setattr(x, "select", False) for x in t.nodes]; nd.select = True; t.nodes.active = nd; q["img"] = nd
        if sock:
            v = q[sock]
            for l in list(q["em"].inputs[0].links): t.links.remove(l)
            if isinstance(v, bpy.types.NodeSocket): t.links.new(v, q["em"].inputs[0])
            else: q["em"].inputs[0].default_value = v
            t.links.new(q["em"].outputs[0], q["out"].inputs[0])
        else: t.links.new(q["bsdf"].outputs[0], q["out"].inputs[0])
    bpy.ops.object.bake(type=kind, margin=max(4, SIZE // 128), margin_type="ADJACENT_FACES", use_clear=True)
    f = os.path.join(DIR, "%s_%s.png" % (NAME.lower().replace(" ", ""), what)); im.filepath_raw = f; im.file_format = "PNG"; im.save(); IM[what] = im; say("baked", what)
    for q in CH.values(): q["t"].nodes.remove(q.pop("img")); q["t"].links.new(q["bsdf"].outputs[0], q["out"].inputs[0])
bake("basecolor", "EMIT", False, "color"); bake("orm", "EMIT", True, "orm"); bake("emissive", "EMIT", False, "glow"); bake("normal", "NORMAL", True)

# ---- the parts that move: the boxes that hold their pieces, for the gun's .json -----------------------------------------------------------------
v = [0] * len(G.data.polygons); G.data.attributes["moves"].data.foreach_get("value", v); up = list(range(len(G.data.vertices)))
def top(a):
    while up[a] != a: up[a] = up[up[a]]; a = up[a]
    return a
for p in G.data.polygons:
    a = top(p.vertices[0])
    for k in p.vertices[1:]: up[top(k)] = a
piece = {}
for p in G.data.polygons: piece.setdefault(top(p.vertices[0]), [v[p.index], []])[1].extend(p.vertices)
for k, (m, q) in piece.items():
    c = [G.data.vertices[i].co for i in q]; piece[k] = (m, [min(x[i] for x in c) for i in range(3)], [max(x[i] for x in c) for i in range(3)])
BOXES = {}
for m, a, b in piece.values():
    if m: BOXES.setdefault(m, []).append([[math.floor(x * 100 - 2) / 100 for x in a], [math.ceil(x * 100 + 2) / 100 for x in b]])
for m, Bs in BOXES.items():
    for a, b in Bs:
        n = [1 for o, lo, hi in piece.values() if o != m and all(lo[i] >= a[i] and hi[i] <= b[i] for i in range(3))]; near = [1 for o, lo, hi in piece.values() if o != m and all(hi[i] >= a[i] and lo[i] <= b[i] for i in range(3))]
        say("moves", m, "box", a, b, "foreign pieces inside: %d" % len(n), "touching: %d" % len(near))
import json as _j; _j.dump({str(k): x for k, x in BOXES.items()}, open(os.path.join(DIR, "boxes.json"), "w"))

# ---- its one material ----------------------------------------------------------------------------------------------------------------------
M = bpy.data.materials.new(NAME); M.use_nodes = True; t = M.node_tree; b = t.nodes["Principled BSDF"]; L = t.links
def pic(what, y):
    n = t.nodes.new("ShaderNodeTexImage"); n.image = IM[what]; n.location = (-700, y); return n.outputs[0]
L.new(pic("basecolor", 500), b.inputs["Base Color"]); s = t.nodes.new("ShaderNodeSeparateColor"); s.location = (-350, 200); L.new(pic("orm", 200), s.inputs[0]); L.new(s.outputs[1], b.inputs["Roughness"]); L.new(s.outputs[2], b.inputs["Metallic"])
nm = t.nodes.new("ShaderNodeNormalMap"); nm.location = (-350, -400); nm.uv_map = "UVMap"; L.new(pic("normal", -400), nm.inputs["Color"]); L.new(nm.outputs[0], b.inputs["Normal"])
L.new(pic("emissive", -100), b.inputs["Emission Color"]); b.inputs["Emission Strength"].default_value = 2.5
g = bpy.data.node_groups.new("glTF Material Output", "ShaderNodeTree"); g.interface.new_socket("Occlusion", in_out="INPUT", socket_type="NodeSocketFloat"); gn = t.nodes.new("ShaderNodeGroup"); gn.node_tree = g; gn.location = (300, -300); L.new(s.outputs[0], gn.inputs[0])
me = G.data; me.materials.clear(); me.materials.append(M); me.polygons.foreach_set("material_index", [0] * len(me.polygons))
for a in ("part", "ring", "room", "moves"): me.attributes.remove(me.attributes[a])
me.uv_layers.remove(me.uv_layers["st"]); me.update()
G.scale = (.01, .01, .01); bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)              # metres, as every program expects
for im in IM.values(): im.pack()
col = bpy.data.collections.get("Bolt Action - parts"); bpy.context.view_layer.layer_collection.children[col.name].exclude = True
bpy.ops.wm.save_as_mainfile(filepath=os.path.join(DIR, NAME.lower().replace(" ", "") + ".blend"), check_existing=False, compress=True)
f = os.path.join(DIR, NAME.lower().replace(" ", "") + ".glb")
bpy.ops.object.select_all(action="DESELECT"); G.select_set(True); bpy.ops.export_scene.gltf(filepath=f, use_selection=True, export_format="GLB", export_yup=True, export_tangents=False)
import json, struct
d = open(f, "rb").read(); j = json.loads(d[20:20 + struct.unpack_from("<I", d, 12)[0]]); p = j["meshes"][0]["primitives"][0]
say("glb: %d points, %d triangles, pictures %s, %.1f MB" % (j["accessors"][p["attributes"]["POSITION"]]["count"], j["accessors"][p["indices"]]["count"] // 3, [i["name"] for i in j["images"]], len(d) / 1e6))
