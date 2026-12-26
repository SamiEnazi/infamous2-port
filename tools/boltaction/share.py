# the .blend to share, from the full one: blender -b full/boltaction.blend --python share.py -- <file>   (no path of this PC in it)
import bpy, sys
out = sys.argv[sys.argv.index("--") + 1]
for im in bpy.data.images:
    if im.source == "FILE" and im.packed_file:
        n = im.name.split(".")[0]
        f = bpy.path.basename(im.filepath_raw) or n + ".png"
        im.filepath = "//textures/" + f
        for p in im.packed_files: p.filepath = "//textures/" + f
for s in bpy.data.scenes: s.render.filepath = "//"
G = bpy.data.objects["Bolt Action"]; d = [max(v[i] for v in G.bound_box) - min(v[i] for v in G.bound_box) for i in range(3)]
print("SIZE", [round(v * 100, 1) for v in d], "units", bpy.context.scene.unit_settings.scale_length)
print("OBJECTS", len(bpy.data.objects), sorted({o.type for o in bpy.data.objects}), [c.name for c in bpy.data.collections], "TEXTS", [t.name for t in bpy.data.texts], "LIBS", len(bpy.data.libraries), "FONTS", [f.name for f in bpy.data.fonts])
print("IMAGES", [(i.name, i.filepath, tuple(i.size), bool(i.packed_file)) for i in bpy.data.images])
def lay(c):
    if c.collection.name == "Bolt Action - parts": c.exclude = True; print("PARTS excluded from view")
    for k in c.children: lay(k)
lay(bpy.context.view_layer.layer_collection)
for sc in bpy.data.screens:                                            # opens with the colours on, the gun in the middle
    for ar in sc.areas:
        for sp in ar.spaces:
            if sp.type == "VIEW_3D":
                sp.shading.type = "MATERIAL"; sp.clip_start = .002; r = sp.region_3d
                if r: r.view_location = (.31, 0, .05); r.view_distance = 1.6; r.view_perspective = "PERSP"
for o in bpy.data.objects: o.select_set(False)
bpy.ops.wm.save_as_mainfile(filepath=out, check_existing=False, compress=False, relative_remap=False)
d = open(out, "rb").read()                                              # Blender writes the user's own folder into the file browser's place: out
import re
n = 0
for m in re.finditer(rb"[A-Z]:\\Users\\[^\x00]*", d): d = d[:m.start()] + b"//" + bytes(m.end() - m.start() - 2) + d[m.end():]; n += 1
open(out, "wb").write(d); print("own folders taken out", n)
