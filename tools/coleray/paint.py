# Paints the parts, joins them into one object and bakes its pictures. All patterns are made here by rules: no picture is loaded.
#   blender -b <parts.blend> --python paint.py -- <out folder> <name> <picture size> [samples]
import bpy, bmesh, sys, os, math, time, random
from mathutils import Vector
from mathutils.bvhtree import BVHTree
A = sys.argv[sys.argv.index("--") + 1:]; DIR, NAME, SIZE = os.path.abspath(A[0]), A[1], int(A[2]); SAMPLES = int(A[3]) if len(A) > 3 else 24
os.makedirs(DIR, exist_ok=True); T0 = time.time(); say = lambda *a: print("[paint %5.1f]" % (time.time() - T0), *a, flush=True)
GAME = SIZE <= 1024                                              # a game has no light from the glass: it is painted on what stands near
SC = bpy.context.scene; PARTS = [o for o in bpy.data.objects if o.type == "MESH"]; CLEAR = [o for o in PARTS if o.name.startswith("clear glass")]; PARTS = [o for o in PARTS if o not in CLEAR]
for o in CLEAR: o.hide_render = True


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
    def far(s, x, y, z):                                           # how far (cm) from a place
        v = s.t.nodes.new("ShaderNodeVectorMath"); v.operation = "DISTANCE"; s.t.links.new(s.o, v.inputs[0]); v.inputs[1].default_value = (x, y, z); return v.outputs["Value"]
    def lit(s, x, y, z, size):                                     # how much light a glowing ball of that size throws here
        v = s.t.nodes.new("ShaderNodeVectorMath"); v.operation = "SUBTRACT"; v.inputs[0].default_value = (x, y, z); s.t.links.new(s.o, v.inputs[1]); u = s.t.nodes.new("ShaderNodeVectorMath"); u.operation = "NORMALIZE"; s.t.links.new(v.outputs[0], u.inputs[0])
        g = s.t.nodes.new("ShaderNodeNewGeometry"); d = s.t.nodes.new("ShaderNodeVectorMath"); d.operation = "DOT_PRODUCT"; s.t.links.new(g.outputs["Normal"], d.inputs[0]); s.t.links.new(u.outputs[0], d.inputs[1])
        q = s.m("MINIMUM", s.m("DIVIDE", size, s.far(x, y, z)), 1.0); return s.mul(s.m("MAXIMUM", s.step(d.outputs["Value"], -.25, .9), 0.0), s.mul(q, q))
    def hid(s, dist, inside=False):
        n = s.t.nodes.new("ShaderNodeAmbientOcclusion"); n.samples = 12; n.inside = inside; n.inputs["Distance"].default_value = dist; return s.sub(1.0, n.outputs["AO"])


CH = {}                                                        # material -> its channels


def make(name, base, under="8c8f94", metal=0.0, under_metal=1.0, rough=0.5, under_rough=0.35, wear=0.5, dirt=0.6, grime="1d1610", vary=0.25, edge=0.12, scratch=0.4, bump=0.35, extra=None, inner=False):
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
    ao = n.hid(2.2) if not inner else 0.0
    if dirt:
        d = n.mul(n.step(n.add(n.mul(ao, 1.25), n.mul(n.sub(mid, .5), 1.0)), .42, 1.0), dirt); c = n.mix(d, c, lin(grime)); r = n.lerp(d, r, .85); k = n.mul(k, n.sub(1.0, n.mul(d, .85)))
    if GAME and metal > .2 and not inner:                                                        # nor does it mirror a sky: metal is painted a little darker below, as if it did
        g_ = n.t.nodes.new("ShaderNodeNewGeometry"); z_ = n.t.nodes.new("ShaderNodeSeparateXYZ"); n.t.links.new(g_.outputs["Normal"], z_.inputs[0]); f_ = n.step(n.add(z_.outputs[2], n.mul(n.sub(mid, .5), .7)), -.8, 1.0, .46, 1.0)
        c = n.mix(n.mul(k, n.sub(1.0, f_)), c, tuple(x * .12 for x in lin(base)[:3]) + (1,))
    if GAME and glow is None:                                                                    # the tube's and the ball's light on everything near
        a, b_ = n.mul(n.lit(10.7, 0, 9.5, 4.1), n.step(n.z, 4.95, 5.5)), n.lit(31.6, 0, 9.5, 2.6); q = n.t.nodes.new("ShaderNodeVectorMath"); q.operation = "SCALE"
        n.put(q.inputs[0], n.mix(.45, c, lin("8f86ff"))); n.t.links.new(n.mul(n.mul(n.add(a, b_), n.sub(1.0, n.mul(ao, .7))), .22 if not inner else .3), q.inputs["Scale"]); t_ = n.t.nodes.new("ShaderNodeVectorMath"); t_.operation = "MULTIPLY"; n.t.links.new(q.outputs[0], t_.inputs[0]); t_.inputs[1].default_value = (.5, .45, 1.0); glow = t_.outputs[0]
    r = n.m("MINIMUM", n.m("MAXIMUM", r, .08), .97)
    b = n.t.nodes.new("ShaderNodeBsdfPrincipled"); bv = n.t.nodes.new("ShaderNodeBevel"); bv.inputs["Radius"].default_value = .035; bv.samples = 6
    bu = n.t.nodes.new("ShaderNodeBump"); bu.inputs["Distance"].default_value = .05; n.put(bu.inputs["Height"], h); n.t.links.new(bv.outputs[0], bu.inputs["Normal"])
    n.put(b.inputs["Base Color"], c); n.put(b.inputs["Roughness"], r); n.put(b.inputs["Metallic"], k); n.t.links.new(bu.outputs[0], b.inputs["Normal"])
    if glow is not None: n.put(b.inputs["Emission Color"], glow); b.inputs["Emission Strength"].default_value = 1.0
    out = n.t.nodes.new("ShaderNodeOutputMaterial"); n.t.links.new(b.outputs[0], out.inputs[0])
    orm = n.t.nodes.new("ShaderNodeCombineColor"); n.put(orm.inputs[0], n.m("MAXIMUM", n.sub(1.0, n.mul(ao, 1.15)), 0.0) if not inner else 1.0); n.put(orm.inputs[1], r); n.put(orm.inputs[2], k)
    em = n.t.nodes.new("ShaderNodeEmission"); CH[m] = dict(t=n.t, out=out, bsdf=b, em=em, color=c, orm=orm.outputs[0], glow=glow if glow is not None else (0, 0, 0, 1))


def veins(n, at=0.0, thick=0.05, scale=1.3):                      # thin lines where a noise crosses its middle
    v = n.noise(scale, 3, .55, (.55, 1.25, 1.25), at, .8); return n.step(n.m("ABSOLUTE", n.sub(v, .5)), 0.0, thick, 1.0, 0.0)


def bolt(n, seed, wild, times=3, round_=4.15, scale=1.5):         # how far (cm) a point of the glass is from the nearest bolt
    t = n.mul(n.round, float(times)); cell = n.m("FLOOR", t); f = n.sub(n.sub(t, cell), .5)
    v = n.t.nodes.new("ShaderNodeCombineXYZ"); n.put(v.inputs[0], n.mul(n.x, 1.0)); n.put(v.inputs[1], n.add(n.mul(cell, 13.7), seed)); n.put(v.inputs[2], n.mul(n.part, 91.0))
    k = n.t.nodes.new("ShaderNodeTexNoise"); n.t.links.new(v.outputs[0], k.inputs["Vector"]); k.inputs["Scale"].default_value = scale; k.inputs["Detail"].default_value = 4; k.inputs["Roughness"].default_value = .62
    return n.mul(n.m("ABSOLUTE", n.sub(f, n.mul(n.sub(k.outputs[0], .5), wild))), round_ / times)


def fuse(n, q):                                                    # Short Fuse's glass, as it is there
    d, e = bolt(n, 3.0, 1.9), bolt(n, 47.0, 2.6); gate = n.step(n.noise(.9, 1, .5, (1, .2, .2), 11.0), .46, .56)
    core = n.m("MAXIMUM", n.step(d, .02, .085, 1, 0), n.mul(n.mul(n.step(e, .01, .055, 1, 0), gate), .75)); halo = n.m("MAXIMUM", n.step(d, 0, .55, 1, 0), n.mul(n.mul(n.step(e, 0, .28, 1, 0), gate), .6))
    end = n.step(n.m("ABSOLUTE", n.sub(n.x, -.5)), .7, 1.3); g = n.mix(n.mul(halo, .85), lin("06263f"), lin("1682d6")); g = n.mix(n.mul(end, .45), g, lin("49bdf5")); g = n.mix(core, g, lin("f4fdff"))
    return dict(c=n.mix(core, n.mix(halo, lin("0d3350"), lin("2a7fb8")), lin("d8f4ff")), r=.1, k=0.0, h=0.0, glow=g)


def scaled(n, c, f):
    s = n.t.nodes.new("ShaderNodeVectorMath"); s.operation = "SCALE"; n.put(s.inputs[0], c); n.put(s.inputs["Scale"], f); return s.outputs[0]


def bulb(n, q):                                                    # the far wall of the bulb: violet haze, bright behind the spark, and lightning that crawls on the glass
    mid = n.step(n.far(10.7, 0, 9.5), 3.9, 7.6, 1, .25); a = n.step(n.noise(.55, 3, .6, None, 2.0), .3, .75); d, e = bolt(n, 3.0, 2.2, 5, 21.0, .55), bolt(n, 47.0, 3.0, 4, 21.0, .8); gate = n.step(n.noise(.5, 1, .5, None, 11.0), .44, .58)
    core = n.m("MAXIMUM", n.step(d, .03, .13, 1, 0), n.mul(n.mul(n.step(e, .015, .085, 1, 0), gate), .8)); halo = n.m("MAXIMUM", n.step(d, 0, 1.0, 1, 0), n.mul(n.mul(n.step(e, 0, .6, 1, 0), gate), .7))
    g = n.mix(n.mul(mid, n.lerp(a, .25, 1.0)), lin("090216"), lin("2f0f8a")); g = n.mix(n.mul(halo, .6), g, lin("5531dd")); g = n.mix(n.mul(core, n.lerp(mid, .45, .95)), g, lin("d9d4ff"))
    return dict(c=n.mix(core, n.mix(halo, lin("150b40"), lin("4a3fc0")), lin("dcdcff")), r=.12, k=0.0, h=0.0, glow=g)


def window(n, q):                                                  # behind the fan: the light he would rather not look into
    v = veins(n, 4.0, .028, .42); f = n.far(-4.72, 0, 9.5); g = n.mix(n.step(f, 1.0, 3.2), lin("4430c4"), lin("1a084e")); g = n.mix(n.mul(n.step(q["mid"], .35, .7), .6), g, lin("0b0426")); return dict(c=lin("1c1560"), r=.15, k=0.0, h=0.0, glow=n.mix(n.mul(v, .75), g, lin("9b8cff")))


def arc(n, q): return dict(c=lin("dfe2ff"), glow=lin("e6e8ff"), k=0.0)
def ball(n, q):                                                    # where the shot grows: black, cracked, white-hot where the lightning strikes it
    v = veins(n, 9.0, .016, .8); hot = n.step(n.add(n.x, n.mul(n.sub(q["mid"], .5), .5)), 31.95, 32.8, 1, 0); g = n.mix(v, lin("0a0520"), lin("8d86ff")); return dict(c=lin("07060d"), r=.12, k=0.0, h=n.mul(v, -.3), glow=n.mix(hot, g, lin("e4e6ff")))
def hotcopper(n, q):                                               # the anode glows round the place the spark hits
    f = n.add(n.far(12.75, 0, 9.5), n.mul(n.sub(q["mid"], .5), .5)); g = n.mix(n.step(f, .7, 1.75), lin("ff7a2a"), (0, 0, 0, 1)); g = n.mix(n.step(f, .62, .95), lin("ffd9a8"), g); return dict(c=n.mix(n.step(f, 1.3, 2.6), lin("6a2f3f"), q["c"]), glow=n.mix(.25, g, (0, 0, 0, 1)))
def hotsteel(n, q):
    f = n.far(8.0, 0, 9.5); return dict(glow=n.mix(n.step(f, .75, 1.35), lin("c4bfff"), lin("05030c")))
def mirror(n, q):                                                  # the headlight's chrome: burnt in rings round the middle
    f = n.add(n.m("SQRT", n.add(n.mul(n.y, n.y), n.mul(n.sub(n.z, 9.5), n.sub(n.z, 9.5)))), n.mul(n.sub(q["mid"], .5), 1.6)); c = n.mix(n.step(f, 3.6, 4.7, .8, 0), q["c"], lin("a98a4c")); c = n.mix(n.step(f, 3.0, 3.9, .8, 0), c, lin("5a4a86")); c = n.mix(n.step(f, 2.3, 3.1, .85, 0), c, lin("2f3f7a")); s = n.step(f, 1.5, 2.5, .9, 0)
    return dict(c=n.mix(s, c, lin("16131a")), r=n.lerp(s, q["r"], .75))
def beaten(n, q):                                                  # lead: beaten into shape, dull, with white bloom in the hollows
    v = n.noise(1.15, 2, .4, None, 7.0); b = n.mul(n.step(n.add(q["mid"], n.mul(n.sub(.5, v), .8)), .56, .82), .45); return dict(c=n.mix(b, q["c"], lin("a3a9ab")), h=n.add(q["h"], n.mul(v, 1.6)), r=n.lerp(b, q["r"], .85))
def chipped(n, q):                                                 # enamel: rust in the chips, a dark ring round them, runs below
    g = n.mul(n.step(n.noise(1.0, 5, .62, (1.6, 1.6, .28), 5.0), .52, .72), .5); m = q["mid"]; p = n.add(n.mul(m, .8), n.add(n.mul(n.noise(.42, 2, .5, None, 31.0), .62), n.mul(n.step(rad(n), 5.9, 6.8), .07))); b = n.step(p, .80, .825); rg = n.step(p, .785, .80)
    c = n.mix(n.mul(g, n.sub(1.0, q["w"])), q["c"], lin("7a5230")); c = n.mix(rg, c, lin("2b2a2c")); c = n.mix(b, c, n.mix(n.step(q["fine"], .4, .6), lin("7a3c1a"), lin("3f2416"))); return dict(c=c, r=n.lerp(b, n.lerp(g, q["r"], .6), .9), h=n.sub(q["h"], n.mul(rg, .3)))
def hide(n, q): return dict(c=n.mix(n.mul(n.step(q["mid"], .5, .75), .4), q["c"], lin("7b5a43")), h=n.add(q["h"], n.mul(n.noise(5.0, 5, .65), .5)))
def curled(n, q): return dict(c=n.mix(n.mul(n.step(q["fine"], .5, .7), .25), q["c"], lin("8f7646")), h=n.add(q["h"], n.mul(n.noise(2.2, 3, .6, (3, 1, 1)), .3)))
def glint(n, q): return dict(c=lin("5c5ab8"), glow=lin("4b42b8"), k=0.0)
def cloth(n, q):
    a, b = n.mul(n.along, 13.0), n.mul(n.round, 8 * 6.28318); s = n.mul(n.m("SINE", n.add(a, b)), n.m("SINE", n.sub(a, b)))
    f = n.step(n.m("SINE", n.add(n.mul(n.along, 6.5), n.mul(n.round, 6.28318 * 2))), .72, .85)
    return dict(c=n.mix(n.mul(n.step(s, -.3, .5), .55), n.mix(f, q["c"], lin("c9912b")), lin("0c0b0a")), h=n.add(q["h"], n.mul(s, -.45)), r=.85)
def rad(n): d = n.sub(n.z, 9.5); return n.m("SQRT", n.add(n.mul(n.y, n.y), n.mul(d, d)))
def heat(n, q):                                                   # steel that has been hot: straw, blue, soot towards the ball
    t = n.add(rad(n), n.mul(n.sub(q["mid"], .5), 1.8)); c = n.mix(n.step(t, 4.2, 5.4, .75, 0), q["c"], lin("a9793a")); c = n.mix(n.step(t, 3.4, 4.4, .8, 0), c, lin("5b3a6e")); c = n.mix(n.step(t, 2.6, 3.6, .85, 0), c, lin("2c5fa0"))
    s = n.step(t, 1.0, 2.2, .8, 0); return dict(c=n.mix(s, c, lin("1a1716")), r=n.lerp(s, q["r"], .75))
def hazard(n, q):                                                 # the end plates: a border of yellow and black, brushed on by hand, half worn off
    a, b = n.m("ABSOLUTE", n.y), n.m("ABSOLUTE", n.sub(n.z, 9.5)); e = n.m("MAXIMUM", n.m("MAXIMUM", a, b), n.mul(n.add(a, b), .7071)); w = n.mul(n.sub(q["mid"], .5), .35)
    on = n.mul(n.step(n.add(e, w), 4.02, 4.09), n.sub(1.0, n.m("MINIMUM", n.add(q["w"], n.step(n.add(q["mid"], n.mul(q["big"], .5)), .84, .88)), 1.0))); g = n.step(n.m("SINE", n.mul(n.add(n.add(n.y, n.z), n.add(n.mul(n.x, 1.0), w)), 4.4)), -.12, .12)
    q.update(rust(n, q)); return dict(c=n.mix(on, q["c"], n.mix(g, lin("141312"), lin("d1930f"))), k=n.mul(q["k"], n.sub(1.0, on)), r=n.lerp(on, q["r"], .5), h=n.add(q["h"], n.mul(on, .12)))
def bead(n, q):
    c = n.mix(n.step(q["mid"], .4, .6), q["c"], lin("6d5a34")); return dict(c=n.mix(n.mul(n.step(q["mid"], .55, .7), .8), c, lin("34507f")), h=n.add(q["h"], n.mul(n.m("SINE", n.mul(n.along, 60.0)), .15)))
def coil(n, q):
    g = n.mul(n.step(n.add(q["mid"], n.mul(n.sub(n.hid(.5), .5), .6)), .55, .8), .55); return dict(c=n.mix(g, q["c"], lin("4f7a63")), k=n.mul(q["k"], n.sub(1.0, n.mul(g, .7))), r=n.lerp(g, q["r"], .75))
def rust(n, q):
    g = n.mul(n.step(n.add(q["mid"], n.mul(q["big"], .4)), .80, .92), .7); return dict(c=n.mix(g, q["c"], lin("6b3a1c")), k=n.mul(q["k"], n.sub(1.0, n.mul(g, .9))), r=n.lerp(g, q["r"], .9), h=n.add(q["h"], n.mul(g, .1)))
def tape(n, q): return dict(c=n.mix(n.mul(n.step(q["mid"], .52, .75), .35), q["c"], lin("5a554d")), h=n.add(q["h"], n.mul(n.noise(3.0, 5, .6, (1, 1, 5)), .5)))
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
make("scratched", "b9bec4", metal=.6, wear=0, dirt=0, rough=.35, bump=.05)
make("gauge face", "e6dcb8", wear=0, dirt=.3, rough=.5, bump=.03, extra=paper)
make("bakelite", "3a1c12", "6b4632", metal=0, under_metal=0, rough=.3, under_rough=.6, wear=.4, dirt=.5)
make("black tape", "1b1b1d", "4c4a47", metal=0, under_metal=0, rough=.62, under_rough=.8, wear=.32, dirt=.35, grime="3a332a", scratch=0, extra=tape)
make("cloth cable", "2b2521", wear=0, dirt=.4, rough=.85, extra=cloth)
make("red wire", "8e1510", wear=0, dirt=.5, rough=.38, bump=.1)
make("black wire", "161618", wear=0, dirt=.35, rough=.4, bump=.1, grime="3a332a")
make("fuse glass", "2a80b0", wear=0, dirt=0, extra=fuse)
make("lead", "666d76", "b4b9bf", metal=.35, under_metal=.8, rough=.58, under_rough=.35, wear=.5, dirt=.7, vary=.4, scratch=.9, bump=.5, extra=beaten)
make("enamel", "cdbd90", "4a4744", metal=0, under_metal=.4, rough=.3, under_rough=.6, wear=.42, dirt=.75, grime="2a1f14", scratch=.7, vary=.3, extra=chipped)
make("mirror", "b9bdc4", "7e7468", metal=1, rough=.16, under_rough=.5, wear=.3, dirt=.45, scratch=.6, vary=.15, bump=.25, extra=mirror)
make("blade", "80858c", "d2d5d9", metal=1, rough=.34, under_rough=.2, wear=.6, dirt=.5, scratch=.9)
make("plate steel", "6c7075", "c9ccd0", metal=1, rough=.42, under_rough=.24, wear=.6, dirt=.65, extra=hazard)
make("leather", "41210f", "8f6a4e", metal=0, under_metal=0, rough=.55, under_rough=.7, wear=.4, dirt=.5, grime="180f0a", scratch=.3, vary=.4, extra=hide)
make("patch", "1c1c1f", "55524d", metal=0, under_metal=0, rough=.6, under_rough=.8, wear=.25, dirt=.2, grime="3a332a", scratch=.2, extra=tape)
make("paper tape", "dcc68c", "a98f58", metal=0, under_metal=0, rough=.75, under_rough=.8, wear=.2, dirt=.5, scratch=0, bump=.2, extra=curled)
make("cord", "1a1a1d", wear=0, dirt=.35, rough=.32, bump=.05, grime="3a332a")
make("inner copper", "8f4a28", "e8a277", metal=1, rough=.32, under_rough=.2, wear=.3, dirt=0, edge=0, vary=.35, extra=hotcopper, inner=True)
make("inner steel", "1d1d24", "5a5b66", metal=.0, under_metal=.3, rough=.5, under_rough=.2, wear=.3, dirt=0, edge=0, extra=hotsteel, inner=True)
make("tube glass", "2a1a80", wear=0, dirt=0, extra=bulb, inner=True)
make("window", "2a2080", wear=0, dirt=0, extra=window, inner=True)
make("arc", "dfe2ff", wear=0, dirt=0, extra=arc, inner=True)
make("ball", "07060d", wear=0, dirt=0, extra=ball, inner=True)
make("glint", "5c5ab8", wear=0, dirt=0, extra=glint, inner=True)
left = [m.name for m in bpy.data.materials if m.users and m not in CH and m.name != "clear glass"]; assert not left, left


# ---- one object: copy, take away what nobody can see, lay the skin out flat --------------------------------------------------------------
WANT = {"dish mirror": .8, "dish shell": .95, "lead trough": .65, "grip tape": .7, "grip core": .4, "grip": .8, "butt": .55, "lanyard": .4, "trigger guard": .6, "trigger": .8, "cord": .5, "sign bolt": 1.0, "sign": 1.45, "name": 1.7, "rotor": 1.35, "motor window": .9, "motor bell": 1.0, "frame box": 1.15,
        "frame beam": .5, "gauge": 1.5, "wheel": 1.3, "valve": 1.1, "fuse": 1.5, "sight": 1.1, "arm": .75, "cooler": .8, "weld": .8, "glint": .3, "tally": .8, "sheet bolt": .7, "spark": .6, "strap": .85, "cage": .85, "red wire": .7, "black wire": .7, "insulator": .85, "tube glass": .95, "anode": 1.1, "cathode": 1.0}       # how sharp a part's picture is, beside the others
bpy.ops.object.select_all(action="DESELECT"); C = []
for o in PARTS:
    c = o.copy(); c.data = o.data.copy(); SC.collection.objects.link(c); C.append(c)
    for q in ("st",):
        if q not in c.data.uv_layers: c.data.uv_layers.new(name=q)
    w = next((v for k, v in WANT.items() if o.name.startswith(k)), 1.0); a = c.data.attributes.new("want", "FLOAT", "FACE"); a.data.foreach_set("value", [w] * len(c.data.polygons))
    if "ring" not in c.data.attributes: c.data.attributes.new("ring", "INT", "FACE")
    c.data.uv_layers.new(name="UVMap"); c.data.uv_layers.active = c.data.uv_layers["UVMap"]; c.data.uv_layers["UVMap"].active_render = True
    c.select_set(True)
bpy.context.view_layer.objects.active = C[0]; bpy.ops.object.join(); G = bpy.context.view_layer.objects.active; G.name = NAME; G.data.name = NAME
bm = bmesh.new(); bm.from_mesh(G.data); bmesh.ops.triangulate(bm, faces=[f for f in bm.faces if len(f.verts) > 4]); bm.faces.ensure_lookup_table(); bm.normal_update()
shell = [i for i, m in enumerate(G.data.materials) if m.name == "tube glass"]; b2 = bm.copy(); bmesh.ops.delete(b2, geom=[f for f in b2.faces if f.material_index in shell], context="FACES"); tree = BVHTree.FromBMesh(b2); b2.free(); rnd = random.Random(5); DIRS = []
while len(DIRS) < 160:
    v = Vector((rnd.gauss(0, 1), rnd.gauss(0, 1), rnd.gauss(0, 1)))
    if v.length > .01: DIRS.append(v.normalized())
def seen(f):
    n = f.normal; mid = f.calc_center_median(); V = [v.co for v in f.verts]; P = [mid] + [mid.lerp(v, .9) for v in V] + [mid.lerp((V[k] + V[k - 1]) / 2, .9) for k in range(len(V))]
    for _ in range(min(300, int(f.calc_area() / .04))):                         # a large face: a place every 2 mm
        k = rnd.randrange(1, len(V) - 1); a, b = rnd.random(), rnd.random(); a, b = (1 - a, 1 - b) if a + b > 1 else (a, b); P.append(V[0] + (V[k] - V[0]) * a + (V[k + 1] - V[0]) * b)
    for p in P:
        p = p + n * .003
        for d in DIRS:
            if d.dot(n) > .02 and tree.ray_cast(p, d, 60.0)[0] is None: return True
    return False
tape = [i for i, m in enumerate(G.data.materials) if m.name in ("leather", "tube glass")]                       # (its folds are narrow: a hole there would show)
gone = [f for f in bm.faces if f.material_index not in tape and not seen(f)]; say("faces", len(bm.faces), "of them never seen", len(gone)); bmesh.ops.delete(bm, geom=gone, context="FACES")
bmesh.ops.triangulate(bm, faces=bm.faces); bm.to_mesh(G.data); bm.free()
ring = G.data.attributes["ring"]
def pick(want):
    bpy.ops.object.mode_set(mode="OBJECT"); v = [0] * len(G.data.polygons); G.data.attributes["ring"].data.foreach_get("value", v); G.data.polygons.foreach_set("select", [bool(x) == want for x in v]); G.data.update(); bpy.ops.object.mode_set(mode="EDIT")
bpy.ops.object.mode_set(mode="EDIT"); bpy.ops.mesh.select_mode(type="FACE")
pick(False); bpy.ops.uv.smart_project(angle_limit=math.radians(62), island_margin=.001)
pick(True); bpy.ops.uv.unwrap(method="ANGLE_BASED", margin=.001)
bpy.ops.mesh.select_all(action="SELECT"); bpy.ops.uv.select_all(action="SELECT"); bpy.ops.uv.average_islands_scale(); bpy.ops.object.mode_set(mode="OBJECT")
bm = bmesh.new(); bm.from_mesh(G.data); L_ = bm.loops.layers.uv["UVMap"]; W_ = bm.faces.layers.float["want"]; bm.faces.ensure_lookup_table(); got = set()            # each island by its part's weight
for f in bm.faces:
    if f.index in got: continue
    isle, todo = [], [f]; got.add(f.index)
    while todo:
        g = todo.pop(); isle.append(g)
        for l in g.loops:
            for o in l.edge.link_loops:
                if o.face.index not in got and (o.link_loop_next[L_].uv - l[L_].uv).length < 1e-6 and (o[L_].uv - l.link_loop_next[L_].uv).length < 1e-6: got.add(o.face.index); todo.append(o.face)
    w = max(g[W_] for g in isle)
    if GAME:                                                       # what looks forward or down is seldom seen by him who holds it
        m = sum((g.normal * g.calc_area() for g in isle), Vector()) / max(1e-9, sum(g.calc_area() for g in isle)); m = max(m.dot(Vector(v).normalized()) for v in ((-.8, -.35, .5), (-.75, .35, .55), (-.2, -1, .2))); m = min(1, max(0, (m + .45) / .75)); w *= .58 + .42 * m
    for g in isle:
        for l in g.loops: l[L_].uv = l[L_].uv * w
bm.to_mesh(G.data); bm.free(); bpy.ops.object.mode_set(mode="EDIT"); bpy.ops.mesh.select_all(action="SELECT"); bpy.ops.uv.select_all(action="SELECT"); say("unwrapped")
bpy.ops.uv.pack_islands(rotate=True, scale=True, margin_method="FRACTION", margin=3.0 / SIZE, shape_method="CONCAVE"); bpy.ops.object.mode_set(mode="OBJECT"); say("packed")
uv = G.data.uv_layers["UVMap"].data; area = 0.0; world = 0.0
for p in G.data.polygons:
    a, b, c = (uv[i].uv for i in p.loop_indices); area += abs((b - a).cross(c - a)) / 2; world += p.area
say("skin fills %.0f%% of the picture, %.0f cm2, %.0f points a cm" % (area * 100, world, SIZE * math.sqrt(area / world)))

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
    f = os.path.join(DIR, "%s_%s.png" % (NAME.lower().replace(" ", "_"), what)); im.filepath_raw = f; im.file_format = "PNG"; im.save(); IM[what] = im; say("baked", what)
    for q in CH.values(): q["t"].nodes.remove(q.pop("img")); q["t"].links.new(q["bsdf"].outputs[0], q["out"].inputs[0])
bake("basecolor", "EMIT", False, "color"); bake("orm", "EMIT", True, "orm"); bake("emissive", "EMIT", False, "glow"); bake("normal", "NORMAL", True)

# ---- its one material ----------------------------------------------------------------------------------------------------------------------
M = bpy.data.materials.new(NAME); M.use_nodes = True; t = M.node_tree; b = t.nodes["Principled BSDF"]; L = t.links
def pic(what, y):
    n = t.nodes.new("ShaderNodeTexImage"); n.image = IM[what]; n.location = (-700, y); return n.outputs[0]
L.new(pic("basecolor", 500), b.inputs["Base Color"]); s = t.nodes.new("ShaderNodeSeparateColor"); s.location = (-350, 200); L.new(pic("orm", 200), s.inputs[0]); L.new(s.outputs[1], b.inputs["Roughness"]); L.new(s.outputs[2], b.inputs["Metallic"])
nm = t.nodes.new("ShaderNodeNormalMap"); nm.location = (-350, -400); nm.uv_map = "UVMap"; L.new(pic("normal", -400), nm.inputs["Color"]); L.new(nm.outputs[0], b.inputs["Normal"])
L.new(pic("emissive", -100), b.inputs["Emission Color"]); b.inputs["Emission Strength"].default_value = 2.5
g = bpy.data.node_groups.new("glTF Material Output", "ShaderNodeTree"); g.interface.new_socket("Occlusion", in_out="INPUT", socket_type="NodeSocketFloat"); gn = t.nodes.new("ShaderNodeGroup"); gn.node_tree = g; gn.location = (300, -300); L.new(s.outputs[0], gn.inputs[0])
me = G.data; me.materials.clear(); me.materials.append(M); me.polygons.foreach_set("material_index", [0] * len(me.polygons))
for a in ("part", "ring", "want"): me.attributes.remove(me.attributes[a])
me.uv_layers.remove(me.uv_layers["st"]); me.update()
M.use_backface_culling = True; G.scale = (.01, .01, .01); bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)              # metres, as every program expects
for im in IM.values(): im.pack()
col = bpy.data.collections.get("ColeRay - parts"); bpy.context.view_layer.layer_collection.children[col.name].exclude = True
f = os.path.join(DIR, NAME.lower().replace(" ", "_") + ".glb")
bpy.ops.object.select_all(action="DESELECT"); G.select_set(True); bpy.ops.export_scene.gltf(filepath=f, use_selection=True, export_format="GLB", export_yup=True, export_tangents=False)
import json, struct
d = open(f, "rb").read(); j = json.loads(d[20:20 + struct.unpack_from("<I", d, 12)[0]]); p = j["meshes"][0]["primitives"][0]
say("glb: %d points, %d triangles, pictures %s, %.1f MB" % (j["accessors"][p["attributes"]["POSITION"]]["count"], j["accessors"][p["indices"]]["count"] // 3, [i["name"] for i in j["images"]], len(d) / 1e6))
# in Blender's own pictures the back of a face is not there either, as in a game (the bulb is made of its far wall); and, for the pictures only, a real clear glass round it
out = next(n for n in t.nodes if n.type == "OUTPUT_MATERIAL"); ge = t.nodes.new("ShaderNodeNewGeometry"); tr = t.nodes.new("ShaderNodeBsdfTransparent"); mx = t.nodes.new("ShaderNodeMixShader"); ge.location, tr.location, mx.location, out.location = (50, 300), (50, 200), (320, 200), (520, 200)
L.new(ge.outputs["Backfacing"], mx.inputs[0]); L.new(b.outputs[0], mx.inputs[1]); L.new(tr.outputs[0], mx.inputs[2]); L.new(mx.outputs[0], out.inputs[0])
for o in CLEAR:
    g = o.copy(); g.data = o.data.copy(); g.name = g.data.name = NAME + " glass (Blender only)"; SC.collection.objects.link(g); g.data.transform(__import__("mathutils").Matrix.Scale(.01, 4)); g.hide_render = False
    m = bpy.data.materials.new("clear glass over it"); m.use_nodes = True; q = m.node_tree; q.nodes.clear(); lw = q.nodes.new("ShaderNodeFresnel"); lw.inputs[0].default_value = 1.45; gl = q.nodes.new("ShaderNodeBsdfGlossy"); gl.inputs["Roughness"].default_value = .03; tr = q.nodes.new("ShaderNodeBsdfTransparent"); tr.inputs[0].default_value = (.93, .93, 1, 1)
    ge = q.nodes.new("ShaderNodeNewGeometry"); ma = q.nodes.new("ShaderNodeMath"); ma.operation = "MULTIPLY"; iv = q.nodes.new("ShaderNodeMath"); iv.operation = "SUBTRACT"; iv.inputs[0].default_value = 1.0; q.links.new(ge.outputs["Backfacing"], iv.inputs[1]); q.links.new(lw.outputs[0], ma.inputs[0]); q.links.new(iv.outputs[0], ma.inputs[1])
    mx = q.nodes.new("ShaderNodeMixShader"); oo = q.nodes.new("ShaderNodeOutputMaterial"); q.links.new(ma.outputs[0], mx.inputs[0]); q.links.new(tr.outputs[0], mx.inputs[1]); q.links.new(gl.outputs[0], mx.inputs[2]); q.links.new(mx.outputs[0], oo.inputs[0]); g.data.materials.clear(); g.data.materials.append(m)
bpy.ops.wm.save_as_mainfile(filepath=os.path.join(DIR, NAME.lower().replace(" ", "_") + ".blend"), check_existing=False, compress=True)
