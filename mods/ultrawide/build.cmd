@echo off
rem Builds bin\dxgi.dll from ultrawide.cpp with Visual Studio's x64 C++ tools. Close the game first.
setlocal
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "vs=%%i"
if not defined vs (echo Visual Studio with the C++ x64 tools was not found.& exit /b 1)
call "%vs%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "out=%~dp0build"
if not exist "%out%" mkdir "%out%"
fxc /nologo /T vs_5_0 /E vs /O3 /Vn overlay_vs /Fh "%out%\overlay_vs.h" "%~dp0overlay.hlsl" >nul || exit /b 1
fxc /nologo /T ps_5_0 /E ps /O3 /Vn overlay_ps /Fh "%out%\overlay_ps.h" "%~dp0overlay.hlsl" >nul || exit /b 1
fxc /nologo /T ps_5_0 /E occupancy /O3 /Vn occupancy_ps /Fh "%out%\occupancy_ps.h" "%~dp0overlay.hlsl" >nul || exit /b 1
fxc /nologo /T ps_5_0 /E choose /O3 /Vn choose_ps /Fh "%out%\choose_ps.h" "%~dp0remap.hlsl" >nul || exit /b 1
fxc /nologo /T ps_5_0 /E remap /O3 /Vn remap_ps /Fh "%out%\remap_ps.h" "%~dp0remap.hlsl" >nul || exit /b 1
cl /nologo /I"%out%" /std:c++20 /O2 /MT /EHsc /W4 /LD "%~dp0ultrawide.cpp" /Fo"%out%\\" /Fe"%out%\cnf-ultrawide-dxgi.dll" ^
    /link /NOLOGO user32.lib gdi32.lib || exit /b 1
copy /y "%out%\cnf-ultrawide-dxgi.dll" "%~dp0..\..\bin\dxgi.dll" >nul || (echo bin\dxgi.dll is in use: close the game and build again.& exit /b 1)
echo Built bin\dxgi.dll
