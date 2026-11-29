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

echo [1/3] Assembling dwmapi proxy stubs...
ml64 /nologo /c /Fo"build\dwmapi_stubs.obj" "src\dwmapi_stubs.asm" || exit /b 1

echo [2/3] Compiling C++ sources...
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /DWIN32_LEAN_AND_MEAN /DNOMINMAX ^
    /I"src" ^
    /Fo"build\\" ^
    /c ^
    "src\dllmain.cpp" ^
    "src\proxy_dwmapi.cpp" ^
    "src\log.cpp" ^
    "src\hook.cpp" ^
    "src\shader_registry.cpp" ^
    "src\renderer_hook.cpp" ^
    "src\ue_core.cpp" ^
    "src\settings_ui.cpp" || exit /b 1

echo [3/3] Linking dwmapi.dll...
link /nologo /DLL /OUT:"build\dwmapi.dll" /DEF:"src\dwmapi.def" ^
    "build\dwmapi_stubs.obj" ^
    "build\dllmain.obj" ^
    "build\proxy_dwmapi.obj" ^
    "build\log.obj" ^
    "build\hook.obj" ^
    "build\shader_registry.obj" ^
    "build\renderer_hook.obj" ^
    "build\ue_core.obj" ^
    "build\settings_ui.obj" ^
    kernel32.lib user32.lib || exit /b 1

echo.
echo SUCCESS: Built build\dwmapi.dll
endlocal
