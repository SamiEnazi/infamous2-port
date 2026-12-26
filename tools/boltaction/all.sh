#!/bin/bash
# all.sh: everything again from nothing: the parts, the paint, the game's file, its .json, the pictures
cd "$(dirname "$0")"; mkdir -p local pictures
./b.sh a.blend 1; ./b.sh g.blend 0.5; ./p.sh g.blend game 1024 48; ./p.sh a.blend full 4096 24; python make_json.py
"/c/Program Files/Blender Foundation/Blender 5.3/blender.exe" -b full/boltaction.blend --python share.py -- "$(pwd -W)/boltaction.blend" 2>&1 | grep "SIZE\|PARTS\|IMAGES\|own folders\|rror"
./sh.sh full/boltaction.blend f cover,side,back 1920 1200 64; ./sh_glb.sh game/boltaction.glb fg cover 1920 1200 64
for k in cover side back; do python bloom.py local/f_$k.png pictures/$k.png; done; python bloom.py local/fg_cover.png pictures/game.png
