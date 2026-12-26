# studio pictures of the finished model: blender -b <m16hz.blend> --python shots.py -- <out prefix> <views> [width height samples]
import bpy, sys, os, math
from mathutils import Vector
a = sys.argv[sys.argv.index("--") + 1:]; out = os.path.abspath(a[0]); W, H, N = (int(x) for x in (a[2:5] if len(a) > 4 else (1000, 700, 48)))
if len(a) > 5:                                                                       # the game's .glb itself: blender -b --factory-startup --python shots.py -- <out prefix> <views> w h samples <file.glb>
    for o in list(bpy.data.objects): bpy.data.objects.remove(o)
    bpy.ops.import_scene.gltf(filepath=os.path.abspath(a[5]))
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
M = Vector((.13, 0, .04)); BIG = 2.45                                                   # the lamps of the small gun's studio, moved out as far as this gun is longer
def light(at, size, power, colour=(1, 1, 1)):
    at = M + (Vector(at) - Vector((.08, 0, .04))) * BIG; l = bpy.data.lights.new("l", "AREA"); l.size = size * BIG; l.energy = power * BIG * BIG; l.color = colour; o = bpy.data.objects.new("l", l); sc.collection.objects.link(o); o.location = at; o.rotation_euler = (M - at).to_track_quat("-Z", "Y").to_euler()
for m in (1, -1): light((.25, -.55 * m, .55), .35, 7, (1, .93, .84)); light((.6, -.35 * m, -.05), .25, 2.2, (.7, .85, 1))
light((-.6, .25, .45), .4, 3.5, (.6, .78, 1)); light((.1, 0, .8), .5, 4)
cam = bpy.data.objects.new("cam", bpy.data.cameras.new("cam")); sc.collection.objects.link(cam); sc.camera = cam
c = (.132, 0, .035)
V = {"right": ((.132, -4, .06), c, 12.2), "left": ((.132, 4, .06), c, 12.2), "cover": ((1.02, -1.10, .36), (.165, 0, .030), 28.5), "cover2": ((-.72, 1.36, .50), (.120, 0, .035), 28), "back": ((-.92, -.52, .50), (.10, -.01, .045), 25), "backleft": ((-.80, .62, .42), (.06, 0, .05), 26),
     "fp": ((-.34, .13, .24), (.24, -.03, .06), 48), "rear": ((-.36, -.17, .27), (-.02, 0, .09), 34), "mid": ((.27, -.62, .20), (.165, 0, .055), 26), "midl": ((.02, .60, .20), (.10, 0, .065), 30), "front": ((.80, -.46, .28), (.40, 0, .085), 24), "stock": ((-.52, .30, .20), (-.17, 0, .06), 32),
     "body": ((.0, -.46, .15), (.015, 0, .075), 26), "bodyl": ((-.03, .46, .17), (.01, 0, .08), 26), "meter": ((-.34, .02, .22), (-.05, 0, .12), 21), "top": ((-.35, -.35, 1.3), (.14, 0, .05), 30), "under": ((.6, -.9, -.65), (.15, 0, .03), 32), "far": ((-3.2, -1.1, 1.0), (.1, 0, 0), 20)}
if a[1].startswith("turn"):                                                         # once round it: turn<number of pictures>
    n = int(a[1][4:])
    for i in range(n):
        g = 2 * math.pi * i / n - 1.0; V["t%03d" % i] = ((.14 + 1.75 * math.cos(g), 1.75 * math.sin(g), .42), (.14, 0, .036), 28)
    a[1] = ",".join("t%03d" % i for i in range(n)); lights = [o for o in sc.objects if o.type == "LIGHT"]
for k in a[1].split(","):
    e, to, fov = V[k]; e, to = Vector(e), Vector(to); cam.location = e; cam.rotation_euler = (to - e).to_track_quat("-Z", "Y").to_euler(); cam.data.angle = math.radians(fov); cam.data.clip_start = .01
    sc.render.resolution_x, sc.render.resolution_y = W, H; sc.render.filepath = "%s_%s.png" % (out, k); bpy.ops.render.render(write_still=True)
