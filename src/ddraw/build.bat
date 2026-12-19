@echo off
rem Builds the SWAT 2 DirectDraw compatibility layer (32-bit) as ddraw.dll in
rem the repository root (two folders up). Pass the game folder to also copy it
rem there:  build.bat "C:\Path\To\Police Quest - SWAT 2"
rem Requires Visual Studio 2019+ with the "Desktop development with C++" workload.
setlocal
cd /d "%~dp0"
if /i "%VSCMD_ARG_TGT_ARCH%"=="x86" goto build
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
"%VSWHERE%" -latest -products * -property installationPath > "%TEMP%\swat2_vsdir.txt" || goto novs
set /p VSDIR=<"%TEMP%\swat2_vsdir.txt"
del "%TEMP%\swat2_vsdir.txt"
call "%VSDIR%\VC\Auxiliary\Build\vcvars32.bat" >nul || goto novs
:build
if not exist build mkdir build
cl /nologo /O2 /GS- /MT /W3 /EHsc /std:c++17 /D_CRT_SECURE_NO_WARNINGS ^
   /Fobuild\ /Fdbuild\ ddraw.cpp util.cpp ^
   /LD /link /DEF:ddraw.def /OUT:build\ddraw.dll /IMPLIB:build\ddraw.lib /SUBSYSTEM:WINDOWS ^
   user32.lib gdi32.lib vfw32.lib msacm32.lib winmm.lib uuid.lib || exit /b 1
copy /y build\ddraw.dll ..\..\ddraw.dll >nul || exit /b 1
echo Built ddraw.dll
if not "%~1"=="" copy /y build\ddraw.dll "%~1\ddraw.dll" >nul && echo Installed ddraw.dll into %~1
exit /b 0
:novs
echo Visual Studio with C++ tools not found.
exit /b 1
