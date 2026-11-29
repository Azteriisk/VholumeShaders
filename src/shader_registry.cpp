#include "shader_registry.h"
#include "shaders/pixelation.h"
#include "log.h"
#include <windows.h>
#include <mutex>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace vs_shaders {

static std::mutex g_regMtx;

static void EnsureDirRecursive(const std::wstring& path) {
    size_t pos = 0;
    while ((pos = path.find_first_of(L"\\/", pos + 1)) != std::wstring::npos) {
        std::wstring sub = path.substr(0, pos);
        if (sub.size() > 2) CreateDirectoryW(sub.c_str(), nullptr);
    }
    CreateDirectoryW(path.c_str(), nullptr);
}

static std::wstring GetConfigPath() {
    wchar_t localAppData[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::wstring dir = std::wstring(localAppData) + L"\\VHOLUME\\Saved\\Config\\Windows";
        EnsureDirRecursive(dir);
        return dir + L"\\VholumeShaders.ini";
    }
    return L"VholumeShaders.ini";
}

static std::wstring GetExternalShadersDir() {
    wchar_t modPath[MAX_PATH] = {};
    HMODULE self = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&GetConfigPath), &self);
    GetModuleFileNameW(self, modPath, MAX_PATH);
    std::wstring dir(modPath);
    auto slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir = dir.substr(0, slash);
    std::wstring shadersDir = dir + L"\\VholumeShaders\\shaders";
    EnsureDirRecursive(shadersDir);
    return shadersDir;
}

static uint64_t GetFileWriteTime64(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
           static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
}

static bool ReadFileText(const std::wstring& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    out = ss.str();
    if (out.size() >= 3 &&
        static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB &&
        static_cast<unsigned char>(out[2]) == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

static std::string Trim(std::string s) {
    auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

static std::string ToUpperAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

static bool EqualsIgnoreCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

static std::string WideToUtf8Ascii(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t ch : w) {
        s.push_back(ch < 128 ? static_cast<char>(ch) : '_');
    }
    return s;
}

static bool ParseBoolValue(const std::string& v) {
    std::string lower = v;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return (lower == "1" || lower == "true" || lower == "yes" || lower == "on");
}

static void ParseExternalShaderMetadata(
    const std::string& hlsl,
    const std::string& fileStem,
    ShaderEffect& outFx,
    bool& outHasExplicitName,
    bool& outHasExplicitOrder,
    bool& outHasExplicitParams)
{
    outFx = ShaderEffect{};
    outFx.id = fileStem;
    std::string defaultName = ToUpperAscii(fileStem);
    std::replace(defaultName.begin(), defaultName.end(), '_', ' ');
    outFx.toggleLabel = defaultName;
    outFx.hlslSource = hlsl;
    outFx.order = 100;
    outFx.defaultEnabled = false;
    outFx.enabled = false;

    outHasExplicitName = false;
    outHasExplicitOrder = false;
    outHasExplicitParams = false;

    std::istringstream iss(hlsl);
    std::string line;
    while (std::getline(iss, line)) {
        std::string t = Trim(line);
        if (t.size() < 3 || t[0] != '/' || t[1] != '/') continue;
        std::string body = Trim(t.substr(2));
        if (body.empty() || body[0] != '@') continue;

        auto colon = body.find(':');
        if (colon == std::string::npos) continue;

        std::string directive = Trim(body.substr(1, colon - 1));
        std::string rest = Trim(body.substr(colon + 1));

        if (EqualsIgnoreCase(directive, "id")) {
            if (!rest.empty()) outFx.id = rest;
        } else if (EqualsIgnoreCase(directive, "name")) {
            if (!rest.empty()) {
                outFx.toggleLabel = rest;
                outHasExplicitName = true;
            }
        } else if (EqualsIgnoreCase(directive, "order")) {
            if (!rest.empty()) {
                outFx.order = std::atoi(rest.c_str());
                outHasExplicitOrder = true;
            }
        } else if (EqualsIgnoreCase(directive, "default_enabled")) {
            outFx.defaultEnabled = ParseBoolValue(rest);
            outFx.enabled = outFx.defaultEnabled;
        } else if (EqualsIgnoreCase(directive, "param")) {
            if (outFx.params.size() >= kMaxParamsPerShader) continue;

            std::vector<std::string> parts;
            size_t start = 0;
            while (start <= rest.size()) {
                size_t bar = rest.find('|', start);
                if (bar == std::string::npos) {
                    parts.push_back(Trim(rest.substr(start)));
                    break;
                }
                parts.push_back(Trim(rest.substr(start, bar - start)));
                start = bar + 1;
            }
            if (parts.size() < 2 || parts[0].empty()) continue;

            ShaderFloatParam p;
            p.id = parts[0];
            p.label = parts[1].empty() ? ToUpperAscii(parts[0]) : parts[1];
            p.minValue = 0.0f;
            p.maxValue = 1.0f;
            p.defaultValue = 0.5f;
            p.stepSize = 0.01f;
            p.decimals = 2;

            for (size_t k = 2; k < parts.size(); ++k) {
                auto eq = parts[k].find('=');
                if (eq == std::string::npos) continue;
                std::string key = Trim(parts[k].substr(0, eq));
                std::string val = Trim(parts[k].substr(eq + 1));
                if (EqualsIgnoreCase(key, "default")) {
                    p.defaultValue = static_cast<float>(std::atof(val.c_str()));
                } else if (EqualsIgnoreCase(key, "min")) {
                    p.minValue = static_cast<float>(std::atof(val.c_str()));
                } else if (EqualsIgnoreCase(key, "max")) {
                    p.maxValue = static_cast<float>(std::atof(val.c_str()));
                } else if (EqualsIgnoreCase(key, "step")) {
                    p.stepSize = static_cast<float>(std::atof(val.c_str()));
                } else if (EqualsIgnoreCase(key, "suffix")) {
                    p.unitSuffix = val;
                } else if (EqualsIgnoreCase(key, "decimals")) {
                    p.decimals = std::atoi(val.c_str());
                }
            }

            if (p.maxValue < p.minValue) std::swap(p.minValue, p.maxValue);
            p.defaultValue = std::clamp(p.defaultValue, p.minValue, p.maxValue);
            p.value = p.defaultValue;
            outFx.params.push_back(std::move(p));
            outHasExplicitParams = true;
        }
    }
}

ShaderRegistry& ShaderRegistry::Get() {
    static ShaderRegistry inst;
    return inst;
}

void ShaderRegistry::Initialize(const std::wstring& customShadersDir) {
    std::wstring shadersDir = customShadersDir.empty() ? GetExternalShadersDir() : customShadersDir;
    EnsureDirRecursive(shadersDir);

    {
        std::lock_guard<std::mutex> lock(g_regMtx);
        m_effects.clear();
        m_activeShadersDir = shadersDir;
    }
    // Register built-in modular shaders here.
    // Users can also drop custom .hlsl files directly into the active shaders directory.
    RegisterShader(MakePixelationShader());

    // Discover external custom .hlsl shaders and overrides
    std::wstring pattern = shadersDir + L"\\*.hlsl";
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring fname(fd.cFileName);
            if (fname.empty() || fname[0] == L'_') continue;

            std::wstring fullPath = shadersDir + L"\\" + fname;
            std::string hlsl;
            if (!ReadFileText(fullPath, hlsl) || hlsl.empty()) continue;

            std::wstring wstem = fname;
            auto dot = wstem.find_last_of(L'.');
            if (dot != std::wstring::npos) wstem = wstem.substr(0, dot);
            std::string fileStem = WideToUtf8Ascii(wstem);

            ShaderEffect parsed;
            bool hasName = false, hasOrder = false, hasParams = false;
            ParseExternalShaderMetadata(hlsl, fileStem, parsed, hasName, hasOrder, hasParams);
            parsed.externalPath = fullPath;
            parsed.lastWriteTime = GetFileWriteTime64(fullPath);

            std::lock_guard<std::mutex> lock(g_regMtx);
            auto it = std::find_if(m_effects.begin(), m_effects.end(), [&](const ShaderEffect& e) {
                return EqualsIgnoreCase(e.id, parsed.id);
            });
            if (it != m_effects.end()) {
                it->hlslSource = std::move(parsed.hlslSource);
                it->externalPath = std::move(parsed.externalPath);
                it->lastWriteTime = parsed.lastWriteTime;
                if (hasName) it->toggleLabel = std::move(parsed.toggleLabel);
                if (hasOrder) it->order = parsed.order;
                if (hasParams) it->params = std::move(parsed.params);
                VSLOG("External HLSL override loaded for '%s'", it->id.c_str());
            } else {
                VSLOG("Registered external custom shader '%s' (%s) with %zu param(s)",
                    parsed.id.c_str(), parsed.toggleLabel.c_str(), parsed.params.size());
                m_effects.push_back(std::move(parsed));
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    {
        std::lock_guard<std::mutex> lock(g_regMtx);
        std::stable_sort(m_effects.begin(), m_effects.end(), [](const ShaderEffect& a, const ShaderEffect& b) {
            if (a.order != b.order) return a.order < b.order;
            return a.id < b.id;
        });
    }

    LoadConfig();
    VSLOG("ShaderRegistry initialized with %zu shader(s).", Count());
}

std::wstring ShaderRegistry::GetActiveShadersDir() const {
    std::lock_guard<std::mutex> lock(g_regMtx);
    return m_activeShadersDir;
}

void ShaderRegistry::RegisterShader(ShaderEffect effect) {
    std::lock_guard<std::mutex> lock(g_regMtx);
    m_effects.push_back(std::move(effect));
}

size_t ShaderRegistry::Count() const {
    std::lock_guard<std::mutex> lock(g_regMtx);
    return m_effects.size();
}

std::vector<ShaderEffect> ShaderRegistry::GetEffectsCopy() const {
    std::lock_guard<std::mutex> lock(g_regMtx);
    return m_effects;
}

bool ShaderRegistry::IsEnabled(size_t index) const {
    std::lock_guard<std::mutex> lock(g_regMtx);
    if (index >= m_effects.size()) return false;
    return m_effects[index].enabled;
}

void ShaderRegistry::SetEnabled(size_t index, bool enabled) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(g_regMtx);
        if (index < m_effects.size() && m_effects[index].enabled != enabled) {
            m_effects[index].enabled = enabled;
            changed = true;
            VSLOG("Shader '%s' enabled = %s", m_effects[index].id.c_str(), enabled ? "true" : "false");
        }
    }
    if (changed) SaveConfig();
}

float ShaderRegistry::GetParamValue(size_t shaderIndex, size_t paramIndex) const {
    std::lock_guard<std::mutex> lock(g_regMtx);
    if (shaderIndex >= m_effects.size()) return 0.0f;
    const auto& params = m_effects[shaderIndex].params;
    if (paramIndex >= params.size()) return 0.0f;
    return params[paramIndex].value;
}

void ShaderRegistry::SetParamValue(size_t shaderIndex, size_t paramIndex, float value) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(g_regMtx);
        if (shaderIndex < m_effects.size() && paramIndex < m_effects[shaderIndex].params.size()) {
            auto& p = m_effects[shaderIndex].params[paramIndex];
            float clamped = std::clamp(value, p.minValue, p.maxValue);
            if (p.stepSize > 0.0f) {
                clamped = std::round((clamped - p.minValue) / p.stepSize) * p.stepSize + p.minValue;
                clamped = std::clamp(clamped, p.minValue, p.maxValue);
            }
            if (std::fabs(p.value - clamped) > 1e-4f) {
                p.value = clamped;
                changed = true;
            }
        }
    }
    if (changed) SaveConfig();
}

void ShaderRegistry::ResetParam(size_t shaderIndex, size_t paramIndex) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(g_regMtx);
        if (shaderIndex < m_effects.size() && paramIndex < m_effects[shaderIndex].params.size()) {
            auto& p = m_effects[shaderIndex].params[paramIndex];
            if (std::fabs(p.value - p.defaultValue) > 1e-4f) {
                p.value = p.defaultValue;
                changed = true;
            }
        }
    }
    if (changed) SaveConfig();
}

void ShaderRegistry::ResetAllToDefaults() {
    {
        std::lock_guard<std::mutex> lock(g_regMtx);
        for (auto& fx : m_effects) {
            fx.enabled = fx.defaultEnabled;
            for (auto& p : fx.params) {
                p.value = p.defaultValue;
            }
        }
    }
    VSLOG("All shaders reset to defaults.");
    SaveConfig();
}

void ShaderRegistry::GetRenderSnapshot(std::vector<ShaderPassSnapshot>& outPasses) const {
    outPasses.clear();
    std::lock_guard<std::mutex> lock(g_regMtx);
    for (size_t i = 0; i < m_effects.size(); ++i) {
        const auto& fx = m_effects[i];
        if (!fx.enabled) continue;
        ShaderPassSnapshot snap;
        snap.shaderIndex = i;
        snap.enabled = true;
        snap.generation = fx.generation;
        for (size_t j = 0; j < fx.params.size() && j < kMaxParamsPerShader; ++j) {
            snap.params[j] = fx.params[j].value;
        }
        outPasses.push_back(snap);
    }
}

std::string ShaderRegistry::GetResolvedHLSL(size_t index) const {
    std::lock_guard<std::mutex> lock(g_regMtx);
    if (index >= m_effects.size()) return {};
    return m_effects[index].hlslSource;
}

void ShaderRegistry::CheckHotReloads() {
    static ULONGLONG s_lastCheckMs = 0;
    ULONGLONG now = GetTickCount64();
    if (now - s_lastCheckMs < 1000) return;
    s_lastCheckMs = now;

    std::lock_guard<std::mutex> lock(g_regMtx);
    for (auto& fx : m_effects) {
        if (fx.externalPath.empty()) continue;
        uint64_t wt = GetFileWriteTime64(fx.externalPath);
        if (wt != 0 && wt != fx.lastWriteTime) {
            std::string newSrc;
            if (ReadFileText(fx.externalPath, newSrc) && !newSrc.empty()) {
                fx.hlslSource = std::move(newSrc);
                fx.lastWriteTime = wt;
                fx.generation++;
                VSLOG("Hot-reloaded external HLSL '%s' (gen %u)", fx.id.c_str(), fx.generation);
            }
        }
    }
}

bool ShaderRegistry::ApplyBeforeHUD() const {
    std::lock_guard<std::mutex> lock(g_regMtx);
    return m_applyBeforeHUD;
}

void ShaderRegistry::LoadConfig() {
    std::wstring path = GetConfigPath();
    std::lock_guard<std::mutex> lock(g_regMtx);

    int beforeHud = GetPrivateProfileIntW(L"General", L"ApplyBeforeHUD", 1, path.c_str());
    m_applyBeforeHUD = (beforeHud != 0);

    for (auto& fx : m_effects) {
        std::wstring sec(fx.id.begin(), fx.id.end());
        int en = GetPrivateProfileIntW(sec.c_str(), L"Enabled", fx.defaultEnabled ? 1 : 0, path.c_str());
        fx.enabled = (en != 0);

        for (auto& p : fx.params) {
            std::wstring key(p.id.begin(), p.id.end());
            wchar_t buf[64] = {};
            GetPrivateProfileStringW(sec.c_str(), key.c_str(), L"", buf, 64, path.c_str());
            if (buf[0] != L'\0') {
                float parsed = static_cast<float>(_wtof(buf));
                p.value = std::clamp(parsed, p.minValue, p.maxValue);
            } else {
                p.value = p.defaultValue;
            }
        }
    }
}

void ShaderRegistry::SaveConfig() const {
    std::wstring path = GetConfigPath();
    std::lock_guard<std::mutex> lock(g_regMtx);

    WritePrivateProfileStringW(L"General", L"ApplyBeforeHUD", m_applyBeforeHUD ? L"1" : L"0", path.c_str());

    for (const auto& fx : m_effects) {
        std::wstring sec(fx.id.begin(), fx.id.end());
        WritePrivateProfileStringW(sec.c_str(), L"Enabled", fx.enabled ? L"1" : L"0", path.c_str());
        for (const auto& p : fx.params) {
            std::wstring key(p.id.begin(), p.id.end());
            wchar_t buf[64] = {};
            swprintf_s(buf, L"%.4f", p.value);
            WritePrivateProfileStringW(sec.c_str(), key.c_str(), buf, path.c_str());
        }
    }
}

} // namespace vs_shaders
