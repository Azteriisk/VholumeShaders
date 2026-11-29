#pragma once
#include <cstdarg>

namespace vs_log {
    void Init();
    void Shutdown();
    void Write(const char* fmt, ...);
}

#define VSLOG(fmt, ...) ::vs_log::Write(fmt, ##__VA_ARGS__)
