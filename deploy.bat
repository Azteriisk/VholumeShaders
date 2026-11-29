@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

if not exist "build\dwmapi.dll" (
    echo ERROR: build\dwmapi.dll not found. Run build.bat first.
    exit /b 1
)

set "GAME_DIR=%VHOLUME_DIR%"
if not defined GAME_DIR (
    for %%P in (
        "C:\Program Files (x86)\Steam\steamapps\common\VHOLUME"
        "C:\Program Files\Steam\steamapps\common\VHOLUME"
        "D:\SteamLibrary\steamapps\common\VHOLUME"
        "E:\SteamLibrary\steamapps\common\VHOLUME"
    ) do (
        if not defined GAME_DIR if exist "%%~P\VHOLUME\Binaries\Win64\VHOLUME-Win64-Shipping.exe" (
            set "GAME_DIR=%%~P"
        )
    )
)

if not defined GAME_DIR (
    echo ERROR: Could not auto-detect VHOLUME installation.
    echo Set the VHOLUME_DIR environment variable to your VHOLUME install folder and re-run.
    exit /b 1
)

set "GAME_BIN=%GAME_DIR%\VHOLUME\Binaries\Win64"
copy /Y "build\dwmapi.dll" "%GAME_BIN%\dwmapi.dll" || exit /b 1
echo Deployed dwmapi.dll to "%GAME_BIN%\dwmapi.dll"

set "SHADERS_OUT=%GAME_BIN%\VholumeShaders\shaders"
if not exist "%SHADERS_OUT%" mkdir "%SHADERS_OUT%"

for %%F in ("shaders\*.hlsl") do (
    set "FNAME=%%~nxF"
    if not "!FNAME:~0,1!"=="_" (
        copy /Y "%%~fF" "%SHADERS_OUT%\!FNAME!" >nul
        echo Deployed custom shader: !FNAME!
    )
)
endlocal
