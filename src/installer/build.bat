@echo off
rem Builds tools\swat2-install.exe (32-bit, needs no runtime). It contains the
rem repository's ddraw.dll and ddraw.ini, so build src\ddraw first.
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
rc /nologo /fo build\install.res install.rc || exit /b 1
cl /nologo /O2 /MT /W3 /EHsc /std:c++17 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE ^
   /Fobuild\ /Fdbuild\ install.cpp build\install.res ^
   /link /OUT:..\..\tools\swat2-install.exe /SUBSYSTEM:CONSOLE advapi32.lib ^
   /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" || exit /b 1
echo Built tools\swat2-install.exe
exit /b 0
:novs
echo Visual Studio with C++ tools not found.
exit /b 1
