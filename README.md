# VholumeShaders

A native C++ modular styling and post-process shader mod for **VHOLUME** (Steam / Unreal Engine 5.4), packaged as a self-contained drop-in `dwmapi.dll` proxy with **native Settings menu integration** and **live-reloading custom HLSL shaders**.

![VHOLUME with Pixelation Filter Enabled](docs/pixelation_preview.png)

## Features

- **Crisp Pixelation:** Renders the 3D world onto an aspect-matched, resolution-independent pixel grid (`36p` – `1080p`, default `144p`) using point-clamped cell-center sampling for sharp retro pixel edges with zero bilinear blur.
- **Crisp HUD & Menus (Before-Slate Pipeline):** Hooks `FSlateRHIRenderer::DrawWindow_RenderThread` so shaders process the 3D backbuffer *before* Slate draws UI—keeping menus, crosshair, timer, and speedometer sharp at native resolution (with automatic `Present` fallback).
- **Native VHOLUME Settings Menu Integration:** Injects a **SHADERS** section directly below **VIDEO → FPS LIMIT** inside `Widget_Settings` (both Main Menu and Pause Menu), dynamically cloning VHOLUME's live checkbox, slider, font, hover highlight, and reset-button styles via UE 5.4 runtime reflection.
- **Drop-In Custom `.hlsl` Shaders & Live Hot-Reload:** Drop `.hlsl` files into `VholumeShaders\shaders\`—they automatically appear as native toggles and sliders in **SETTINGS → SHADERS** with zero C++ recompiling, and reload live when edited while the game is running.
- **Modular Multi-Pass Shader Architecture:** Supports both **DirectX 11** (VHOLUME's default RHI, 10-bit `R10G10B10A2_UNORM`) and **DirectX 12** (`-dx12`) with ping-pong pass chaining so multiple shaders can be stacked cleanly. Zero GPU overhead when all filters are disabled.
- **Persistent Config:** Automatically saves all toggles and slider values to `%LOCALAPPDATA%\VHOLUME\Saved\Config\Windows\VholumeShaders.ini`.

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
   - **PIXEL RESOLUTION** — adjust target vertical pixel resolution from `36p` (ultra-chunky mosaic) to `1080p` (subtle pixelation), or click **X** to reset to `144p`.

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
- `deploy.bat` auto-detects standard Steam install paths (or uses the `VHOLUME_DIR` environment variable if set), copies `build\dwmapi.dll` into `VHOLUME\Binaries\Win64\`, and syncs any active `shaders\*.hlsl` files into `VHOLUME\Binaries\Win64\VholumeShaders\shaders\`.

---

## Creating Custom Shaders (No C++ Recompile Needed)

You can create your own styling/post-process shaders as standalone `.hlsl` files—no Visual Studio rebuild required.

### 1. Scaffold or Copy a Shader
- Run `new_shader.bat MyEffect` to generate `shaders\MyEffect.hlsl` from [`shaders/_TEMPLATE.hlsl`](shaders/_TEMPLATE.hlsl), **or**
- Copy any bundled starter shader from [`shaders/examples/`](shaders/examples) (`Posterize.hlsl`, `EdgeOutline.hlsl`, `CRT.hlsl`) into either:
  - `shaders\` in this repo (then run `deploy.bat`), or
  - `<GameDir>\VHOLUME\Binaries\Win64\VholumeShaders\shaders\` directly.

*(Files whose names start with `_`, such as `_TEMPLATE.hlsl`, are ignored by the loader.)*

### 2. Configure Menu Controls with HLSL Comment Directives
Add metadata comments at the top of your `.hlsl` file to customize its native **SETTINGS → SHADERS** toggle, execution order, and sliders (up to 8 parameters per shader):

```hlsl
// @id: Posterize
// @name: POSTERIZATION
// @order: 20
// @default_enabled: false
// @param: ColorSteps | COLOR LEVELS | default=12 | min=2 | max=64 | step=1 | suffix= | decimals=0
// @param: Dither | BAYER DITHER | default=0.35 | min=0.00 | max=1.00 | step=0.05 | suffix= | decimals=2
```

- **Shader bindings provided to `PSMain(VSOut input)`:**
  - `Texture2D SceneTex : register(t0)` — current frame (or output of the previous active shader pass, ordered ascending by `@order`, where built-in Pixelation is `10`)
  - `SamplerState PointClamp : register(s0)` and `SamplerState LinearClamp : register(s1)`
  - `cbuffer ShaderParams : register(b0)` with `ViewportSize`, `InvViewportSize`, `Time`, `Params0` (`float4` for params 0–3), and `Params1` (`float4` for params 4–7)
- **Live Hot-Reload:** Once a `.hlsl` shader is present at startup, you can edit and save it while **VHOLUME** is running—changes recompile and take effect automatically within ~1 second. If a save has an HLSL syntax error, the previous working shader stays active and the compiler error is logged to `VholumeShaders.log`.
- **Override Built-in Shaders:** Creating a file with `@id: Pixelation` (or `Pixelation.hlsl`) replaces the built-in Pixelation pass while keeping or customizing its sliders.

### Bundled Example Shaders (`shaders/examples/`)
- **`Posterize.hlsl`** (`@order: 20`) — Color quantization + 4×4 Bayer ordered dithering (`COLOR LEVELS`, `BAYER DITHER`).
- **`EdgeOutline.hlsl`** (`@order: 30`) — Sobel luminance silhouette outlines (`OUTLINE STRENGTH`, `EDGE THRESHOLD`).
- **`CRT.hlsl`** (`@order: 40`) — Retro scanlines, chromatic shift, and corner vignette (`SCANLINE INTENSITY`, `CHROMATIC SHIFT`, `VIGNETTE`).

### Adding Built-In C++ Shaders (Optional)
To bake a shader directly into `dwmapi.dll`:
1. Add a header under `src/shaders/` defining your HLSL `PSMain` and a `MakeYourShader()` factory returning `vs_shaders::ShaderEffect`.
2. Call `RegisterShader(MakeYourShader())` inside `ShaderRegistry::Initialize()` in `src/shader_registry.cpp`.
3. Rebuild and deploy with `build.bat` and `deploy.bat`.

---

## Configuration & Logs

- **Config file:** `%LOCALAPPDATA%\VHOLUME\Saved\Config\Windows\VholumeShaders.ini`
  ```ini
  [General]
  ApplyBeforeHUD=1

  [Pixelation]
  Enabled=0
  PixelResolution=144.0000
  ```
- **Runtime log:** `%LOCALAPPDATA%\VHOLUME\Saved\Logs\VholumeShaders.log`

---

## Project Structure

```text
VholumeShaders/
├── build.bat                  # MSVC + MASM x64 release build script
├── deploy.bat                 # Deploys build\dwmapi.dll and custom shaders\*.hlsl to Steam VHOLUME
├── new_shader.bat             # Scaffolds a new custom .hlsl shader from shaders\_TEMPLATE.hlsl
├── docs/                      # Preview screenshots
├── shaders/
│   ├── _TEMPLATE.hlsl         # Starter template for creating custom .hlsl shaders
│   └── examples/
│       ├── Posterize.hlsl     # Color quantization + Bayer dithering example
│       ├── EdgeOutline.hlsl   # Sobel edge outline example
│       └── CRT.hlsl           # CRT scanlines + chromatic aberration + vignette example
└── src/
    ├── dllmain.cpp            # Entry point & loader-lock-safe initialization
    ├── proxy_dwmapi.cpp       # Dynamic System32\dwmapi.dll proxy loader
    ├── dwmapi_stubs.asm       # Zero-overhead x64 jump stubs for all 118 dwmapi exports
    ├── dwmapi_exports.h       # Generated dwmapi export descriptor table
    ├── dwmapi.def             # Exact dwmapi.dll export definition file
    ├── hook.h / hook.cpp      # AoB pattern scanner, 14-byte x64 inline hooks, IAT & vtable patching
    ├── log.h / log.cpp        # Shared-read timestamped logger
    ├── shader_registry.h/.cpp # Modular shader/parameter registry, .hlsl discovery, hot-reload & INI persistence
    ├── renderer_hook.h/.cpp   # DXGI/D3D11/D3D12 multi-pass pipeline + Before-Slate HUD hook
    ├── ue_core.h / .cpp       # UE 5.4 runtime reflection (GNamePool, GUObjectArray, ProcessEvent)
    ├── settings_ui.h / .cpp   # Native Widget_Settings UMG style cloning & injection
    └── shaders/
        └── pixelation.h       # Built-in Crisp Pixelation pass (36p-1080p)
```
