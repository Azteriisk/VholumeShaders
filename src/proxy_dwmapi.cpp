#include <windows.h>
#include "dwmapi_exports.h"

extern "C" void* g_dwmapi_procs[kDwmapiExportCount] = {};

static HMODULE g_realDwmapi = nullptr;

static HRESULT WINAPI FallbackStub() {
    return E_NOTIMPL;
}

bool InitDwmapiProxy() {
    if (g_realDwmapi) return true;

    wchar_t sysDir[MAX_PATH] = {};
    UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 16) return false;

    wcscat_s(sysDir, L"\\dwmapi.dll");
    g_realDwmapi = LoadLibraryW(sysDir);
    if (!g_realDwmapi) return false;

    for (int i = 0; i < kDwmapiExportCount; ++i) {
        FARPROC p = nullptr;
        if (kDwmapiExports[i].name) {
            p = GetProcAddress(g_realDwmapi, kDwmapiExports[i].name);
        }
        if (!p) {
            p = GetProcAddress(g_realDwmapi, MAKEINTRESOURCEA(kDwmapiExports[i].ordinal));
        }
        g_dwmapi_procs[i] = p ? reinterpret_cast<void*>(p) : reinterpret_cast<void*>(&FallbackStub);
    }
    return true;
}

void ShutdownDwmapiProxy() {
    if (g_realDwmapi) {
        FreeLibrary(g_realDwmapi);
        g_realDwmapi = nullptr;
    }
}
