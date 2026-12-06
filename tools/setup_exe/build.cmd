@echo off
rem Builds Setup.exe (the beginner Setup wizard) into the repo root with the C# compiler that
rem ships with Windows (.NET Framework 4, C# 5). Double-click it or run it from anywhere.
setlocal
set "CSC=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if not exist "%CSC%" set "CSC=%WINDIR%\Microsoft.NET\Framework\v4.0.30319\csc.exe"
if not exist "%CSC%" goto nocsc
cd /d "%~dp0"
rem The fonts (SIL Open Font License, ..\..\assets\fonts\README.md) go inside the exe so it looks the same on every
rem Windows edition and under Wine/Proton. A missing one only warns: Setup then uses the Windows font it replaced.
set "FONTRES="
for %%n in (ComicNeue\ComicNeue-Regular.ttf ComicNeue\ComicNeue-Bold.ttf Anton\Anton-Regular.ttf BarlowCondensed\BarlowCondensed-Regular.ttf) do call :font %%n
rem setup.manifest: runs as the player (asInvoker), Windows 10/11, DPI aware. The version information comes from
rem the [assembly: ...] lines at the top of SetupWizard.cs. No packing or obfuscation: the exe is what csc writes.
"%CSC%" /nologo /target:winexe /optimize+ /warn:4 /unsafe /highentropyva+ /win32manifest:setup.manifest /win32icon:..\setup.ico /resource:..\setup.ico,setup.ico /out:..\..\Setup.exe /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.Web.Extensions.dll /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll /resource:settings_table.json,settings_table.json %FONTRES% SetupWizard.cs BinkReader.cs Launcher.cs Comic.cs LauncherSettings.cs
if errorlevel 1 exit /b 1
for %%f in ("%~dp0..\..\Setup.exe") do echo Built "%%~ff"
exit /b 0
:font
if exist "..\..\assets\fonts\%1" (set "FONTRES=%FONTRES% /resource:..\..\assets\fonts\%1,%~nx1") else echo warning: font %1 missing, Setup.exe will use the Windows font
exit /b 0
:nocsc
echo The .NET Framework 4 C# compiler was not found.
exit /b 1
