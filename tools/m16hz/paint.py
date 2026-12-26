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


def bolt(n, seed, wild, times=3, way=None, scale=1.5, girth=4.15):                                  # how far (cm) a point of the glass is from the nearest bolt
    t = n.mul(n.round, float(times)); cell = n.m("FLOOR", t); f = n.sub(n.sub(t, cell), .5)
    v = n.t.nodes.new("ShaderNodeCombineXYZ"); n.put(v.inputs[0], n.x if way is None else way); n.put(v.inputs[1], n.add(n.mul(cell, 13.7), seed)); n.put(v.inputs[2], n.mul(n.part, 91.0))
    k = n.t.nodes.new("ShaderNodeTexNoise"); n.t.links.new(v.outputs[0], k.inputs["Vector"]); k.inputs["Scale"].default_value = scale; k.inputs["Detail"].default_value = 3; k.inputs["Roughness"].default_value = .62
    return n.mul(n.m("ABSOLUTE", n.sub(f, n.mul(n.sub(k.outputs[0], .5), wild))), girth / times)


def lit(n, colour, by):
    s = n.t.nodes.new("ShaderNodeVectorMath"); s.operation = "SCALE"; n.t.links.new(colour, s.inputs[0]); n.put(s.inputs["Scale"], by); return s.outputs[0]
def valve(n, q):                                                    # great glass valves: a bright pool at the foot, bolts that climb from it to the neck, thinner ones that die on the way
    up = n.z; d = bolt(n, 3.0, 1.75, 3, up, .62, 11.9); e = bolt(n, 47.0, 2.3, 5, up, .95, 11.9); gate = n.step(n.noise(.5, 1, .5, (.3, .3, 1), 11.0), .44, .56)
    core = n.m("MAXIMUM", n.step(d, .045, .15, 1, 0), n.mul(n.mul(n.step(e, .02, .09, 1, 0), gate), .8)); halo = n.m("MAXIMUM", n.step(d, 0, 1.15, 1, 0), n.mul(n.mul(n.step(e, 0, .55, 1, 0), gate), .6))
    pool = n.step(up, .0, 1.7, 1, 0); neck = n.step(up, 8.2, 9.8, 0, 1); end = n.m("MAXIMUM", pool, n.mul(neck, .8))
    g = n.mix(n.mul(halo, .8), lin("04182c"), lin("1476cc")); g = n.mix(n.mul(end, .42), g, lin("3fb4f2")); g = n.mix(core, g, lin("f4fdff"))
    return dict(c=n.mix(core, n.mix(halo, lin("0b2a44"), lin("2a7fb8")), lin("d8f4ff")), r=.1, k=0.0, h=0.0, glow=lit(n, g, n.add(.85, n.mul(n.part, .3))))
def arcrod(n, q):                                                   # the rod in the rings: dark steel with lightning crawling round it, brighter to the front
    d = bolt(n, 5.0, 2.2, 2, None, 1.1, 3.3); c = n.step(d, .03, .12, 1, 0); h = n.step(d, 0, .7, 1, 0); f = n.step(n.x, 28, 44, .55, 1.0)
    g = n.mix(h, lin("0a3a66"), lin("2b9be8")); g = n.mix(c, g, lin("f0fbff")); return dict(c=n.mix(h, lin("123a5a"), lin("5fb6e6")), k=0.0, r=.2, h=0.0, glow=lit(n, g, f))
def spark(n, q): return dict(c=lin("bfeeff"), glow=n.mix(n.step(n.x, 46.2, 48.4), lin("2aa7e8"), lin("e8fbff")), k=0.0)
def reed(n, q):                                                     # a swinging reed's end: it stands still for a moment at the top and at the bottom, so there it is brightest
    t = n.m("ABSOLUTE", n.sub(n.along, .5)); g = n.mix(n.step(t, .05, .48), lin("0b4f9c"), lin("52b9f7")); return dict(c=lin("bfeaff"), glow=g, k=0.0, r=.4, h=0.0)
def faint(n, q): return dict(glow=n.mix(.80, lin("d8d2b8"), (0, 0, 0, 1)))
def dial(n, q): return dict(k=1.0, glow=n.mix(n.step(n.hid(.6), .0, .5), lin("07131d"), lin("02060a")))
def button(n, q):                                                   # its rod is steel, its head red enamel
    f = n.step(n.x, -9.22, -9.18); return dict(c=n.mix(f, q["c"], lin("a4a8ae")), k=n.m("MAXIMUM", q["k"], f), r=n.lerp(f, q["r"], .25))
def ribs(n, q):                                                     # old rubber: grey with dust in the folds, worn dark where the hand lies
    g = n.mul(n.step(q["mid"], .48, .72), .45); return dict(c=n.mix(g, q["c"], lin("6b4a40")), h=n.add(q["h"], n.mul(n.noise(5.0, 4, .6), .3)))
def hide(n, q):                                                     # leather: fine cracks, a shine where a thousand rides have polished it
    v = n.t.nodes.new("ShaderNodeTexVoronoi"); v.feature = "DISTANCE_TO_EDGE"; v.inputs["Scale"].default_value = 3.2; n.t.links.new(n.o, v.inputs["Vector"]); k = n.step(v.outputs["Distance"], .0, .06, 1, 0)
    k = n.mul(k, n.step(n.noise(.5, 2, .5, None, 4.0), .42, .62)); m = n.mul(n.step(q["big"], .42, .66), .55)
    return dict(c=n.mix(n.mul(k, .7), n.mix(m, q["c"], lin("6e3d1f")), lin("120a06")), h=n.sub(q["h"], n.mul(k, .5)), r=n.lerp(m, q["r"], .30))
def zinc(n, q):                                                     # galvanised pipe: its flowers, grey and lighter grey
    v = n.t.nodes.new("ShaderNodeTexVoronoi"); v.inputs["Scale"].default_value = 1.7; n.t.links.new(n.o, v.inputs["Vector"]); s = n.t.nodes.new("ShaderNodeSeparateColor"); n.t.links.new(v.outputs["Color"], s.inputs[0]); f = s.outputs[0]
    z = rust(n, dict(q, c=n.mix(n.mul(f, .5), q["c"], lin("c3c8cb")), r=n.add(q["r"], n.mul(n.sub(f, .5), .16)))); return z
def wound(n, q):                                                    # the winding: wire beside wire
    w = n.m("ABSOLUTE", n.m("SINE", n.mul(n.z, 22.0))); z = coil(n, dict(q, h=n.add(q["h"], n.mul(w, .5)))); z["c"] = n.mix(n.step(w, .1, .5, .55, 0), z["c"], lin("2a120a")); return z
def cloth(n, q):
    a, b = n.mul(n.along, 13.0), n.mul(n.round, 8 * 6.28318); s = n.mul(n.m("SINE", n.add(a, b)), n.m("SINE", n.sub(a, b)))
    f = n.step(n.m("SINE", n.add(n.mul(n.along, 6.5), n.mul(n.round, 6.28318 * 2))), .72, .85)
    return dict(c=n.mix(n.mul(n.step(s, -.3, .5), .55), n.mix(f, q["c"], lin("c9912b")), lin("0c0b0a")), h=n.add(q["h"], n.mul(s, -.45)), r=.85)
def heat(n, q):                                                   # steel that has been hot: straw, purple, blue and, hottest, grey towards the tips
    t = n.add(n.x, n.mul(n.sub(q["mid"], .5), 4.5)); c = n.mix(n.step(t, 46.2, 48.2, 0, .75), q["c"], lin("a9793a")); c = n.mix(n.step(t, 48.2, 49.8, 0, .7), c, lin("5b3a6e")); c = n.mix(n.step(t, 49.9, 51.2, 0, .8), c, lin("3f74b0"))
    s = n.step(t, 51.6, 53.6, 0, .85); return dict(c=n.mix(s, c, lin("6d7680")), r=n.lerp(s, q["r"], .5))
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
make("winding", "a85a2c", "f0ad7f", metal=1, rough=.32, under_rough=.2, wear=.3, dirt=.6, grime="2a150b", vary=.35, extra=wound)
make("copper", "b4683c", "f0ad7f", metal=1, rough=.34, under_rough=.2, wear=.55, dirt=.6, grime="2a150b", vary=.35, extra=coil)
make("brass", "a57d36", "efd08a", metal=1, rough=.36, under_rough=.2, wear=.5, dirt=.65, grime="241a0c", vary=.35)
make("porcelain", "cfc3a4", "9c8058", metal=0, under_metal=0, rough=.16, under_rough=.75, wear=.34, dirt=1.0, grime="21180f", vary=.35, scratch=0, bump=.15, extra=drip)
make("yellow paint", "d99a12", "7e8186", metal=0, rough=.54, under_rough=.38, wear=.72, dirt=.8, grime="1f160b", scratch=.8, vary=.4, extra=plate)
make("black mark", "100e0d", "a87b1c", metal=0, under_metal=0, rough=.55, under_rough=.5, wear=.22, dirt=0, edge=0, scratch=.3, bump=.05)
make("red enamel", "9a120c", "2a1410", metal=0, under_metal=0, rough=.2, under_rough=.6, wear=.42, dirt=.45, scratch=.3)
make("red paint", "b01208", wear=0, dirt=0, rough=.4, bump=.03)
make("gauge face", "e6dcb8", wear=0, dirt=.3, rough=.5, bump=.03, extra=paper)
make("bakelite", "3a1c12", "6b4632", metal=0, under_metal=0, rough=.3, under_rough=.6, wear=.4, dirt=.5)
make("black tape", "1b1b1d", "4c4a47", metal=0, under_metal=0, rough=.62, under_rough=.8, wear=.32, dirt=.35, grime="3a332a", scratch=0, extra=tape)
make("cloth cable", "2b2521", wear=0, dirt=.4, rough=.85, extra=cloth)
make("red wire", "8e1510", wear=0, dirt=.5, rough=.38, bump=.1)
make("black wire", "161618", wear=0, dirt=.35, rough=.4, bump=.1, grime="3a332a")
make("valve glass", "2a80b0", wear=0, dirt=0, extra=valve)
make("spark", "bfeeff", wear=0, dirt=0, extra=spark)
make("arc rod", "30343b", wear=0, dirt=0, extra=arcrod)
make("reed", "bfeeff", wear=0, dirt=0, extra=reed)
make("reed white", "d9d3bb", wear=0, dirt=0, rough=.5, bump=.03, extra=faint)
make("scale white", "d9d3bb", wear=0, dirt=0, rough=.5, bump=.03, extra=faint)
make("meter face", "0c0d10", wear=0, dirt=0, rough=.22, bump=.05, vary=0, extra=dial)
make("plunger", "a3120b", "2a1410", metal=0, under_metal=0, rough=.2, under_rough=.6, wear=.3, dirt=.25, scratch=.3, extra=button)
make("red rubber", "4a1510", "231311", metal=0, under_metal=0, rough=.60, under_rough=.8, wear=.42, dirt=.95, grime="1c1310", vary=.45, scratch=0, extra=ribs)
make("leather", "3d2012", "8a5a34", metal=0, under_metal=0, rough=.46, under_rough=.65, wear=.5, dirt=.45, scratch=.5, bump=.3, extra=hide)
make("conduit", "8d9397", "c9ccd0", metal=1, rough=.40, under_rough=.26, wear=.35, dirt=.6, extra=zinc)
make("bright spring", "9a9ea4", "dfe2e6", metal=1, rough=.26, under_rough=.18, wear=.3, dirt=.6)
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
tree = BVHTree.FromBMesh(bm); rnd = random.Random(5); DIRS = []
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
tape = [i for i, m in enumerate(G.data.materials) if m.name == "black tape"]                       # (its folds are narrow: a hole there would show)
whole = bm.faces.layers.int["whole"]                                                       # (what moves shows later what it hides now)
gone = [f for f in bm.faces if not f[whole] and f.material_index not in tape and not seen(f)]; say("faces", len(bm.faces), "of them never seen", len(gone)); bmesh.ops.delete(bm, geom=gone, context="FACES")
bmesh.ops.triangulate(bm, faces=bm.faces); bm.to_mesh(G.data); bm.free()
ring = G.data.attributes["ring"]
def pick(want):
    bpy.ops.object.mode_set(mode="OBJECT"); v = [0] * len(G.data.polygons); G.data.attributes["ring"].data.foreach_get("value", v); G.data.polygons.foreach_set("select", [bool(x) == want for x in v]); G.data.update(); bpy.ops.object.mode_set(mode="EDIT")
bpy.ops.object.mode_set(mode="EDIT"); bpy.ops.mesh.select_mode(type="FACE")
pick(False); bpy.ops.uv.smart_project(angle_limit=math.radians(62), island_margin=.001)
pick(True); bpy.ops.uv.unwrap(method="ANGLE_BASED", margin=.001)
bpy.ops.mesh.select_all(action="SELECT"); bpy.ops.uv.select_all(action="SELECT"); bpy.ops.uv.average_islands_scale(); say("unwrapped")
# the player sees it from behind and above: what looks that way gets more of the picture, what looks down or forward less; and each part its own share
bpy.ops.object.mode_set(mode="OBJECT"); bm = bmesh.new(); bm.from_mesh(G.data); ul = bm.loops.layers.uv["UVMap"]; share = bm.faces.layers.float["share"]; stack = bm.faces.layers.int["stack"]; done = set(); isles = 0; first = {}; later = []; PIECES = []; tri = lambda f: abs((f.loops[1][ul].uv - f.loops[0][ul].uv).cross(f.loops[2][ul].uv - f.loops[0][ul].uv)) / 2
unit = math.sqrt(sum(tri(f) for f in bm.faces) / sum(f.calc_area() for f in bm.faces))          # the skin's size of one centimetre
for f0 in bm.faces:
    if f0.index in done: continue
    done.add(f0.index); isle = [f0]; todo = [f0]
    while todo:
        f = todo.pop()
        for l in f.loops:
            for o in l.link_loops_radial if hasattr(l, "link_loops_radial") else l.edge.link_loops:
                if o.face.index in done: continue
                a, b = (l[ul].uv, l.link_loop_next[ul].uv); c, d = (o[ul].uv, o.link_loop_next[ul].uv)
                if l.vert is not o.vert: c, d = d, c
                if (a - c).length < 1e-6 and (b - d).length < 1e-6: done.add(o.face.index); isle.append(o.face); todo.append(o.face)
    A = sum(f.calc_area() for f in isle) or 1; N = sum((f.normal * f.calc_area() for f in isle), Vector()) / A; X = sum(f.calc_center_median().x * f.calc_area() for f in isle) / A
    k = isle[0][share] * (1 + .30 * max(0, -N.x) + .22 * max(0, N.z) - .28 * max(0, -N.z) - .22 * max(0, N.x)) * (1.0 if X < 27 else .88); isles += 1
    L = [l for f in isle for l in f.loops]; m = sum((l[ul].uv for l in L), Vector((0, 0))) / len(L)
    if isle[0][stack]:                                                                                           # small marks of one colour: all on one little square
        e = max((l[ul].uv - m).length for l in L); w = isle[0][stack]
        for l in L: l[ul].uv = (l[ul].uv - m) / e * .5 * unit
        if w in first: later += [(f.index, w, [l[ul].uv / unit * 1.6 for l in f.loops]) for f in isle]
        else: first[w] = [f.index for f in isle]
    else:
        for l in L: l[ul].uv = m + (l[ul].uv - m) * k
    if not (isle[0][stack] and later and later[-1][0] == isle[-1].index): PIECES.append(([l.index for l in L], [tuple(range(i, i + 3)) for i in range(0, len(L), 3)]))
bm.to_mesh(G.data); bm.free(); say("islands", isles); skip = {i for i, _, _ in later}; G.data.polygons.foreach_set("select", [p.index not in skip for p in G.data.polygons]); G.data.update()
bpy.ops.object.mode_set(mode="EDIT"); bpy.ops.uv.select_all(action="SELECT")
bpy.ops.object.mode_set(mode="OBJECT")
def lay(grid=1024, pad=1.0 if SIZE < 2000 else .8):
    """puts the pieces of skin on the picture like a mover loads a van: the largest first, each where it fits lowest, tried in four directions; smaller and smaller until all are in"""
    import numpy as np
    uv = np.zeros(len(G.data.loops) * 2); G.data.uv_layers["UVMap"].data.foreach_get("uv", uv); uv = uv.reshape(-1, 2) / unit; P = []
    for L, T in PIECES:
        p = uv[L]; best = None
        for g in range(0, 90, 3):
            c, q = math.cos(math.radians(g)), math.sin(math.radians(g)); z = p @ np.array([[c, q], [-q, c]]); d = z.max(0) - z.min(0)
            if best is None or d[0] * d[1] < best[0] - 1e-9: best = (d[0] * d[1], z - z.min(0), d)
        P.append((L, T, best[1], best[2]))
    P.sort(key=lambda a: -(max(a[3]) * 3 + a[3][0] * a[3][1])); area = sum(abs(np.cross(z[t[1]] - z[t[0]], z[t[2]] - z[t[0]])) / 2 for L, T, z, d in P for t in T); fill = .80
    while True:
        k = grid * math.sqrt(fill / area); occ = np.zeros((grid, grid), np.float32); out = []; F = None
        for L, T, z, d in P:
            q = z * k + pad + .5; h, w = int(math.ceil(d[1] * k + 2 * pad + 1)), int(math.ceil(d[0] * k + 2 * pad + 1)); yy, xx = np.mgrid[0:h, 0:w] + .5; m = np.zeros((h, w), bool)
            for t in T:                                                       # every cell nearer than `pad` to the triangle
                a, b, c = (q[i] for i in t)
                if np.cross(b - a, c - a) < 0: b, c = c, b
                x0, x1, y0, y1 = (int(max(0, v)) for v in (min(a[0], b[0], c[0]) - pad - 1, max(a[0], b[0], c[0]) + pad + 2, min(a[1], b[1], c[1]) - pad - 1, max(a[1], b[1], c[1]) + pad + 2)); X, Y = xx[y0:y1, x0:x1], yy[y0:y1, x0:x1]; r = np.ones(X.shape, bool)
                for u, v in ((a, b), (b, c), (c, a)):
                    e = v - u; l = math.hypot(*e)
                    if l > 1e-9: r &= ((X - u[0]) * -e[1] + (Y - u[1]) * e[0]) / l >= -pad - .5
                m[y0:y1, x0:x1] |= r
            boxy = m.mean() > .85 or h * w < 220; got = None
            if boxy: S = np.pad(occ, ((1, 0), (1, 0))).cumsum(0).cumsum(1)
            elif F is None: F = np.fft.rfft2(occ)
            for turn in ((0, 1) if boxy else (0, 1, 2, 3)):
                M = np.rot90(m, turn); H, W = M.shape
                if H > grid or W > grid: continue
                if boxy: free = S[H:, W:] - S[:-H, W:] - S[H:, :-W] + S[:-H, :-W] < .5
                else: free = np.fft.irfft2(F * np.conj(np.fft.rfft2(M.astype(np.float32), (grid, grid))), (grid, grid))[:grid - H + 1, :grid - W + 1] < .5
                rows = free.any(1); y = int(rows.argmax())
                if not rows[y]: continue
                x = int(free[y].argmax()); s = (y + H * .5) * grid + x
                if got is None or s < got[0]: got = (s, turn, x, y, M)
            if got is None: break
            _, turn, x, y, M = got; H, W = M.shape; occ[y:y + H, x:x + W] += M; F = None
            for _ in range(turn): q = np.stack([q[:, 1], w - q[:, 0]], 1); w, h = h, w                # as rot90 turns the cells
            out.append((L, (q + (x, y)) / grid))
        if len(out) == len(P): break
        say("does not fit at %.2f (%d of %d in)" % (fill, len(out), len(P))); fill -= .04 if len(out) < len(P) * .5 else .02
    for L, q in out: uv[L] = q * unit
    G.data.uv_layers["UVMap"].data.foreach_set("uv", (uv / unit).reshape(-1)); say("laid out, %.2f full" % fill)
lay()
uv = G.data.uv_layers["UVMap"].data
for i, w, Q in later:                                                                                            # the marks go to the place their first one got
    a = [uv[k].uv for j in first[w] for k in G.data.polygons[j].loop_indices]; m = sum(a, Vector((0, 0))) / len(a); e = max((x - m).length for x in a)
    for k, q in zip(G.data.polygons[i].loop_indices, Q): uv[k].uv = m + q * e * .8
area = 0.0; world = 0.0
for p in G.data.polygons:
    if p.index in skip: continue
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
for a in ("part", "ring", "whole", "share", "stack"): me.attributes.remove(me.attributes[a])
me.uv_layers.remove(me.uv_layers["st"]); me.update()
G.scale = (.01, .01, .01); bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)              # metres, as every program expects
for im in IM.values(): im.pack()
col = bpy.data.collections.get(NAME + " - parts"); bpy.context.view_layer.layer_collection.children[col.name].exclude = True
bpy.ops.wm.save_as_mainfile(filepath=os.path.join(DIR, NAME.lower().replace(" ", "_") + ".blend"), check_existing=False, compress=True)
f = os.path.join(DIR, NAME.lower().replace(" ", "_") + ".glb")
bpy.ops.object.select_all(action="DESELECT"); G.select_set(True); bpy.ops.export_scene.gltf(filepath=f, use_selection=True, export_format="GLB", export_yup=True, export_tangents=False)
import json, struct
d = open(f, "rb").read(); j = json.loads(d[20:20 + struct.unpack_from("<I", d, 12)[0]]); p = j["meshes"][0]["primitives"][0]
say("glb: %d points, %d triangles, pictures %s, %.1f MB" % (j["accessors"][p["attributes"]["POSITION"]]["count"], j["accessors"][p["indices"]]["count"] // 3, [i["name"] for i in j["images"]], len(d) / 1e6))
