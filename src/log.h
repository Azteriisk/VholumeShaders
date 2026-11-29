#pragma once
#include <cstdarg>

namespace vs_log {
    void Init(const wchar_t* logFileName = L"VholumeShaders.log");
    void Shutdown();
    void Write(const char* fmt, ...);
}

#define VSLOG(fmt, ...) ::vs_log::Write(fmt, ##__VA_ARGS__)
