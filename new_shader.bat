@echo off
setlocal
cd /d "%~dp0"

if "%~1"=="" (
    echo Usage: new_shader.bat ^<ShaderName^>
    echo Example: new_shader.bat VHSGrain
    exit /b 1
)

set "SHADER_NAME=%~1"
set "TEMPLATE=shaders\_TEMPLATE.hlsl"
set "TARGET=shaders\%SHADER_NAME%.hlsl"

if not exist "%TEMPLATE%" (
    echo ERROR: Template not found: %TEMPLATE%
    exit /b 1
)
if exist "%TARGET%" (
    echo ERROR: %TARGET% already exists.
    exit /b 1
)

powershell -NoProfile -Command ^
    "$id = '%SHADER_NAME%';" ^
    "$label = ($id -replace '[_-]+', ' ').ToUpper();" ^
    "$c = Get-Content -Raw '%TEMPLATE%';" ^
    "$c = $c -replace '// @id:\s*MyShader', ('// @id: ' + $id);" ^
    "$c = $c -replace '// @name:\s*MY SHADER', ('// @name: ' + $label);" ^
    "[System.IO.File]::WriteAllText('%TARGET%', $c, (New-Object System.Text.UTF8Encoding $false))" || exit /b 1

echo Created %TARGET%
echo.
echo Next steps:
echo   1. Edit %TARGET% with your custom HLSL and @param sliders.
echo   2. Run deploy.bat to install into VHOLUME\Binaries\Win64\VholumeShaders\shaders\
echo      (or copy it directly into that folder while the game is running).
endlocal
