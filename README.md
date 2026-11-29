# VholumeShaders (`external-overlay` branch)

Zero-injection external shader & styling overlay (**`VholumeOverlay.exe`**) for **VHOLUME** (Steam / Unreal Engine 5.4).

> **Why this branch exists:** VHOLUME validates its install directory and process integrity for online speedrun leaderboards, so injected DLLs (`dwmapi.dll` or ReShade) trigger an **"invalid session"** error on level completion. **`VholumeOverlay.exe`** runs 100% outside the game via Windows DXGI Desktop Duplication + Direct3D 11 (`WDA_EXCLUDEFROMCAPTURE`)—leaving VHOLUME's folder and memory completely untouched so **all runs remain valid**.

![VHOLUME with Pixelation Filter Enabled](docs/pixelation_preview.png)

## How It Works vs. `main` (DLL Branch)

| Feature | `external-overlay` (`VholumeOverlay.exe`) | `main` (`dwmapi.dll` proxy) |
|---|---|---|
| **Leaderboard / Session Validity** | **Valid (100% vanilla game files & process)** | Triggers "invalid session" online |
| **Shader Compatibility** | Same `.hlsl` shaders (`Pixelation`, `Posterize`, `EdgeOutline`, `CRT`, custom `.hlsl` + hot-reload) | Same `.hlsl` shaders |
| **Controls UI** | Standalone dark-themed Control Panel + `F8` / `F9` hotkeys | Injected into native `SETTINGS → SHADERS` |
| **HUD / Menu Behavior** | Shades the entire VHOLUME window (including HUD) | Shades 3D world before Slate UI |
| **Display Mode Requirement** | **Windowed Fullscreen** (VHOLUME default) or **Windowed** | Any |
| **Capture Latency** | ~1 frame via DXGI Desktop Duplication | 0 frames (inline GPU pass) |

---

## Quick Start (`VholumeOverlay.exe`)

### Prerequisites
- Windows 10 (2004+) or Windows 11 (x64)
- Visual Studio 2022 or newer with the **Desktop development with C++** workload (`cl.exe`, Windows 10/11 SDK)
- VHOLUME set to **Windowed Fullscreen** (default) or **Windowed** mode

### Build & Run
```bat
build_overlay.bat
build\VholumeOverlay.exe
```
1. `build_overlay.bat` builds `build\VholumeOverlay.exe` and copies all bundled shaders (`Posterize.hlsl`, `EdgeOutline.hlsl`, `CRT.hlsl`) into `build\shaders\`.
2. If you previously installed the DLL mod on `main`, run `uninstall_dll.bat` once to make sure VHOLUME's `Binaries\Win64` folder is 100% vanilla.
3. Launch **VHOLUME** through Steam and run `build\VholumeOverlay.exe`:
   - **`F8`** — Master toggle for the external shader overlay ON/OFF
   - **`F9`** — Show/hide the Control Panel window
   - Alt+Tabbing away from VHOLUME automatically hides the overlay until you refocus the game.

---

## Included Shaders & Custom `.hlsl` Hot-Reload

- **PIXELATION** (built-in, `36p` – `1080p`, default `144p`)
- **POSTERIZATION** (`build\shaders\Posterize.hlsl`) — color quantization + 4×4 Bayer dithering
- **EDGE OUTLINES** (`build\shaders\EdgeOutline.hlsl`) — Sobel luminance silhouette outlines
- **CRT SCANLINES** (`build\shaders\CRT.hlsl`) — scanlines, chromatic shift, and vignette

### Creating Your Own Shaders
1. Run `new_shader.bat MyEffect` to scaffold `shaders\MyEffect.hlsl` from [`shaders/_TEMPLATE.hlsl`](shaders/_TEMPLATE.hlsl).
2. Drop your `.hlsl` file into `build\shaders\` (or click **Shaders Folder** in the overlay Control Panel, then click **Reload Shaders**).
3. Edit and save the `.hlsl` file while VHOLUME is running—changes hot-reload within ~1 second.

Directive syntax at the top of any `.hlsl` file:
```hlsl
// @id: Posterize
// @name: POSTERIZATION
// @order: 20
// @default_enabled: false
// @param: ColorSteps | COLOR LEVELS | default=12 | min=2 | max=64 | step=1 | suffix= | decimals=0
```

---

## Configuration & Logs

- **Shared config file:** `%LOCALAPPDATA%\VHOLUME\Saved\Config\Windows\VholumeShaders.ini` (automatically preserves your shader toggles & slider values across both modes)
- **Overlay log:** `%LOCALAPPDATA%\VHOLUME\Saved\Logs\VholumeOverlay.log`

---

## Project Structure

```text
VholumeShaders/
├── build_overlay.bat          # Builds build\VholumeOverlay.exe + populates build\shaders\
├── build.bat                  # Builds legacy dwmapi.dll proxy (main branch)
├── deploy.bat                 # Deploys dwmapi.dll (not needed for external overlay)
├── uninstall_dll.bat          # Removes dwmapi.dll & VholumeShaders\ from VHOLUME for vanilla runs
├── new_shader.bat             # Scaffolds a new custom .hlsl shader from shaders\_TEMPLATE.hlsl
├── docs/                      # Preview screenshots
├── shaders/
│   ├── _TEMPLATE.hlsl         # Starter template for creating custom .hlsl shaders
│   └── examples/
│       ├── Posterize.hlsl     # Color quantization + Bayer dithering
│       ├── EdgeOutline.hlsl   # Sobel edge outlines
│       └── CRT.hlsl           # CRT scanlines + chromatic aberration + vignette
└── src/
    ├── overlay_main.cpp       # Standalone Win32 + D3D11 + DXGI Desktop Duplication overlay
    ├── shader_registry.h/.cpp # Shared shader registry, .hlsl discovery, hot-reload & INI persistence
    ├── log.h / log.cpp        # Shared-read timestamped logger
    ├── shaders/pixelation.h   # Built-in Lethal Company-style crisp pixelation pass (36p-1080p)
    └── ...                    # Legacy dwmapi.dll proxy & UE reflection sources
```
