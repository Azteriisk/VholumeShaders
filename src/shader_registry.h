#pragma once
#include <string>
#include <vector>
#include <array>
#include <cstdint>

namespace vs_shaders {

constexpr size_t kMaxParamsPerShader = 8;

struct ShaderFloatParam {
    std::string id;          // INI key, e.g. "TargetHeight"
    std::string label;       // Native Settings UI label, e.g. "PIXEL RESOLUTION"
    float defaultValue = 0.0f;
    float minValue = 0.0f;
    float maxValue = 1.0f;
    float stepSize = 0.01f;
    std::string unitSuffix;  // e.g. "p", "%", "x"
    int decimals = 0;        // formatting precision in UI readout
    float value = 0.0f;
};

struct ShaderEffect {
    std::string id;          // Unique identifier + INI section + optional external .hlsl filename
    std::string toggleLabel; // Native Settings UI checkbox label, e.g. "PIXELATION"
    std::string hlslSource;  // Embedded HLSL pixel shader source (PSMain)
    int order = 100;             // Execution & Settings UI sort order (lower runs first)
    bool defaultEnabled = false;
    bool enabled = false;
    std::vector<ShaderFloatParam> params;
    std::wstring externalPath;   // Populated when loaded/overridden from an external .hlsl file
    uint64_t lastWriteTime = 0;  // FILETIME packed into uint64 for live hot-reload checks
    uint32_t generation = 0;     // Incremented whenever external HLSL hot-reloads
};

// Lightweight lock-free-friendly snapshot copied each frame for the Render Thread.
struct ShaderPassSnapshot {
    size_t shaderIndex = 0;
    bool enabled = false;
    uint32_t generation = 0;
    std::array<float, kMaxParamsPerShader> params = {};
};

class ShaderRegistry {
public:
    static ShaderRegistry& Get();

    // Register built-in shaders, discover external .hlsl files, and load saved INI state.
    void Initialize(const std::wstring& customShadersDir = L"");

    // Active external shaders directory.
    std::wstring GetActiveShadersDir() const;

    // Register a new shader pass (call during Initialize).
    void RegisterShader(ShaderEffect effect);

    // Accessors for UI / GameThread (mutex-protected).
    size_t Count() const;
    std::vector<ShaderEffect> GetEffectsCopy() const;

    bool IsEnabled(size_t index) const;
    void SetEnabled(size_t index, bool enabled);

    float GetParamValue(size_t shaderIndex, size_t paramIndex) const;
    void SetParamValue(size_t shaderIndex, size_t paramIndex, float value);
    void ResetParam(size_t shaderIndex, size_t paramIndex);
    void ResetAllToDefaults();

    // Fast render-thread snapshot of all currently enabled passes.
    void GetRenderSnapshot(std::vector<ShaderPassSnapshot>& outPasses) const;

    // Resolve HLSL source (checks external VholumeShaders\shaders\<id>.hlsl first, falls back to embedded).
    std::string GetResolvedHLSL(size_t index) const;

    // Poll external .hlsl modification timestamps (throttled to ~1 Hz); bumps generation on change.
    void CheckHotReloads();

    // INI persistence (%LOCALAPPDATA%\VHOLUME\Saved\Config\Windows\VholumeShaders.ini).
    void LoadConfig();
    void SaveConfig() const;

    // Optional debug / user setting: apply before HUD (default true) or post-UI fallback.
    bool ApplyBeforeHUD() const;

private:
    ShaderRegistry() = default;
    std::vector<ShaderEffect> m_effects;
    std::wstring m_activeShadersDir;
    bool m_applyBeforeHUD = true;
};

} // namespace vs_shaders
