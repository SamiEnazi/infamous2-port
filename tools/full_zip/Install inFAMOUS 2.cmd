@echo off
rem Opens the install window: tools\setup.ps1, a plain script you can read. No administrator rights are needed.
rem "-ExecutionPolicy Bypass" is for this one start only: Windows does not run script files by double-click otherwise.
title inFAMOUS 2 PC port - install
echo The install window opens in a moment. Keep this black window open until it is done.
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\setup.ps1" %*
if errorlevel 1 pause
