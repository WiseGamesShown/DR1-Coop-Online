@echo off
rem Builds DR1 Coop into dist\: copy the files in there into the Dead Rising game folder to install.
rem   build.bat        the players' build, the same as the release
rem   build.bat dev    the same mod with the test tools compiled in (into dist-dev\, see BUILDING.md)
rem Needs Visual Studio 2022 or its Build Tools, with "Desktop development with C++".
setlocal
cd /d "%~dp0"
set "FLAVOR="
if "%~1"=="" set "FLAVOR=public"
if /i "%~1"=="dev" set "FLAVOR=dev"
if not defined FLAVOR (echo usage: build.bat [dev] & exit /b 1)

set "VS="
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (echo error: no Visual Studio C++ tools found & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

set "OUT=dist"
set "OBJ=build\public"
rem (/wd4505 /wd4127: the test tools are left out of this build, which leaves their helpers unused)
set "FLAGS=/DDRCOOP_PUBLIC /wd4505 /wd4127"
set "TOOLS="
if "%FLAVOR%"=="dev" (
    set "OUT=dist-dev"
    set "OBJ=build\dev"
    set "FLAGS="
    set "TOOLS=src\drcoop\bridge.cpp src\drcoop\pilotbridge.cpp"
)
if not exist %OBJ%\loader mkdir %OBJ%\loader
if not exist %OBJ%\drcoop mkdir %OBJ%\drcoop
if not exist %OUT% mkdir %OUT%

cl /nologo /O2 /MT /W4 /WX /EHsc /GS /guard:cf /Brepro /DNDEBUG %FLAGS% /Fo"%OBJ%\loader\\" ^
   src\loader\loader.cpp src\loader\hotreload.cpp ^
   /link /Brepro /DLL /DEF:src\loader\dinput8.def /OUT:%OUT%\dinput8.dll /IMPLIB:%OBJ%\loader\dinput8.lib ^
   /OPT:REF /OPT:ICF /DYNAMICBASE /NXCOMPAT /GUARD:CF kernel32.lib user32.lib || exit /b 1
cl /nologo /O2 /MT /W4 /WX /EHsc /GS /guard:cf /DNDEBUG %FLAGS% /Fo"%OBJ%\drcoop\\" ^
   src\drcoop\drcoop.cpp src\drcoop\overlay.cpp src\drcoop\savemerge.cpp src\drcoop\patchlog.cpp %TOOLS% ^
   src\net\crypto.cpp src\net\session.cpp src\net\reliable.cpp src\net\transport.cpp ^
   /link /DLL /OUT:%OUT%\DRCoop.dll /IMPLIB:%OBJ%\drcoop\DRCoop.lib ^
   /OPT:REF /OPT:ICF /DYNAMICBASE /NXCOMPAT /GUARD:CF kernel32.lib user32.lib gdi32.lib d3d11.lib dxgi.lib ws2_32.lib bcrypt.lib advapi32.lib || exit /b 1
copy /y install\DRCoop.ini %OUT%\ >nul || exit /b 1
copy /y install\README.txt %OUT%\ >nul || exit /b 1
echo Built %OUT%\
exit /b 0
