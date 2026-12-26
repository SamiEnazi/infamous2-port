# the files to share, from the full model: blender -b full/boltaction.blend --python export.py -- <folder>
import bpy, sys, os
D = os.path.abspath(sys.argv[sys.argv.index("--") + 1]); G = bpy.data.objects["Bolt Action"]
bpy.ops.object.select_all(action="DESELECT"); G.select_set(True); bpy.context.view_layer.objects.active = G
bpy.ops.export_scene.fbx(filepath=os.path.join(D, "boltaction.fbx"), use_selection=True, path_mode="RELATIVE", mesh_smooth_type="FACE", use_tspace=True, apply_scale_options="FBX_SCALE_UNITS")
for im in bpy.data.images:
    if im.name.startswith("Bolt Action"): im.scale(2048, 2048); im.pack()
bpy.ops.export_scene.gltf(filepath=os.path.join(D, "boltaction.glb"), use_selection=True, export_format="GLB")
