# studio pictures of the finished model: blender -b <boltaction.blend> --python shots.py -- <out prefix> <views> [width height samples]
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
def light(at, size, power, colour=(1, 1, 1), to=(.3, 0, .06)):
    l = bpy.data.lights.new("l", "AREA"); l.size = size; l.energy = power; l.color = colour; o = bpy.data.objects.new("l", l); sc.collection.objects.link(o); o.location = at; o.rotation_euler = (Vector(to) - Vector(at)).to_track_quat("-Z", "Y").to_euler()
for m in (1, -1): light((.95, -1.35 * m, 1.35), .8, 30, (1, .93, .84)); light((-.55, -1.25 * m, .9), .7, 17, (1, .95, .88)); light((1.3, -.8 * m, -.35), .6, 7, (.7, .85, 1))
light((-1.2, 0, .95), .8, 17, (.6, .78, 1)); light((.3, 0, 1.7), 1.2, 14)
cam = bpy.data.objects.new("cam", bpy.data.cameras.new("cam")); sc.collection.objects.link(cam); sc.camera = cam
c = (.31, 0, .055)
V = {"right": ((.31, -4, .055), c, 18.2), "side": ((.31, -4, .055), c, 18.2), "left": ((.31, 4, .055), c, 18.2), "cover": ((1.52, -1.12, .46), (.41, 0, .10), 33), "cover2": ((-.72, 1.45, .50), (.23, 0, .05), 40), "back": ((-1.02, -.56, .55), (.165, 0, .0), 36),
     "low": ((1.35, .95, -.1), (.36, 0, .05), 33), "breech": ((.10, -.56, .24), (.035, 0, .092), 31), "breechl": ((.0, .56, .22), (.035, 0, .09), 31), "coil": ((.30, -.52, .24), (.20, 0, .09), 30), "stock": ((-.26, -.52, .22), (-.18, 0, .06), 32), "stringp": ((.78, -.56, .24), (.52, 0, .08), 36),
     "muzzle": ((1.06, -.34, .2), (.78, 0, .09), 34), "eye": ((-.32, -.10, .25), (.06, -.01, .13), 38), "scope": ((.42, -.44, .30), (.12, 0, .15), 32), "fore": ((.46, -.52, .16), (.34, 0, .06), 32), "forel": ((.30, .56, .12), (.25, 0, .06), 38), "top": ((.1, -.25, 1.5), (.3, 0, .05), 44)}
if a[1].startswith("turn"):                                                         # once round it: turn<number of pictures>
    n = int(a[1][4:])
    for i in range(n):
        g = 2 * math.pi * i / n - 1.0; V["t%03d" % i] = ((.31 + 1.9 * math.cos(g), 1.9 * math.sin(g), .45), (.31, 0, .05), 36)
    a[1] = ",".join("t%03d" % i for i in range(n)); lights = [o for o in sc.objects if o.type == "LIGHT"]
for k in a[1].split(","):
    e, to, fov = V[k]; e, to = Vector(e), Vector(to); cam.location = e; cam.rotation_euler = (to - e).to_track_quat("-Z", "Y").to_euler(); cam.data.angle = math.radians(fov); cam.data.clip_start = .01
    sc.render.resolution_x, sc.render.resolution_y = W, H; sc.render.filepath = "%s_%s.png" % (out, k); bpy.ops.render.render(write_still=True)
