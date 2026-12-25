@echo off
rem Builds "inFAMOUS 2.exe" (the installer and launcher) into work\installer, with SDL3.dll beside it.
rem Needs Visual Studio 2022 (C++) and SDL3's development files in deps\ (tools\fetch_deps.ps1).
rem SDL3.dll is loaded at its first use (/DELAYLOAD), so that the program can say in plain words when it is missing.
rem /Brepro: the same source and compiler give the same file, byte for byte.
rem "build.cmd pictures" makes the test build in work\installer-pictures, which can also save pictures of its pages.
rem No packing, no obfuscation: the exe is what the compiler and the linker write.
setlocal
cd /d "%~dp0"
set "IMGUI=..\..\engine\third_party\imgui"
set "SDL="
for /d %%d in (..\..\deps\SDL3-*) do if exist "%%d\include\SDL3\SDL.h" set "SDL=%%d"
if not defined SDL echo SDL3's development files are missing: run tools\fetch_deps.ps1 & exit /b 1
if not defined VCINSTALLDIR call :env || exit /b 1
set "OUT=..\..\work\installer"
if "%~1"=="pictures" set "OUT=..\..\work\installer-pictures"
if not exist "%OUT%\obj" mkdir "%OUT%\obj"
rem the defines leave out the parts of ImGui this window has no use for (its demo, debug tools, files, shell, clipboard)
set "DEFS=/DNDEBUG /DUNICODE /D_UNICODE /DIMGUI_DISABLE_DEMO_WINDOWS /DIMGUI_DISABLE_DEBUG_TOOLS /DIMGUI_DISABLE_FILE_FUNCTIONS /DIMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS /DIMGUI_DISABLE_WIN32_FUNCTIONS /D_CRT_SECURE_NO_WARNINGS"
if "%~1"=="pictures" set "DEFS=%DEFS% /DINF2_PICTURES"
rc /nologo /fo "%OUT%\obj\installer.res" installer.rc || exit /b 1
cl /nologo /std:c++17 /O2 /MT /EHsc /GS /guard:cf /W4 /wd4127 /utf-8 /Brepro /MP %DEFS% /external:W0 /external:I "%IMGUI%" /external:I "%SDL%\include" ^
   /Fo"%OUT%\obj\\" /Fe"%OUT%\inFAMOUS 2.exe" ^
   main.cpp steps.cpp plan.cpp settings.cpp comic.cpp fonts.cpp render_sdl.cpp lang.cpp ..\..\engine\libs\video\vk_overlay_lang.cpp ^
   "%IMGUI%\imgui.cpp" "%IMGUI%\imgui_draw.cpp" "%IMGUI%\imgui_tables.cpp" "%IMGUI%\imgui_widgets.cpp" "%OUT%\obj\installer.res" ^
   /link /Brepro /SUBSYSTEM:WINDOWS /MANIFEST:NO /OPT:REF /OPT:ICF /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /guard:cf /DELAYLOAD:SDL3.dll "%SDL%\lib\x64\SDL3.lib" user32.lib delayimp.lib || exit /b 1
copy /y "%SDL%\lib\x64\SDL3.dll" "%OUT%\" >nul || exit /b 1
for %%f in ("%OUT%\inFAMOUS 2.exe") do echo Built "%%~ff" (%%~zf bytes)
exit /b 0
:env
set "VSW=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VS="
if exist "%VSW%" for /f "usebackq delims=" %%i in (`"%VSW%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS echo Visual Studio's C++ compiler was not found. & exit /b 1
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
exit /b %errorlevel%
