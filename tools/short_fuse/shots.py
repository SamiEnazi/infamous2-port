# studio pictures of the finished model: blender -b <short_fuse.blend> --python shots.py -- <out prefix> <views> [width height samples]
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
def light(at, size, power, colour=(1, 1, 1), to=(.08, 0, .04)):
    l = bpy.data.lights.new("l", "AREA"); l.size = size; l.energy = power; l.color = colour; o = bpy.data.objects.new("l", l); sc.collection.objects.link(o); o.location = at; o.rotation_euler = (Vector(to) - Vector(at)).to_track_quat("-Z", "Y").to_euler()
for m in (1, -1): light((.25, -.55 * m, .55), .35, 7, (1, .93, .84)); light((.6, -.35 * m, -.05), .25, 2.2, (.7, .85, 1))
light((-.6, 0, .45), .4, 6, (.6, .78, 1)); light((.1, 0, .8), .5, 4)
cam = bpy.data.objects.new("cam", bpy.data.cameras.new("cam")); sc.collection.objects.link(cam); sc.camera = cam
c = (.09, 0, .035)
V = {"right": ((.09, -2, .05), c, 11), "left": ((.09, 2, .05), c, 11), "front34": ((.68, -.55, .28), (.105, 0, .04), 23), "back34": ((-.46, -.56, .33), (.09, 0, .045), 24), "backleft": ((-.46, .5, .26), (.09, 0, .04), 25), "low": ((.62, .42, -.06), (.1, 0, .04), 24),
     "hero": ((.52, -.62, .17), (.105, 0, .042), 21), "drum": ((.16, -.34, .16), (.045, 0, .082), 22), "side": ((-.06, -.36, .13), (-.005, 0, .075), 20), "gauge": ((-.02, .33, .12), (.005, 0, .08), 20), "fork": ((.42, -.22, .13), (.19, 0, .08), 24), "grip": ((-.22, .3, .06), (0, 0, .005), 26)}
V.update({"cover": ((.56, -.74, .2), (.104, 0, .036), 29), "cover2": ((-.40, .78, .26), (.098, 0, .036), 30), "cover3": ((.62, .60, .06), (.104, 0, .036), 30), "top": ((-.18, -.22, .62), (.1, 0, .05), 27), "under": ((.35, -.5, -.42), (.1, 0, .03), 27)})
if a[1].startswith("turn"):                                                         # once round it: turn<number of pictures>
    n = int(a[1][4:])
    for i in range(n):
        g = 2 * math.pi * i / n - 1.0; V["t%03d" % i] = ((.104 + 1.04 * math.cos(g), 1.04 * math.sin(g), .22), (.104, 0, .036), 27)
    a[1] = ",".join("t%03d" % i for i in range(n)); lights = [o for o in sc.objects if o.type == "LIGHT"]
for k in a[1].split(","):
    e, to, fov = V[k]; e, to = Vector(e), Vector(to); cam.location = e; cam.rotation_euler = (to - e).to_track_quat("-Z", "Y").to_euler(); cam.data.angle = math.radians(fov); cam.data.clip_start = .01
    sc.render.resolution_x, sc.render.resolution_y = W, H; sc.render.filepath = "%s_%s.png" % (out, k); bpy.ops.render.render(write_still=True)
