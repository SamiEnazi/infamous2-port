# studio pictures of the finished model: blender -b <coleray.blend> --python shots.py -- <out prefix> <views> [width height samples]
import bpy, sys, os, math
from mathutils import Vector
a = sys.argv[sys.argv.index("--") + 1:]; out = os.path.abspath(a[0]); W, H, N = (int(x) for x in (a[2:5] if len(a) > 4 else (1000, 700, 48)))
sc = bpy.context.scene; sc.render.engine = "CYCLES"; cy = sc.cycles; cy.samples = N; cy.use_denoising = True; cy.max_bounces = 5
pr = bpy.context.preferences.addons["cycles"].preferences
for kind in ("OPTIX", "CUDA"):
    try: pr.compute_device_type = kind; pr.get_devices()
    except Exception: continue
    if any(d.type == kind for d in pr.devices):
        for d in pr.devices: d.use = d.type == kind
        cy.device = "GPU"; break
sc.view_settings.view_transform = "AgX"; sc.view_settings.look = "AgX - Medium High Contrast"
w = bpy.data.worlds.new("studio"); sc.world = w; w.use_nodes = True; t = w.node_tree; bg = t.nodes["Background"]     # a soft sky inside a dark room
g = t.nodes.new("ShaderNodeTexCoord"); s = t.nodes.new("ShaderNodeSeparateXYZ"); r = t.nodes.new("ShaderNodeValToRGB"); t.links.new(g.outputs["Generated"], s.inputs[0]); t.links.new(s.outputs[2], r.inputs[0])
r.color_ramp.elements[0].color = (.035, .04, .05, 1); r.color_ramp.elements[1].color = (.55, .62, .75, 1); r.color_ramp.elements[0].position = .35; lp = t.nodes.new("ShaderNodeLightPath"); mx = t.nodes.new("ShaderNodeMix"); mx.data_type = "RGBA"
t.links.new(lp.outputs["Is Camera Ray"], mx.inputs[0]); t.links.new(r.outputs[0], mx.inputs[6]); mx.inputs[7].default_value = (.018, .021, .027, 1); t.links.new(mx.outputs[2], bg.inputs[0])
def light(at, size, power, colour=(1, 1, 1), to=(.13, 0, .08)):
    l = bpy.data.lights.new("l", "AREA"); l.size = size; l.energy = power; l.color = colour; o = bpy.data.objects.new("l", l); sc.collection.objects.link(o); o.location = at; o.rotation_euler = (Vector(to) - Vector(at)).to_track_quat("-Z", "Y").to_euler()
for m in (1, -1): light((.25, -.55 * m, .55), .35, 7, (1, .93, .84)); light((.6, -.35 * m, -.05), .25, 2.2, (.7, .85, 1))
light((-.6, 0, .45), .4, 6, (.6, .78, 1)); light((.1, 0, .8), .5, 4)
if os.environ.get("DIFFUSE"):                                                       # as the game draws it: one picture (colour x shade + glow), nothing that shines
    G = bpy.data.objects["ColeRay"]; t = G.data.materials[0].node_tree; I = {n.image.name.split()[-1].split(".")[0].replace("coleray_", ""): n for n in t.nodes if n.type == "TEX_IMAGE"}; L = t.links
    s_ = t.nodes.new("ShaderNodeSeparateColor"); L.new(I["orm"].outputs[0], s_.inputs[0]); p = t.nodes.new("ShaderNodeMath"); p.operation = "POWER"; L.new(s_.outputs[0], p.inputs[0]); p.inputs[1].default_value = .8
    a_ = t.nodes.new("ShaderNodeVectorMath"); a_.operation = "SCALE"; L.new(I["basecolor"].outputs[0], a_.inputs[0]); k = t.nodes.new("ShaderNodeMath"); k.operation = "MULTIPLY"; k.inputs[1].default_value = 1.15; L.new(p.outputs[0], k.inputs[0]); L.new(k.outputs[0], a_.inputs["Scale"])
    e_ = t.nodes.new("ShaderNodeVectorMath"); e_.operation = "SCALE"; L.new(I["emissive"].outputs[0], e_.inputs[0]); e_.inputs["Scale"].default_value = 1.5; u = t.nodes.new("ShaderNodeVectorMath"); L.new(a_.outputs[0], u.inputs[0]); L.new(e_.outputs[0], u.inputs[1])
    d = t.nodes.new("ShaderNodeBsdfDiffuse"); L.new(u.outputs[0], d.inputs[0]); mx = next(n for n in t.nodes if n.type == "MIX_SHADER"); L.new(d.outputs[0], mx.inputs[1])
    for l in list(sc.objects):
        if l.type == "LIGHT": l.data.energy *= 1.5; l.data.color = (1, 1, 1); l.data.use_shadow = False
    sc.view_settings.view_transform = "Standard"; sc.view_settings.look = "None"
cam = bpy.data.objects.new("cam", bpy.data.cameras.new("cam")); sc.collection.objects.link(cam); sc.camera = cam
c = (.132, 0, .055)
V = {"right": (( .132, -2, .07), c, 13.5), "left": ((.132, 2, .07), c, 13.5), "front34": ((.86, -.66, .36), (.145, 0, .062), 24), "back34": ((-.52, -.56, .42), (.115, 0, .07), 27), "backleft": ((-.52, .5, .36), (.11, 0, .07), 28), "low": ((.76, .5, -.08), (.14, 0, .06), 27),
     "tube": ((-.02, -.40, .26), (.112, 0, .093), 26), "rear": ((-.38, -.17, .20), (-.02, 0, .092), 24), "dish": ((.66, -.22, .2), (.30, 0, .092), 24), "sign": ((-.06, -.4, .12), (-.01, 0, .092), 24), "valve": ((-.08, .4, .15), (.0, 0, .092), 24), "grip": ((-.22, .3, .06), (0, 0, .005), 26)}
V.update({"cover": ((.37, -1.04, .30), (.133, 0, .063), 25.5), "cover2": ((-.42, .86, .32), (.128, 0, .052), 28), "side": ((.132, -1.9, .10), (.132, 0, .055), 13.8), "back": ((-.70, -.27, .40), (.085, 0, .062), 41), "fp": ((-.30, .10, .24), (.12, 0, .085), 48), "far": ((-1.6, -.62, .75), (.1, 0, .05), 20), "top": ((-.18, -.22, .72), (.13, 0, .05), 29), "under": ((.38, -.55, -.46), (.13, 0, .05), 29)})
if a[1].startswith("turn"):                                                         # once round it: turn<number of pictures>
    n = int(a[1][4:])
    for i in range(n):
        g = 2 * math.pi * i / n - 1.0; V["t%03d" % i] = ((.132 + 1.15 * math.cos(g), 1.15 * math.sin(g), .27), (.132, 0, .055), 29)
    a[1] = ",".join("t%03d" % i for i in range(n)); lights = [o for o in sc.objects if o.type == "LIGHT"]
for k in a[1].split(","):
    e, to, fov = V[k]; e, to = Vector(e), Vector(to); cam.location = e; cam.rotation_euler = (to - e).to_track_quat("-Z", "Y").to_euler(); cam.data.angle = math.radians(fov); cam.data.clip_start = .01
    sc.render.resolution_x, sc.render.resolution_y = W, H; sc.render.filepath = "%s_%s.png" % (out, k); bpy.ops.render.render(write_still=True)
