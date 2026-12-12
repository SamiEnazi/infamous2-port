@echo off
rem Setup without Setup.exe: the install window (tools\setup.ps1, a plain script): choose your game, Install, Play.
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\setup.ps1" %*
if errorlevel 1 pause
