# VholumeShaders

Custom real-time post-processing shaders for **VHOLUME**.

This repository provides **two versions** depending on whether you are playing **online/ranked speedruns** or **offline/Workshop**:

| Version | Branch | Game Folder Changes | Online / Ranked Runs | HUD & Menus | Settings UI |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`VholumeOverlay.exe`** *(this branch)* | [`external-overlay`](https://github.com/Azteriisk/VholumeShaders/tree/external-overlay) | **None** (100% vanilla install) | **Valid** (no DLL injection or game file edits) | Shaded along with the captured window | Standalone Control Panel (`F9`) + hotkeys |
| **`dwmapi.dll`** *(proxy DLL)* | [`main`](https://github.com/Azteriisk/VholumeShaders) | Places `dwmapi.dll` + `VholumeShaders\` in `Binaries\Win64\` | **Invalidates session** (`"invalid session"` on level completion) | **Crisp / unshaded** (hooks before Slate UI) | Injected directly into VHOLUME's `Settings` menu |

### Why Does `VholumeOverlay.exe` Exist?

VHOLUME validates its installation directory and process integrity for online speedrun sessions. Any DLL proxy or injection inside `VHOLUME\Binaries\Win64\` (including `dwmapi.dll` or ReShade) triggers `"invalid session"` when completing a level.

`VholumeOverlay.exe` avoids touching the game entirely:
- Captures the display via **Windows DXGI Desktop Duplication** and renders your selected HLSL shader over VHOLUME's client window using **Direct3D 11** (`WDA_EXCLUDEFROMCAPTURE` prevents feedback loops).
- Leaves `D:\SteamLibrary\steamapps\common\VHOLUME\VHOLUME\Binaries\Win64\` completely vanilla so online runs remain valid.
- **Requirement:** VHOLUME must be set to **Windowed Fullscreen** or **Windowed** mode (exclusive fullscreen bypasses desktop composition).

---

## Automatic Steam Launch Option (Recommended)

You can have Steam launch `VholumeOverlay.exe` automatically alongside VHOLUME without modifying any game files:

1. In Steam, right-click **VHOLUME** -> **Properties...** -> **General** -> **Launch Options**.
2. Set the launch option to:
   ```text
   "C:\Users\thera\code\VholumeShaders\build\VholumeOverlay.exe" --launch %command%
   ```
   *(Adjust the path if you cloned or built the repo somewhere else.)*
3. To also open the shader Control Panel window immediately on startup, add `--show-panel` **before** `--launch`:
   ```text
   "C:\Users\thera\code\VholumeShaders\build\VholumeOverlay.exe" --show-panel --launch %command%
   ```

### How `--launch` Mode Works
- `VholumeOverlay.exe` spawns Steam's `%command%` inheriting Steam's environment and working directory.
- By default in `--launch` mode, the Control Panel starts **hidden** so it stays out of your way until you press **`F9`**.
- The overlay tracks VHOLUME's window automatically and enters standby whenever you **Alt+Tab** to another window.
- When `VHOLUME-Win64-Shipping.exe` exits, `VholumeOverlay.exe` closes cleanly so Steam returns to **Play**.

---

## Manual Launch & Hotkeys

You can also run `build\VholumeOverlay.exe` directly before or while VHOLUME is running.

- **`F8`** — Toggle the shader overlay ON / OFF
- **`F9`** — Show / hide the Control Panel window

---

## Included Shaders

All shaders work out of the box in both `VholumeOverlay.exe` and the `dwmapi.dll` version:

1. **Pixelation** — Downscales the image to crisp nearest-neighbor pixel blocks (`36p` – `1080p` target vertical resolution presets plus custom height).
2. **Posterize** — Color quantization / stepped tonal bands.
3. **EdgeOutline** — Sobel-based edge / ink outline pass.
4. **CRT** — Scanlines, subtle grille, and CRT glow/vignette.

Settings persist in:
`%LOCALAPPDATA%\VHOLUME\Saved\Config\Windows\VholumeShaders.ini`

---

## Creating Custom Shaders (Live Hot-Reload)

You can write your own `.hlsl` pixel shaders without recompiling `VholumeOverlay.exe` (or `dwmapi.dll`):

1. Scaffold a new shader from the template:
   ```bat
   new_shader.bat MyShader
   ```
   This creates a new `.hlsl` file in `shaders\` (and/or the active `VholumeShaders\` folder) with metadata comments defining its display name and slider/preset parameters.
2. Edit the `.hlsl` file — **saving the file triggers live hot-reload** on the next frame (up to 4 custom float parameters exposed automatically as UI sliders/controls).
3. If there is an HLSL compile error, the previous working shader stays active and diagnostics are written to the log.

---

## Building from Source

Requires Visual Studio Build Tools / Visual Studio with C++ (`cl.exe`) and Windows SDK (`d3d11.lib`, `dxgi.lib`, `d3dcompiler.lib`, `dwmapi.lib`).

### Build External Overlay (`external-overlay` branch)
```bat
build_overlay.bat
```
Outputs `build\VholumeOverlay.exe`.

### Build & Deploy Proxy DLL (if switching back to `main` for offline/Workshop play)
```bat
build.bat
deploy.bat
```
To revert the game folder back to 100% vanilla:
```bat
uninstall_dll.bat
```

---

## Logs & Troubleshooting

- **External Overlay Log:** `%LOCALAPPDATA%\VHOLUME\Saved\Logs\VholumeOverlay.log`
- **Proxy DLL Log:** `%LOCALAPPDATA%\VHOLUME\Saved\Logs\VholumeShaders.log`
- If the overlay does not appear over VHOLUME, make sure VHOLUME's display mode is set to **Windowed Fullscreen** or **Windowed**, then toggle **`F8`**.
