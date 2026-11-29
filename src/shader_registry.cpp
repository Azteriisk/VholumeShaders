#include "shader_registry.h"
#include "shaders/pixelation.h"
#include "log.h"
#include <windows.h>
#include <mutex>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cmath>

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

static std::wstring GetExternalShaderPath(const std::string& id) {
    wchar_t modPath[MAX_PATH] = {};
    HMODULE self = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&GetConfigPath), &self);
    GetModuleFileNameW(self, modPath, MAX_PATH);
    std::wstring dir(modPath);
    auto slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir = dir.substr(0, slash);
    std::wstring wid(id.begin(), id.end());
    return dir + L"\\VholumeShaders\\shaders\\" + wid + L".hlsl";
}

ShaderRegistry& ShaderRegistry::Get() {
    static ShaderRegistry inst;
    return inst;
}

void ShaderRegistry::Initialize() {
    {
        std::lock_guard<std::mutex> lock(g_regMtx);
        m_effects.clear();
    }
    // Register built-in modular shaders here.
    // To add new styling/shader options in the future, simply create a new
    // header under src/shaders/ and call RegisterShader(MakeYourShader()).
    RegisterShader(MakePixelationShader());

    LoadConfig();
    VSLOG("ShaderRegistry initialized with %zu shader(s).", Count());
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
        for (size_t j = 0; j < fx.params.size() && j < kMaxParamsPerShader; ++j) {
            snap.params[j] = fx.params[j].value;
        }
        outPasses.push_back(snap);
    }
}

std::string ShaderRegistry::GetResolvedHLSL(size_t index) const {
    std::lock_guard<std::mutex> lock(g_regMtx);
    if (index >= m_effects.size()) return {};
    const auto& fx = m_effects[index];

    std::wstring extPath = GetExternalShaderPath(fx.id);
    std::ifstream ifs(extPath, std::ios::binary);
    if (ifs.is_open()) {
        std::ostringstream ss;
        ss << ifs.rdbuf();
        VSLOG("Loaded external HLSL override for '%s'", fx.id.c_str());
        return ss.str();
    }
    return fx.hlslSource;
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
