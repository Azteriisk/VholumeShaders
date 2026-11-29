@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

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
if exist "%GAME_BIN%\dwmapi.dll" (
    del /F /Q "%GAME_BIN%\dwmapi.dll"
    echo Removed "%GAME_BIN%\dwmapi.dll"
)
if exist "%GAME_BIN%\VholumeShaders" (
    rmdir /S /Q "%GAME_BIN%\VholumeShaders"
    echo Removed "%GAME_BIN%\VholumeShaders"
)
echo VHOLUME install is now 100%% vanilla.
endlocal
