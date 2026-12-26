#!/bin/bash
cd "$(dirname "$0")"; "/c/Program Files/Blender Foundation/Blender 5.3/blender.exe" -b --factory-startup --python build.py -- ${1:-a.blend} ${2:-1} 2>&1 | grep -A14 "Traceback\|PARTS\|Error"
