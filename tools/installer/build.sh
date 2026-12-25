#!/bin/sh
# Builds the native installer window on Linux into work/installer. Needs a C++17 compiler, pkg-config and SDL3's
# development files (SDL3_CFLAGS / SDL3_LIBS instead of pkg-config, when SDL3 is the port's own build in deps).
set -e
cd "$(dirname "$0")"
imgui=../../engine/third_party/imgui
out=../../work/installer
mkdir -p "$out"
cflags=${SDL3_CFLAGS-$(pkg-config --cflags sdl3)}
libs=${SDL3_LIBS-$(pkg-config --libs sdl3)}
# shellcheck disable=SC2086
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -DNDEBUG -DIMGUI_DISABLE_DEMO_WINDOWS -DIMGUI_DISABLE_DEBUG_TOOLS \
    -DIMGUI_DISABLE_FILE_FUNCTIONS -DIMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS -isystem "$imgui" $cflags \
    main.cpp steps.cpp plan.cpp settings.cpp comic.cpp fonts.cpp render_sdl.cpp lang.cpp ../../engine/libs/video/vk_overlay_lang.cpp "$imgui"/imgui.cpp "$imgui"/imgui_draw.cpp "$imgui"/imgui_tables.cpp \
    "$imgui"/imgui_widgets.cpp -o "$out/inFAMOUS 2" $libs
echo "Built $out/inFAMOUS 2"
