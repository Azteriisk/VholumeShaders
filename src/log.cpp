#include "log.h"
#include <windows.h>
#include <share.h>
#include <cstdio>
#include <mutex>
#include <string>

namespace vs_log {

static std::mutex g_mtx;
static FILE* g_file = nullptr;

static void EnsureDirRecursive(const std::wstring& path) {
    size_t pos = 0;
    while ((pos = path.find_first_of(L"\\/", pos + 1)) != std::wstring::npos) {
        std::wstring sub = path.substr(0, pos);
        if (sub.size() > 2) CreateDirectoryW(sub.c_str(), nullptr);
    }
    CreateDirectoryW(path.c_str(), nullptr);
}

static std::wstring GetLogPath(const wchar_t* logFileName) {
    const wchar_t* fname = (logFileName && logFileName[0]) ? logFileName : L"VholumeShaders.log";
    wchar_t localAppData[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::wstring dir = std::wstring(localAppData) + L"\\VHOLUME\\Saved\\Logs";
        EnsureDirRecursive(dir);
        return dir + L"\\" + fname;
    }
    return fname;
}

void Init(const wchar_t* logFileName) {
    std::lock_guard<std::mutex> lock(g_mtx);
    if (g_file) return;
    std::wstring path = GetLogPath(logFileName);
    g_file = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
    if (g_file) {
        fprintf(g_file, "=== VholumeShaders Log ===\n");
        fflush(g_file);
    }
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_mtx);
    if (g_file) {
        fprintf(g_file, "=== Shutdown ===\n");
        fflush(g_file);
        fclose(g_file);
        g_file = nullptr;
    }
}

void Write(const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_mtx);
    if (!g_file) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(g_file, "[%02u:%02u:%02u.%03u][T%lu] ",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentThreadId());

    va_list args;
    va_start(args, fmt);
    vfprintf(g_file, fmt, args);
    va_end(args);

    fputc('\n', g_file);
    fflush(g_file);
}

} // namespace vs_log
