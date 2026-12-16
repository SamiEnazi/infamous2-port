@echo off
rem RecompLauncher starts this file (recomplauncher.json, "prepare" and "start"). It only runs tools\recomplauncher.ps1,
rem a plain script you can read, with what it was given:
rem   RecompLauncher.cmd --prepare --game=<your game> [--rap=<file>] [--disc-key=<file>]   builds the game from your copy
rem   RecompLauncher.cmd --play                                                            starts it
rem Without anything after it: the install window, as Setup.cmd.
rem "-ExecutionPolicy Bypass" is for this one start only: Windows does not run script files otherwise. Nothing is changed
rem in Windows, and no administrator rights are needed.
title inFAMOUS 2 PC port
set "INF2_PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
if "%~1"=="" goto window
if not exist "%~dp0tools\recomplauncher.ps1" goto missing
if /i "%~1"=="--play" goto play

"%INF2_PS%" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0tools\recomplauncher.ps1" %*
rem tools\recomplauncher.ps1 never ends with 1 here: PowerShell does, when it was not allowed to run the script
if %ERRORLEVEL% equ 1 exit /b 83
exit /b %ERRORLEVEL%

:play
rem RecompLauncher gives a game's program a window of its own (its setup step gets none), and this one has nothing to show
"%INF2_PS%" -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "%~dp0tools\recomplauncher.ps1" %*
exit /b %ERRORLEVEL%

:window
"%INF2_PS%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\setup.ps1"
exit /b %ERRORLEVEL%

:missing
echo The port's files are missing from this folder (tools\recomplauncher.ps1). Install it again.
exit /b 70
