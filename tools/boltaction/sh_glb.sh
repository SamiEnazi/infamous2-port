#!/bin/bash
# sh_glb.sh <x.glb> <name> <views> w h samples: the same studio, for a finished .glb
cd "$(dirname "$0")"; "/c/Program Files/Blender Foundation/Blender 5.3/blender.exe" -b --factory-startup --python-expr "import bpy; bpy.ops.wm.read_factory_settings(use_empty=True); bpy.ops.preferences.addon_enable(module='io_scene_gltf2') if 'io_scene_gltf2' not in bpy.context.preferences.addons else None; bpy.ops.import_scene.gltf(filepath='$1')" --python shots.py -- "local/$2" "$3" ${4:-1000} ${5:-700} ${6:-48} 2>&1 | grep -A8 "Traceback" | head -20
