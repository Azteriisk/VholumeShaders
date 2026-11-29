# VholumeShaders

A native C++ modular styling and post-process shader mod for **VHOLUME** (Steam / Unreal Engine 5.4), packaged as a self-contained drop-in `dwmapi.dll` proxy with **native Settings menu integration**.

![VHOLUME with Pixelation Filter Enabled](docs/pixelation_preview.png)

## Features

- **Lethal Company-Style Crisp Pixelation:** Renders the 3D world onto an aspect-matched, resolution-independent pixel grid (`144p` – `720p`, default `480p`) using point-clamped cell-center sampling for sharp retro pixel edges with zero bilinear blur.
- **Crisp HUD & Menus (Before-Slate Pipeline):** Hooks `FSlateRHIRenderer::DrawWindow_RenderThread` so shaders process the 3D backbuffer *before* Slate draws UI—keeping menus, crosshair, timer, and speedometer sharp at native resolution (with automatic `Present` fallback).
- **Native VHOLUME Settings Menu Integration:** Injects a **SHADERS** section directly below **VIDEO → FPS LIMIT** inside `Widget_Settings` (both Main Menu and Pause Menu), dynamically cloning VHOLUME's live checkbox, slider, font, hover highlight, and reset-button styles via UE 5.4 runtime reflection.
- **Modular Multi-Pass Shader Architecture:** Supports both **DirectX 11** (VHOLUME's default RHI, 10-bit `R10G10B10A2_UNORM`) and **DirectX 12** (`-dx12`) with ping-pong pass chaining so multiple shaders can be stacked cleanly. Zero GPU overhead when all filters are disabled.
- **Persistent Config & External HLSL Overrides:** Automatically saves preferences to `%LOCALAPPDATA%\VHOLUME\Saved\Config\Windows\VholumeShaders.ini`, and supports live custom `.hlsl` overrides without recompiling.

![Native SHADERS section in VHOLUME Settings](docs/settings_menu.png)

---

## Installation

1. Build `dwmapi.dll` (see [Building from Source](#building-from-source)) or grab a compiled `dwmapi.dll`.
2. Copy `dwmapi.dll` into your VHOLUME Win64 binaries folder:
   ```text
   <SteamLibrary>\steamapps\common\VHOLUME\VHOLUME\Binaries\Win64\dwmapi.dll
   ```
3. Launch **VHOLUME** through Steam and open **SETTINGS → SHADERS**:
   - **PIXELATION** — toggle the pixelation filter on or off.
   - **PIXEL RESOLUTION** — adjust target vertical pixel resolution from `144p` (chunky retro) to `720p` (subtle crisp pixelation), or click **X** to reset to `480p`.

### Uninstall
Delete `dwmapi.dll` from `<SteamLibrary>\steamapps\common\VHOLUME\VHOLUME\Binaries\Win64\`.

---

## Building from Source

### Prerequisites
- Windows 10/11 (x64)
- Visual Studio 2022 or newer with the **Desktop development with C++** workload (`cl.exe`, `ml64.exe`, Windows 10/11 SDK)

### Build & Deploy
```bat
build.bat
deploy.bat
```
- `build.bat` auto-locates Visual Studio via `vswhere.exe`, assembles the `dwmapi.dll` proxy stubs, compiles all C++17 sources, and outputs `build\dwmapi.dll`.
- `deploy.bat` auto-detects standard Steam install paths (or uses the `VHOLUME_DIR` environment variable if set) and copies `build\dwmapi.dll` into `VHOLUME\Binaries\Win64\`.

---

## Configuration & Logs

- **Config file:** `%LOCALAPPDATA%\VHOLUME\Saved\Config\Windows\VholumeShaders.ini`
  ```ini
  [General]
  ApplyBeforeHUD=1

  [Pixelation]
  Enabled=0
  PixelResolution=480.0000
  ```
- **Runtime log:** `%LOCALAPPDATA%\VHOLUME\Saved\Logs\VholumeShaders.log`
- **External HLSL overrides:** Drop `<ShaderId>.hlsl` (for example `Pixelation.hlsl`) into `<GameBinaries>\VholumeShaders\shaders\` to override a shader's embedded HLSL code on launch without recompiling the DLL.

---

## Adding New Shaders

The mod is designed around a central `ShaderRegistry` so adding new styling options (posterization, ordered dithering, luminance/edge outlines, CRT/VHS, monochrome grading, etc.) requires zero UI or renderer boilerplate:

1. **Create a shader header** in `src/shaders/` defining a `PSMain` HLSL pixel shader and a factory returning `vs_shaders::ShaderEffect`:
   - Inputs automatically bound to every pass:
     - `Texture2D SceneTex : register(t0)` — current frame (or output of the previous active shader pass)
     - `SamplerState PointClamp : register(s0)` and `SamplerState LinearClamp : register(s1)`
     - `cbuffer ShaderParams : register(b0)` containing `ViewportSize`, `InvViewportSize`, `Time`, `Params0` (`float4`), and `Params1` (`float4`) mapped to your `ShaderFloatParam` sliders
2. **Register it** inside `ShaderRegistry::Initialize()` in `src/shader_registry.cpp`:
   ```cpp
   RegisterShader(MakeYourNewShader());
   ```
3. **Rebuild and deploy** via `build.bat` and `deploy.bat`.

Registered shaders automatically receive:
- A native toggle row and slider row(s) with reset buttons under **SETTINGS → SHADERS**
- Automatic INI persistence and **Reset settings** support
- Compiled D3D11 + D3D12 shader passes chained in registration order

---

## Project Structure

```text
VholumeShaders/
├── build.bat                  # MSVC + MASM x64 release build script
├── deploy.bat                 # Deploys build\dwmapi.dll to Steam VHOLUME
├── docs/                      # Preview screenshots
└── src/
    ├── dllmain.cpp            # Entry point & loader-lock-safe initialization
    ├── proxy_dwmapi.cpp       # Dynamic System32\dwmapi.dll proxy loader
    ├── dwmapi_stubs.asm       # Zero-overhead x64 jump stubs for all 118 dwmapi exports
    ├── dwmapi_exports.h       # Generated dwmapi export descriptor table
    ├── dwmapi.def             # Exact dwmapi.dll export definition file
    ├── hook.h / hook.cpp      # AoB pattern scanner, 14-byte x64 inline hooks, IAT & vtable patching
    ├── log.h / log.cpp        # Shared-read timestamped logger
    ├── shader_registry.h/.cpp # Modular shader/parameter registry & INI persistence
    ├── renderer_hook.h/.cpp   # DXGI/D3D11/D3D12 multi-pass pipeline + Before-Slate HUD hook
    ├── ue_core.h / .cpp       # UE 5.4 runtime reflection (GNamePool, GUObjectArray, ProcessEvent)
    ├── settings_ui.h / .cpp   # Native Widget_Settings UMG style cloning & injection
    └── shaders/
        └── pixelation.h       # Built-in Lethal Company-style crisp pixelation pass
```
