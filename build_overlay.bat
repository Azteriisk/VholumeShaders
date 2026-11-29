@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VCVARS="

if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
    )
)
if not defined VCVARS (
    if exist "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
    ) else if exist "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
    )
)
if not defined VCVARS (
    echo ERROR: Could not locate Visual Studio C++ x64 build tools ^(vcvars64.bat^).
    exit /b 1
)

call "%VCVARS%" >nul || exit /b 1

if not exist build mkdir build

echo [1/2] Compiling VholumeOverlay sources...
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DUNICODE /D_UNICODE ^
    /I"src" ^
    /Fo"build\\" ^
    /c ^
    "src\overlay_main.cpp" ^
    "src\log.cpp" ^
    "src\shader_registry.cpp" || exit /b 1

echo [2/2] Linking build\VholumeOverlay.exe...
link /nologo /SUBSYSTEM:WINDOWS /OUT:"build\VholumeOverlay.exe" ^
    "build\overlay_main.obj" ^
    "build\log.obj" ^
    "build\shader_registry.obj" ^
    d3d11.lib dxgi.lib user32.lib gdi32.lib comctl32.lib shell32.lib dwmapi.lib || exit /b 1

if not exist "build\shaders" mkdir "build\shaders"
copy /Y "shaders\examples\*.hlsl" "build\shaders\" >nul
for %%F in ("shaders\*.hlsl") do (
    set "FNAME=%%~nxF"
    if not "!FNAME:~0,1!"=="_" (
        copy /Y "%%~fF" "build\shaders\!FNAME!" >nul
    )
)

echo.
echo SUCCESS: Built build\VholumeOverlay.exe (shaders ready in build\shaders\)
endlocal
