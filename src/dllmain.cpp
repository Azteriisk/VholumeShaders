#include <windows.h>
#include "log.h"
#include "shader_registry.h"
#include "renderer_hook.h"
#include "settings_ui.h"

extern bool InitDwmapiProxy();
extern void ShutdownDwmapiProxy();

static bool IsTargetVholumeProcess() {
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    return (wcsstr(exePath, L"VHOLUME-Win64-Shipping") != nullptr) ||
           (wcsstr(exePath, L"VHOLUME") != nullptr);
}

static DWORD WINAPI InitThread(LPVOID) {
    Sleep(50);

    vs_shaders::ShaderRegistry::Get().Initialize();
    vs_renderer::InstallSlateHook();
    vs_ui::Initialize();
    VSLOG("VholumeShaders initialization complete.");
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);

        if (!InitDwmapiProxy()) {
            return FALSE;
        }

        if (IsTargetVholumeProcess()) {
            vs_log::Init();
            VSLOG("Loaded into VHOLUME (dwmapi.dll proxy).");

            // Fast loader-lock-safe IAT hook before WinMain creates DXGI factory
            vs_renderer::InstallEarlyDXGI();

            // Do pattern scans, shader registry load, and inline hooks outside Loader Lock
            HANDLE hThread = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
            if (hThread) CloseHandle(hThread);
        }
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        vs_ui::Shutdown();
        vs_renderer::Shutdown();
        vs_log::Shutdown();
        ShutdownDwmapiProxy();
    }
    return TRUE;
}
