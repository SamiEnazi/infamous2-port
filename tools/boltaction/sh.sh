#!/bin/bash
# sh.sh <blend> <name> <views>: studio pictures on one sheet, local/<name>.png
cd "$(dirname "$0")"; "/c/Program Files/Blender Foundation/Blender 5.3/blender.exe" -b "$1" --python shots.py -- "local/$2" "$3" ${4:-1000} ${5:-700} ${6:-48} 2>&1 | grep -A8 "Traceback" | head -20
python - "$2" "$3" ${4:-1000} ${5:-700} <<'P'
import sys; from PIL import Image
n=sys.argv[2].split(','); w,h=int(sys.argv[3]),int(sys.argv[4]); c=2 if len(n)>1 else 1; r=-(-len(n)//c); W=Image.new('RGB',(w*c,h*r))
for i,k in enumerate(n): W.paste(Image.open('local/%s_%s.png'%(sys.argv[1],k)).convert('RGB'),((i%c)*w,(i//c)*h))
W.save('local/%s.png'%sys.argv[1])
P
