#!/bin/bash
# everything from nothing: the parts, the full gun (4K pictures), the game's gun (1024), its file, the pictures. About 8 minutes.
cd "$(dirname "$0")"; B="/c/Program Files/Blender Foundation/Blender 5.3/blender.exe"; mkdir -p local pictures
./b.sh a.blend 1; ./b.sh g.blend 0.5                                   # build.py: the parts
./p.sh a.blend full 4096 32; ./p.sh g.blend game 1024 48               # paint.py: one object, its skin and its pictures
"$B" -b full/m16hz.blend --python share.py -- m16hz.blend; rm -f full/m16hz.blend full/m16hz.glb
python measure.py                                                      # m16hz.json, and a check of what moves
"$B" -b m16hz.blend --python shots.py -- local/final cover,left,back 1920 1200 64
"$B" -b --factory-startup --python shots.py -- local/gamef cover 1920 1200 64 game/m16hz.glb
python bloom.py local/final_cover.png pictures/cover.png; python bloom.py local/final_left.png pictures/side.png; python bloom.py local/final_back.png pictures/back.png; python bloom.py local/gamef_cover.png pictures/game.png
