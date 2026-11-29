#pragma once
#include <windows.h>

namespace vs_renderer {

// Fast loader-lock-safe DXGI IAT hook (call in DllMain before WinMain creates DXGI factory).
bool InstallEarlyDXGI();

// Install Slate Before-HUD render-thread hook (call from worker thread outside Loader Lock).
bool InstallSlateHook();

// Release GPU resources on process shutdown.
void Shutdown();

} // namespace vs_renderer
