@echo off
rem Builds build\winseelint.exe. Needs Visual Studio or Build Tools with the C++ workload.
setlocal
cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VS="
if exist "%VSWHERE%" for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (
    echo Visual Studio C++ build tools were not found.
    exit /b 1
)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

if not exist build mkdir build
rc /nologo /fo build\winseelint.res winseelint.rc || exit /b 1
cl /nologo /W4 /WX /O1 /GS- /Fobuild\ /Febuild\winseelint.exe winseelint.c build\winseelint.res ^
   /link /NODEFAULTLIB /ENTRY:Start /SUBSYSTEM:WINDOWS /MANIFEST:NO kernel32.lib advapi32.lib user32.lib imm32.lib || exit /b 1
echo Built build\winseelint.exe
