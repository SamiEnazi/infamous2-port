#!/bin/bash
# p.sh <parts.blend> <folder> <size> <samples>
cd "$(dirname "$0")"; "/c/Program Files/Blender Foundation/Blender 5.3/blender.exe" -b $1 --python paint.py -- $2 "Bolt Action" $3 $4 > local/$2.log 2>&1; grep -A14 "^\[paint\|Traceback\|Error" local/$2.log | grep "^\[paint\|rror\|line"| cut -c1-180
