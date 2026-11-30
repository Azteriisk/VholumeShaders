#include <windows.h>
#include <tlhelp32.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include "log.h"
#include "shader_registry.h"
#include "shaders/pixelation.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kHotkeyToggleOverlay = 1;
constexpr int kHotkeyTogglePanel   = 2;

constexpr int kIdMasterEnable = 1001;
constexpr int kIdResetAll     = 1002;
constexpr int kIdOpenShaders  = 1003;
constexpr int kIdReload       = 1004;
constexpr int kIdBaseDyn      = 2000;

constexpr COLORREF kBgColor     = RGB(24, 24, 28);
constexpr COLORREF kCardColor   = RGB(32, 32, 38);
constexpr COLORREF kBtnColor    = RGB(44, 44, 52);
constexpr COLORREF kBtnBorder   = RGB(74, 74, 88);
constexpr COLORREF kTextColor   = RGB(234, 234, 240);
constexpr COLORREF kMutedColor  = RGB(164, 166, 178);
constexpr COLORREF kAccentColor = RGB(120, 210, 150);

struct alignas(16) ShaderCBData {
    float ViewportSize[2];
    float InvViewportSize[2];
    float Time;
    float Pad0;
    float Pad1;
    float Pad2;
    float Params[8];
};
static_assert(sizeof(ShaderCBData) == 64, "ShaderCBData must be 64 bytes");

struct ParamRowUI {
    size_t shaderIndex = 0;
    size_t paramIndex = 0;
    HWND slider = nullptr;
    HWND valueLabel = nullptr;
    HWND resetBtn = nullptr;
    int sliderCtrlId = 0;
    int resetCtrlId = 0;
    float minVal = 0.0f;
    float maxVal = 1.0f;
    float stepSize = 1.0f;
    int numSteps = 1;
    int decimals = 0;
    std::string suffix;
};

struct ShaderGroupUI {
    size_t shaderIndex = 0;
    HWND checkBox = nullptr;
    HWND label = nullptr;
    int checkCtrlId = 0;
    int labelCtrlId = 0;
    std::vector<ParamRowUI> params;
};

HWND g_controlHwnd = nullptr;
HWND g_overlayHwnd = nullptr;
HWND g_statusLabel = nullptr;
HWND g_masterCheck = nullptr;
HWND g_masterLabel = nullptr;
HWND g_btnResetAll = nullptr;
HWND g_btnOpenDir  = nullptr;
HWND g_btnReload   = nullptr;

HBRUSH g_bgBrush = nullptr;
HFONT g_fontNormal = nullptr;
HFONT g_fontBold = nullptr;
HFONT g_fontTitle = nullptr;

std::vector<ShaderGroupUI> g_shaderUI;
std::vector<HWND> g_dynamicControls;

bool g_masterEnabled = true;
std::atomic<bool> g_uiDirty{ true };
std::wstring g_shadersDir;
std::wstring g_lastStatusText;
auto g_startTime = std::chrono::steady_clock::now();

std::wstring ToWide(const std::string& s) {
    return std::wstring(s.begin(), s.end());
}

std::wstring FormatParamValue(float val, int decimals, const std::string& suffix) {
    wchar_t buf[64] = {};
    if (decimals <= 0) {
        swprintf_s(buf, L"%.0f", val);
    } else if (decimals == 1) {
        swprintf_s(buf, L"%.1f", val);
    } else {
        swprintf_s(buf, L"%.2f", val);
    }
    std::wstring out(buf);
    out += ToWide(suffix);
    return out;
}

std::wstring GetExeDirectory() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path);
    auto slash = s.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? s.substr(0, slash) : L".";
}

DXGI_FORMAT MakeViewFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default:
            return fmt;
    }
}

bool CompileShaderBlob(const std::string& src, const char* entry, const char* target, ComPtr<ID3DBlob>& outBlob) {
    static pD3DCompile s_d3dCompile = nullptr;
    if (!s_d3dCompile) {
        HMODULE mod = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!mod) mod = LoadLibraryW(L"d3dcompiler_43.dll");
        if (mod) s_d3dCompile = reinterpret_cast<pD3DCompile>(GetProcAddress(mod, "D3DCompile"));
        if (!s_d3dCompile) {
            VSLOG("ERROR: Could not load d3dcompiler_47.dll");
            return false;
        }
    }
    ComPtr<ID3DBlob> err;
    HRESULT hr = s_d3dCompile(
        src.data(), src.size(), nullptr, nullptr, nullptr,
        entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        outBlob.GetAddressOf(), err.GetAddressOf());
    if (FAILED(hr)) {
        VSLOG("D3DCompile failed (%s/%s) hr=0x%08X: %s",
            entry, target, static_cast<unsigned>(hr),
            err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown");
        return false;
    }
    return true;
}

// ============================================================================
// VHOLUME Window Discovery (read-only OS window enumeration, zero injection)
// ============================================================================
struct GameWindowInfo {
    HWND hwnd = nullptr;
    RECT clientRectScreen = {};
    UINT width = 0;
    UINT height = 0;
};

static bool IsVholumeProcess(DWORD pid) {
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return false;
    wchar_t img[MAX_PATH] = {};
    DWORD sz = MAX_PATH;
    bool match = false;
    if (QueryFullProcessImageNameW(hProc, 0, img, &sz)) {
        const wchar_t* base = wcsrchr(img, L'\\');
        base = base ? (base + 1) : img;
        if (_wcsicmp(base, L"VHOLUME-Win64-Shipping.exe") == 0) {
            match = true;
        }
    }
    CloseHandle(hProc);
    return match;
}

// ============================================================================
// Steam Launch Option Wrapper Support (--launch %command%)
// ============================================================================
bool IsVholumeShippingProcessRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"VHOLUME-Win64-Shipping.exe") == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

void ParseLaunchOptions(bool& outLaunchMode, bool& outShowPanel,
                        std::wstring& outChildCmdLine, std::wstring& outChildWorkDir) {
    outLaunchMode = false;
    outShowPanel = false;
    outChildCmdLine.clear();
    outChildWorkDir.clear();

    const wchar_t* p = GetCommandLineW();
    if (!p) return;

    // Skip argv[0] (quoted or unquoted)
    if (*p == L'"') {
        ++p;
        while (*p && *p != L'"') ++p;
        if (*p) ++p;
    } else {
        while (*p && *p != L' ' && *p != L'\t') ++p;
    }

    while (*p) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) break;
        const wchar_t* tokStart = p;
        while (*p && *p != L' ' && *p != L'\t') ++p;
        std::wstring tok(tokStart, p);

        if (_wcsicmp(tok.c_str(), L"--show-panel") == 0) {
            outShowPanel = true;
        } else if (_wcsicmp(tok.c_str(), L"--launch") == 0) {
            while (*p == L' ' || *p == L'\t') ++p;
            outChildCmdLine = p; // preserve Steam's %command% verbatim (quotes + extra args)
            outLaunchMode = !outChildCmdLine.empty();
            break;
        }
    }

    if (outLaunchMode) {
        std::wstring exe;
        if (outChildCmdLine[0] == L'"') {
            size_t end = outChildCmdLine.find(L'"', 1);
            exe = outChildCmdLine.substr(1, end == std::wstring::npos ? std::wstring::npos : end - 1);
        } else {
            size_t end = outChildCmdLine.find_first_of(L" \t");
            exe = outChildCmdLine.substr(0, end);
        }
        size_t slash = exe.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            std::wstring dir = exe.substr(0, slash);
            DWORD attr = GetFileAttributesW(dir.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                outChildWorkDir = dir;
            }
        }
    }
}

GameWindowInfo FindVholumeWindow() {
    struct SearchCtx {
        GameWindowInfo best;
        uint64_t bestArea = 0;
    } ctx;

    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == 0 || !IsVholumeProcess(pid)) return TRUE;

        RECT rc{};
        if (!GetClientRect(hwnd, &rc)) return TRUE;
        LONG w = rc.right - rc.left;
        LONG h = rc.bottom - rc.top;
        if (w < 320 || h < 200) return TRUE;

        POINT tl{ rc.left, rc.top };
        POINT br{ rc.right, rc.bottom };
        if (!ClientToScreen(hwnd, &tl) || !ClientToScreen(hwnd, &br)) return TRUE;

        uint64_t area = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
        auto* sc = reinterpret_cast<SearchCtx*>(lp);
        if (area > sc->bestArea) {
            sc->bestArea = area;
            sc->best.hwnd = hwnd;
            sc->best.clientRectScreen = { tl.x, tl.y, br.x, br.y };
            sc->best.width = static_cast<UINT>(w);
            sc->best.height = static_cast<UINT>(h);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    return ctx.best;
}

// ============================================================================
// External D3D11 + DXGI Desktop Duplication Shader Pipeline
// ============================================================================
class OverlayEngine {
public:
    bool Initialize(HWND overlayHwnd) {
        m_overlayHwnd = overlayHwnd;

        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL flOut = D3D_FEATURE_LEVEL_11_0;
        const D3D_FEATURE_LEVEL flReq = D3D_FEATURE_LEVEL_11_0;
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            &flReq, 1, D3D11_SDK_VERSION,
            m_device.GetAddressOf(), &flOut, m_ctx.GetAddressOf());
        if (FAILED(hr)) {
            VSLOG("D3D11CreateDevice failed hr=0x%08X", static_cast<unsigned>(hr));
            return false;
        }

        // Compile fullscreen VS
        ComPtr<ID3DBlob> vsBlob;
        if (!CompileShaderBlob(vs_shaders::kFullscreenVS, "VSMain", "vs_5_0", vsBlob)) return false;
        if (FAILED(m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, m_vs.GetAddressOf()))) {
            return false;
        }

        // Constant buffer
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(ShaderCBData);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&cbd, nullptr, m_cb.GetAddressOf()))) return false;

        // Samplers
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(m_device->CreateSamplerState(&sd, m_pointSampler.GetAddressOf()))) return false;

        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        if (FAILED(m_device->CreateSamplerState(&sd, m_linearSampler.GetAddressOf()))) return false;

        // Pipeline states
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = FALSE;
        if (FAILED(m_device->CreateRasterizerState(&rd, m_rastState.GetAddressOf()))) return false;

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = FALSE;
        if (FAILED(m_device->CreateDepthStencilState(&dsd, m_dsState.GetAddressOf()))) return false;

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable = FALSE;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(m_device->CreateBlendState(&bd, m_blendState.GetAddressOf()))) return false;

        InvalidateAllShaders();
        VSLOG("External Overlay D3D11 engine initialized.");
        return true;
    }

    void InvalidateAllShaders() {
        m_pixelShaders.clear();
        m_compiledGen.clear();
        g_uiDirty.store(true, std::memory_order_relaxed);
    }

    void Shutdown() {
        m_dupl.Reset();
        m_mon = nullptr;
        ReleaseSizeDependent();
        m_swapChain.Reset();
        m_pixelShaders.clear();
        m_compiledGen.clear();
        m_blendState.Reset();
        m_dsState.Reset();
        m_rastState.Reset();
        m_linearSampler.Reset();
        m_pointSampler.Reset();
        m_cb.Reset();
        m_vs.Reset();
        m_ctx.Reset();
        m_device.Reset();
    }

    void RenderFrame(const GameWindowInfo& gameWin, const std::vector<vs_shaders::ShaderPassSnapshot>& passes) {
        if (!m_device || !m_ctx || passes.empty()) return;

        HMONITOR mon = MonitorFromWindow(gameWin.hwnd, MONITOR_DEFAULTTONEAREST);
        if (!EnsureDuplication(mon)) return;
        if (!EnsureSwapChainAndTargets(gameWin.width, gameWin.height)) return;

        for (const auto& pass : passes) {
            EnsureShaderCompiled(pass.shaderIndex, pass.generation);
        }

        // Capture desktop frame
        DXGI_OUTDUPL_FRAME_INFO frameInfo{};
        ComPtr<IDXGIResource> deskRes;
        HRESULT hr = m_dupl->AcquireNextFrame(8, &frameInfo, deskRes.GetAddressOf());
        bool gotNewFrame = false;

        if (SUCCEEDED(hr)) {
            ComPtr<ID3D11Texture2D> deskTex;
            if (SUCCEEDED(deskRes.As(&deskTex))) {
                D3D11_TEXTURE2D_DESC dDesc{};
                deskTex->GetDesc(&dDesc);
                if (EnsureCaptureTexture(gameWin.width, gameWin.height, dDesc.Format)) {
                    // Compute intersection of VHOLUME client rect with monitor desktop coordinates
                    LONG clipLeft   = std::max(gameWin.clientRectScreen.left, m_monRect.left);
                    LONG clipTop    = std::max(gameWin.clientRectScreen.top, m_monRect.top);
                    LONG clipRight  = std::min(gameWin.clientRectScreen.right, m_monRect.right);
                    LONG clipBottom = std::min(gameWin.clientRectScreen.bottom, m_monRect.bottom);

                    if (clipRight > clipLeft && clipBottom > clipTop) {
                        UINT dstX = static_cast<UINT>(clipLeft - gameWin.clientRectScreen.left);
                        UINT dstY = static_cast<UINT>(clipTop - gameWin.clientRectScreen.top);
                        D3D11_BOX srcBox{};
                        srcBox.left   = static_cast<UINT>(clipLeft - m_monRect.left);
                        srcBox.top    = static_cast<UINT>(clipTop - m_monRect.top);
                        srcBox.front  = 0;
                        srcBox.right  = static_cast<UINT>(clipRight - m_monRect.left);
                        srcBox.bottom = static_cast<UINT>(clipBottom - m_monRect.top);
                        srcBox.back   = 1;

                        m_ctx->CopySubresourceRegion(
                            m_captureTex.Get(), 0, dstX, dstY, 0,
                            deskTex.Get(), 0, &srcBox);
                        m_hasFrame = true;
                        gotNewFrame = true;
                    }
                }
            }
            m_dupl->ReleaseFrame();
        } else if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            // Keep previous capture texture; re-render only if UI/params/shaders changed
        } else if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
            VSLOG("Desktop Duplication lost (hr=0x%08X), reacquiring...", static_cast<unsigned>(hr));
            m_dupl.Reset();
            m_mon = nullptr;
            return;
        } else {
            return;
        }

        bool dirty = g_uiDirty.exchange(false, std::memory_order_acq_rel);
        if (!m_hasFrame || (!gotNewFrame && !dirty)) return;

        // Execute modular shader passes from m_captureTex -> ping-pong -> m_bbRTV
        m_ctx->CopyResource(m_pingTex[0].Get(), m_captureTex.Get());

        D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
        m_ctx->RSSetViewports(1, &vp);
        m_ctx->RSSetState(m_rastState.Get());
        m_ctx->OMSetDepthStencilState(m_dsState.Get(), 0);
        FLOAT zeroFactor[4] = {};
        m_ctx->OMSetBlendState(m_blendState.Get(), zeroFactor, 0xFFFFFFFF);
        m_ctx->IASetInputLayout(nullptr);
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_ctx->VSSetShader(m_vs.Get(), nullptr, 0);

        ID3D11SamplerState* samplers[2] = { m_pointSampler.Get(), m_linearSampler.Get() };
        m_ctx->PSSetSamplers(0, 2, samplers);
        ID3D11Buffer* cbs[1] = { m_cb.Get() };
        m_ctx->PSSetConstantBuffers(0, 1, cbs);

        float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - g_startTime).count();
        size_t validExecuted = 0;

        for (size_t i = 0; i < passes.size(); ++i) {
            const auto& pass = passes[i];
            if (pass.shaderIndex >= m_pixelShaders.size() || !m_pixelShaders[pass.shaderIndex]) continue;

            int srcSlot = static_cast<int>(validExecuted & 1);
            int dstSlot = 1 - srcSlot;
            bool isLast = true;
            for (size_t k = i + 1; k < passes.size(); ++k) {
                if (passes[k].shaderIndex < m_pixelShaders.size() && m_pixelShaders[passes[k].shaderIndex]) {
                    isLast = false;
                    break;
                }
            }

            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(m_ctx->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                ShaderCBData data{};
                data.ViewportSize[0] = static_cast<float>(m_width);
                data.ViewportSize[1] = static_cast<float>(m_height);
                data.InvViewportSize[0] = 1.0f / static_cast<float>(m_width);
                data.InvViewportSize[1] = 1.0f / static_cast<float>(m_height);
                data.Time = elapsed;
                for (size_t p = 0; p < 8; ++p) data.Params[p] = pass.params[p];
                std::memcpy(mapped.pData, &data, sizeof(data));
                m_ctx->Unmap(m_cb.Get(), 0);
            }

            ID3D11ShaderResourceView* nullSRV[1] = { nullptr };
            m_ctx->PSSetShaderResources(0, 1, nullSRV);

            ID3D11RenderTargetView* targetRTV = isLast ? m_bbRTV.Get() : m_pingRTV[dstSlot].Get();
            m_ctx->OMSetRenderTargets(1, &targetRTV, nullptr);

            ID3D11ShaderResourceView* srcSRV = m_pingSRV[srcSlot].Get();
            m_ctx->PSSetShaderResources(0, 1, &srcSRV);
            m_ctx->PSSetShader(m_pixelShaders[pass.shaderIndex].Get(), nullptr, 0);

            m_ctx->Draw(3, 0);
            validExecuted++;
        }

        ID3D11ShaderResourceView* nullSRV[1] = { nullptr };
        m_ctx->PSSetShaderResources(0, 1, nullSRV);

        if (validExecuted > 0) {
            m_swapChain->Present(0, 0);
        }
    }

private:
    void ReleaseSizeDependent() {
        m_bbRTV.Reset();
        for (int i = 0; i < 2; ++i) {
            m_pingRTV[i].Reset();
            m_pingSRV[i].Reset();
            m_pingTex[i].Reset();
        }
        m_captureTex.Reset();
        m_captureFmt = DXGI_FORMAT_UNKNOWN;
        m_hasFrame = false;
        m_width = 0;
        m_height = 0;
    }

    bool EnsureDuplication(HMONITOR targetMon) {
        if (m_dupl && m_mon == targetMon) return true;
        m_dupl.Reset();
        m_mon = nullptr;
        if (!targetMon) return false;

        ComPtr<IDXGIDevice> dxgiDev;
        if (FAILED(m_device.As(&dxgiDev))) return false;
        ComPtr<IDXGIAdapter> adapter;
        if (FAILED(dxgiDev->GetAdapter(adapter.GetAddressOf()))) return false;

        for (UINT idx = 0;; ++idx) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(idx, output.GetAddressOf()) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == targetMon) {
                ComPtr<IDXGIOutput1> out1;
                if (SUCCEEDED(output.As(&out1))) {
                    HRESULT hr = out1->DuplicateOutput(m_device.Get(), m_dupl.GetAddressOf());
                    if (SUCCEEDED(hr)) {
                        m_mon = targetMon;
                        m_monRect = desc.DesktopCoordinates;
                        VSLOG("Desktop Duplication ready on monitor (%ld,%ld)-(%ld,%ld)",
                            m_monRect.left, m_monRect.top, m_monRect.right, m_monRect.bottom);
                        return true;
                    }
                    VSLOG("DuplicateOutput failed hr=0x%08X", static_cast<unsigned>(hr));
                }
            }
        }
        return false;
    }

    bool EnsureSwapChainAndTargets(UINT w, UINT h) {
        if (m_swapChain && m_width == w && m_height == h && m_bbRTV) return true;

        ReleaseSizeDependent();

        if (!m_swapChain) {
            ComPtr<IDXGIDevice> dxgiDev;
            ComPtr<IDXGIAdapter> adapter;
            ComPtr<IDXGIFactory2> factory2;
            if (FAILED(m_device.As(&dxgiDev)) ||
                FAILED(dxgiDev->GetAdapter(adapter.GetAddressOf())) ||
                FAILED(adapter->GetParent(IID_PPV_ARGS(factory2.GetAddressOf())))) {
                return false;
            }

            DXGI_SWAP_CHAIN_DESC1 scd{};
            scd.Width = w;
            scd.Height = h;
            scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            scd.SampleDesc.Count = 1;
            scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scd.BufferCount = 2;
            scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            scd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

            ComPtr<IDXGISwapChain1> sc1;
            HRESULT hr = factory2->CreateSwapChainForHwnd(
                m_device.Get(), m_overlayHwnd, &scd, nullptr, nullptr, sc1.GetAddressOf());
            if (SUCCEEDED(hr)) {
                m_swapChain = sc1;
                VSLOG("Created overlay SwapChain (FLIP_DISCARD) %ux%u", w, h);
            } else {
                // Fallback to DISCARD if flip-model is unavailable
                ComPtr<IDXGIFactory> factory1;
                if (FAILED(adapter->GetParent(IID_PPV_ARGS(factory1.GetAddressOf())))) return false;
                DXGI_SWAP_CHAIN_DESC legacy{};
                legacy.BufferCount = 1;
                legacy.BufferDesc.Width = w;
                legacy.BufferDesc.Height = h;
                legacy.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                legacy.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                legacy.OutputWindow = m_overlayHwnd;
                legacy.SampleDesc.Count = 1;
                legacy.Windowed = TRUE;
                legacy.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
                hr = factory1->CreateSwapChain(m_device.Get(), &legacy, m_swapChain.GetAddressOf());
                if (FAILED(hr)) {
                    VSLOG("Overlay CreateSwapChain failed hr=0x%08X", static_cast<unsigned>(hr));
                    return false;
                }
                VSLOG("Created overlay SwapChain (DISCARD fallback) %ux%u", w, h);
            }
            factory2->MakeWindowAssociation(m_overlayHwnd, DXGI_MWA_NO_ALT_ENTER);
        } else {
            HRESULT hr = m_swapChain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
            if (FAILED(hr)) {
                VSLOG("Overlay ResizeBuffers(%ux%u) failed hr=0x%08X", w, h, static_cast<unsigned>(hr));
                return false;
            }
        }

        ComPtr<ID3D11Texture2D> bb;
        if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(bb.GetAddressOf())))) return false;
        if (FAILED(m_device->CreateRenderTargetView(bb.Get(), nullptr, m_bbRTV.GetAddressOf()))) return false;

        m_width = w;
        m_height = h;
        return true;
    }

    bool EnsureCaptureTexture(UINT w, UINT h, DXGI_FORMAT fmt) {
        if (m_captureTex && m_captureFmt == fmt && m_width == w && m_height == h && m_pingTex[0]) return true;

        m_captureTex.Reset();
        for (int i = 0; i < 2; ++i) {
            m_pingRTV[i].Reset();
            m_pingSRV[i].Reset();
            m_pingTex[i].Reset();
        }
        m_hasFrame = false;

        D3D11_TEXTURE2D_DESC ctd{};
        ctd.Width = w;
        ctd.Height = h;
        ctd.MipLevels = 1;
        ctd.ArraySize = 1;
        ctd.Format = fmt;
        ctd.SampleDesc.Count = 1;
        ctd.Usage = D3D11_USAGE_DEFAULT;
        ctd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_device->CreateTexture2D(&ctd, nullptr, m_captureTex.GetAddressOf()))) return false;

        DXGI_FORMAT viewFmt = MakeViewFormat(fmt);
        D3D11_TEXTURE2D_DESC ptd = ctd;
        ptd.Format = viewFmt;
        ptd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = viewFmt;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MipLevels = 1;

        D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
        rtvd.Format = viewFmt;
        rtvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;

        for (int i = 0; i < 2; ++i) {
            if (FAILED(m_device->CreateTexture2D(&ptd, nullptr, m_pingTex[i].GetAddressOf()))) return false;
            if (FAILED(m_device->CreateShaderResourceView(m_pingTex[i].Get(), &srvd, m_pingSRV[i].GetAddressOf()))) return false;
            if (FAILED(m_device->CreateRenderTargetView(m_pingTex[i].Get(), &rtvd, m_pingRTV[i].GetAddressOf()))) return false;
        }

        m_captureFmt = fmt;
        VSLOG("Overlay capture + ping-pong targets ready: %ux%u fmt=%d", w, h, static_cast<int>(fmt));
        return true;
    }

    void EnsureShaderCompiled(size_t idx, uint32_t targetGen) {
        if (idx >= m_pixelShaders.size()) {
            m_pixelShaders.resize(idx + 1);
            m_compiledGen.resize(idx + 1, UINT32_MAX);
        }
        if (m_compiledGen[idx] == targetGen) return;

        std::string hlsl = vs_shaders::ShaderRegistry::Get().GetResolvedHLSL(idx);
        ComPtr<ID3DBlob> psBlob;
        if (CompileShaderBlob(hlsl, "PSMain", "ps_5_0", psBlob)) {
            ComPtr<ID3D11PixelShader> newPS;
            HRESULT hr = m_device->CreatePixelShader(
                psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, newPS.GetAddressOf());
            if (SUCCEEDED(hr)) {
                m_pixelShaders[idx] = std::move(newPS);
                VSLOG("Overlay compiled shader #%zu (gen %u) OK", idx, targetGen);
            } else {
                VSLOG("Overlay CreatePixelShader #%zu failed hr=0x%08X", idx, static_cast<unsigned>(hr));
            }
        }
        m_compiledGen[idx] = targetGen;
    }

    HWND m_overlayHwnd = nullptr;
    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_ctx;
    ComPtr<IDXGISwapChain> m_swapChain;
    ComPtr<ID3D11RenderTargetView> m_bbRTV;

    ComPtr<IDXGIOutputDuplication> m_dupl;
    HMONITOR m_mon = nullptr;
    RECT m_monRect = {};

    ComPtr<ID3D11Texture2D> m_captureTex;
    DXGI_FORMAT m_captureFmt = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D11Texture2D> m_pingTex[2];
    ComPtr<ID3D11ShaderResourceView> m_pingSRV[2];
    ComPtr<ID3D11RenderTargetView> m_pingRTV[2];

    ComPtr<ID3D11VertexShader> m_vs;
    std::vector<ComPtr<ID3D11PixelShader>> m_pixelShaders;
    std::vector<uint32_t> m_compiledGen;
    ComPtr<ID3D11Buffer> m_cb;
    ComPtr<ID3D11SamplerState> m_pointSampler;
    ComPtr<ID3D11SamplerState> m_linearSampler;
    ComPtr<ID3D11RasterizerState> m_rastState;
    ComPtr<ID3D11DepthStencilState> m_dsState;
    ComPtr<ID3D11BlendState> m_blendState;

    UINT m_width = 0;
    UINT m_height = 0;
    bool m_hasFrame = false;
};

OverlayEngine g_engine;

// ============================================================================
// Dark-Themed Control Panel UI
// ============================================================================
void DestroyDynamicControls() {
    for (HWND h : g_dynamicControls) {
        if (IsWindow(h)) DestroyWindow(h);
    }
    g_dynamicControls.clear();
    g_shaderUI.clear();
}

void SyncControlPanelFromRegistry() {
    auto& reg = vs_shaders::ShaderRegistry::Get();
    if (g_masterCheck) {
        SendMessageW(g_masterCheck, BM_SETCHECK, g_masterEnabled ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    for (const auto& sg : g_shaderUI) {
        bool en = reg.IsEnabled(sg.shaderIndex);
        if (sg.checkBox) {
            SendMessageW(sg.checkBox, BM_SETCHECK, en ? BST_CHECKED : BST_UNCHECKED, 0);
        }
        for (const auto& pr : sg.params) {
            float val = reg.GetParamValue(pr.shaderIndex, pr.paramIndex);
            int pos = (pr.stepSize > 0.0f)
                ? static_cast<int>(std::lround((val - pr.minVal) / pr.stepSize))
                : 0;
            pos = std::clamp(pos, 0, pr.numSteps);
            if (pr.slider) SendMessageW(pr.slider, TBM_SETPOS, TRUE, pos);
            if (pr.valueLabel) {
                std::wstring txt = FormatParamValue(val, pr.decimals, pr.suffix);
                SetWindowTextW(pr.valueLabel, txt.c_str());
            }
        }
    }
}

void RebuildControlPanelLayout() {
    DestroyDynamicControls();

    const int padX = 16;
    const int clientW = 480;
    int y = 68;
    int nextId = kIdBaseDyn;

    auto makeCtrl = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int cy, int w, int h, int id, HFONT font) {
        HWND hw = CreateWindowExW(
            0, cls, text, WS_CHILD | WS_VISIBLE | style,
            x, cy, w, h, g_controlHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
        SendMessageW(hw, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        g_dynamicControls.push_back(hw);
        return hw;
    };

    auto effects = vs_shaders::ShaderRegistry::Get().GetEffectsCopy();
    for (size_t i = 0; i < effects.size(); ++i) {
        const auto& fx = effects[i];
        ShaderGroupUI sg;
        sg.shaderIndex = i;
        sg.checkCtrlId = nextId++;
        sg.labelCtrlId = nextId++;

        sg.checkBox = makeCtrl(L"BUTTON", L"", BS_AUTOCHECKBOX, padX, y + 2, 18, 18, sg.checkCtrlId, g_fontBold);
        std::wstring wTitle = ToWide(fx.toggleLabel);
        sg.label = makeCtrl(L"STATIC", wTitle.c_str(), SS_NOTIFY, padX + 24, y, clientW - padX * 2 - 24, 22, sg.labelCtrlId, g_fontBold);
        SendMessageW(sg.checkBox, BM_SETCHECK, fx.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
        y += 26;

        for (size_t p = 0; p < fx.params.size(); ++p) {
            const auto& param = fx.params[p];
            ParamRowUI pr;
            pr.shaderIndex = i;
            pr.paramIndex = p;
            pr.minVal = param.minValue;
            pr.maxVal = param.maxValue;
            pr.stepSize = (param.stepSize > 0.0f) ? param.stepSize : ((param.maxValue - param.minValue) / 100.0f);
            pr.numSteps = std::max(1, static_cast<int>(std::lround((pr.maxVal - pr.minVal) / pr.stepSize)));
            pr.decimals = param.decimals;
            pr.suffix = param.unitSuffix;
            pr.sliderCtrlId = nextId++;
            pr.resetCtrlId = nextId++;

            std::wstring pLabel = ToWide(param.label);
            makeCtrl(L"STATIC", pLabel.c_str(), 0, padX + 20, y + 3, 150, 20, nextId++, g_fontNormal);

            pr.slider = makeCtrl(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS, padX + 172, y, 165, 24, pr.sliderCtrlId, g_fontNormal);
            SendMessageW(pr.slider, TBM_SETRANGE, TRUE, MAKELPARAM(0, pr.numSteps));
            int curPos = static_cast<int>(std::lround((param.value - pr.minVal) / pr.stepSize));
            SendMessageW(pr.slider, TBM_SETPOS, TRUE, std::clamp(curPos, 0, pr.numSteps));

            std::wstring valStr = FormatParamValue(param.value, param.decimals, param.unitSuffix);
            pr.valueLabel = makeCtrl(L"STATIC", valStr.c_str(), SS_RIGHT, padX + 340, y + 3, 56, 20, nextId++, g_fontNormal);
            pr.resetBtn = makeCtrl(L"BUTTON", L"Reset", BS_OWNERDRAW, padX + 402, y, 48, 22, pr.resetCtrlId, g_fontNormal);

            sg.params.push_back(std::move(pr));
            y += 28;
        }
        y += 10;
        g_shaderUI.push_back(std::move(sg));
    }

    y += 6;
    const int btnY = y;
    const int btnW = 136;
    const int gap = 14;
    if (!g_btnResetAll) {
        g_btnResetAll = CreateWindowExW(0, L"BUTTON", L"Reset All", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            padX, btnY, btnW, 28, g_controlHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdResetAll)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(g_btnResetAll, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontNormal), TRUE);
    } else {
        MoveWindow(g_btnResetAll, padX, btnY, btnW, 28, TRUE);
    }
    if (!g_btnOpenDir) {
        g_btnOpenDir = CreateWindowExW(0, L"BUTTON", L"Shaders Folder", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            padX + btnW + gap, btnY, btnW, 28, g_controlHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOpenShaders)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(g_btnOpenDir, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontNormal), TRUE);
    } else {
        MoveWindow(g_btnOpenDir, padX + btnW + gap, btnY, btnW, 28, TRUE);
    }
    if (!g_btnReload) {
        g_btnReload = CreateWindowExW(0, L"BUTTON", L"Reload Shaders", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            padX + (btnW + gap) * 2, btnY, btnW, 28, g_controlHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdReload)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(g_btnReload, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontNormal), TRUE);
    } else {
        MoveWindow(g_btnReload, padX + (btnW + gap) * 2, btnY, btnW, 28, TRUE);
    }

    int desiredClientH = btnY + 46;
    RECT winRc{ 0, 0, clientW, desiredClientH };
    DWORD style = static_cast<DWORD>(GetWindowLongPtrW(g_controlHwnd, GWL_STYLE));
    DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(g_controlHwnd, GWL_EXSTYLE));
    AdjustWindowRectEx(&winRc, style, FALSE, exStyle);
    SetWindowPos(g_controlHwnd, nullptr, 0, 0,
        winRc.right - winRc.left, winRc.bottom - winRc.top,
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(g_controlHwnd, nullptr, TRUE);
}

void UpdateStatusLabel(const std::wstring& msg) {
    if (!g_statusLabel || msg == g_lastStatusText) return;
    g_lastStatusText = msg;
    SetWindowTextW(g_statusLabel, msg.c_str());
}

LRESULT CALLBACK ControlWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND: {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(wParam), &rc, g_bgBrush);
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORDLG: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctrl = reinterpret_cast<HWND>(lParam);
            SetBkColor(hdc, kBgColor);
            if (ctrl == g_statusLabel) {
                SetTextColor(hdc, kAccentColor);
            } else {
                SetTextColor(hdc, kTextColor);
            }
            return reinterpret_cast<LRESULT>(g_bgBrush);
        }
        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
            if (dis && dis->CtlType == ODT_BUTTON) {
                bool pressed = (dis->itemState & ODS_SELECTED) != 0;
                COLORREF fill = pressed ? RGB(60, 60, 74) : kBtnColor;
                HBRUSH br = CreateSolidBrush(fill);
                HPEN pen = CreatePen(PS_SOLID, 1, kBtnBorder);
                HGDIOBJ oldBr = SelectObject(dis->hDC, br);
                HGDIOBJ oldPen = SelectObject(dis->hDC, pen);
                RoundRect(dis->hDC, dis->rcItem.left, dis->rcItem.top, dis->rcItem.right, dis->rcItem.bottom, 6, 6);
                SelectObject(dis->hDC, oldBr);
                SelectObject(dis->hDC, oldPen);
                DeleteObject(br);
                DeleteObject(pen);

                wchar_t text[128] = {};
                GetWindowTextW(dis->hwndItem, text, 128);
                SetBkMode(dis->hDC, TRANSPARENT);
                SetTextColor(dis->hDC, kTextColor);
                DrawTextW(dis->hDC, text, -1, &dis->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            auto& reg = vs_shaders::ShaderRegistry::Get();

            if (id == kIdMasterEnable || (id == kIdMasterEnable + 100 && code == STN_CLICKED)) {
                if (id == kIdMasterEnable + 100) {
                    g_masterEnabled = !g_masterEnabled;
                    SendMessageW(g_masterCheck, BM_SETCHECK, g_masterEnabled ? BST_CHECKED : BST_UNCHECKED, 0);
                } else {
                    g_masterEnabled = (SendMessageW(g_masterCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
                }
                g_uiDirty.store(true, std::memory_order_relaxed);
                return 0;
            }
            if (id == kIdResetAll) {
                reg.ResetAllToDefaults();
                SyncControlPanelFromRegistry();
                g_uiDirty.store(true, std::memory_order_relaxed);
                return 0;
            }
            if (id == kIdOpenShaders) {
                ShellExecuteW(nullptr, L"open", g_shadersDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                return 0;
            }
            if (id == kIdReload) {
                reg.Initialize(g_shadersDir);
                g_engine.InvalidateAllShaders();
                RebuildControlPanelLayout();
                g_uiDirty.store(true, std::memory_order_relaxed);
                VSLOG("Manual Reload Shaders completed (%zu shader(s)).", reg.Count());
                return 0;
            }

            for (const auto& sg : g_shaderUI) {
                if (id == sg.checkCtrlId) {
                    bool chk = (SendMessageW(sg.checkBox, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    reg.SetEnabled(sg.shaderIndex, chk);
                    g_uiDirty.store(true, std::memory_order_relaxed);
                    return 0;
                }
                if (id == sg.labelCtrlId && code == STN_CLICKED) {
                    bool chk = !(SendMessageW(sg.checkBox, BM_GETCHECK, 0, 0) == BST_CHECKED);
                    SendMessageW(sg.checkBox, BM_SETCHECK, chk ? BST_CHECKED : BST_UNCHECKED, 0);
                    reg.SetEnabled(sg.shaderIndex, chk);
                    g_uiDirty.store(true, std::memory_order_relaxed);
                    return 0;
                }
                for (const auto& pr : sg.params) {
                    if (id == pr.resetCtrlId) {
                        reg.ResetParam(pr.shaderIndex, pr.paramIndex);
                        SyncControlPanelFromRegistry();
                        g_uiDirty.store(true, std::memory_order_relaxed);
                        return 0;
                    }
                }
            }
            break;
        }
        case WM_HSCROLL: {
            HWND slider = reinterpret_cast<HWND>(lParam);
            auto& reg = vs_shaders::ShaderRegistry::Get();
            for (const auto& sg : g_shaderUI) {
                for (const auto& pr : sg.params) {
                    if (pr.slider == slider) {
                        int pos = static_cast<int>(SendMessageW(slider, TBM_GETPOS, 0, 0));
                        float val = std::clamp(pr.minVal + pos * pr.stepSize, pr.minVal, pr.maxVal);
                        reg.SetParamValue(pr.shaderIndex, pr.paramIndex, val);
                        float saved = reg.GetParamValue(pr.shaderIndex, pr.paramIndex);
                        SetWindowTextW(pr.valueLabel, FormatParamValue(saved, pr.decimals, pr.suffix).c_str());
                        g_uiDirty.store(true, std::memory_order_relaxed);
                        return 0;
                    }
                }
            }
            break;
        }
        case WM_HOTKEY: {
            if (wParam == kHotkeyToggleOverlay) {
                g_masterEnabled = !g_masterEnabled;
                if (g_masterCheck) {
                    SendMessageW(g_masterCheck, BM_SETCHECK, g_masterEnabled ? BST_CHECKED : BST_UNCHECKED, 0);
                }
                g_uiDirty.store(true, std::memory_order_relaxed);
                VSLOG("Hotkey F8: Master overlay = %s", g_masterEnabled ? "ON" : "OFF");
                return 0;
            }
            if (wParam == kHotkeyTogglePanel) {
                if (IsWindowVisible(hwnd)) {
                    ShowWindow(hwnd, SW_HIDE);
                } else {
                    ShowWindow(hwnd, SW_SHOW);
                    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                    SetForegroundWindow(hwnd);
                }
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    vs_log::Init(L"VholumeOverlay.log");
    g_shadersDir = GetExeDirectory() + L"\\shaders";
    vs_shaders::ShaderRegistry::Get().Initialize(g_shadersDir);
    VSLOG("VholumeOverlay started. Active shaders dir: %ls", g_shadersDir.c_str());

    bool launchMode = false;
    bool showPanelFlag = false;
    std::wstring childCmdLine;
    std::wstring childWorkDir;
    ParseLaunchOptions(launchMode, showPanelFlag, childCmdLine, childWorkDir);

    HANDLE launchedProc = nullptr;
    ULONGLONG launchStartMs = GetTickCount64();
    if (launchMode) {
        VSLOG("Steam launch-option mode: --launch %ls (workdir=%ls, show-panel=%d)",
            childCmdLine.c_str(), childWorkDir.empty() ? L"<inherited>" : childWorkDir.c_str(),
            showPanelFlag ? 1 : 0);

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> mutableCmd(childCmdLine.begin(), childCmdLine.end());
        mutableCmd.push_back(L'\0');
        const wchar_t* workDirPtr = childWorkDir.empty() ? nullptr : childWorkDir.c_str();

        // Plain CreateProcessW: inherits Steam's environment, no suspension, no injection.
        if (CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, FALSE, 0,
                           nullptr, workDirPtr, &si, &pi)) {
            CloseHandle(pi.hThread);
            launchedProc = pi.hProcess;
            VSLOG("Launched game process OK (pid=%lu)", pi.dwProcessId);
        } else {
            VSLOG("ERROR: CreateProcessW failed for launch command (err=%lu)", GetLastError());
        }
    }

    g_bgBrush = CreateSolidBrush(kBgColor);
    g_fontNormal = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_fontBold = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_fontTitle = CreateFontW(-16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

    WNDCLASSEXW ovWc{ sizeof(ovWc) };
    ovWc.lpfnWndProc = OverlayWndProc;
    ovWc.hInstance = hInstance;
    ovWc.lpszClassName = L"VholumeShaderOverlayClass";
    RegisterClassExW(&ovWc);

    g_overlayHwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        ovWc.lpszClassName, L"VholumeShaderOverlay",
        WS_POPUP, 0, 0, 320, 200, nullptr, nullptr, hInstance, nullptr);
    SetLayeredWindowAttributes(g_overlayHwnd, 0, 255, LWA_ALPHA);
    BOOL exclOverlay = SetWindowDisplayAffinity(g_overlayHwnd, 0x00000011 /*WDA_EXCLUDEFROMCAPTURE*/);
    VSLOG("Overlay SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE) = %d (err=%lu)",
        exclOverlay ? 1 : 0, exclOverlay ? 0 : GetLastError());

    WNDCLASSEXW ctrlWc{ sizeof(ctrlWc) };
    ctrlWc.lpfnWndProc = ControlWndProc;
    ctrlWc.hInstance = hInstance;
    ctrlWc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    ctrlWc.hbrBackground = g_bgBrush;
    ctrlWc.lpszClassName = L"VholumeShaderControlClass";
    RegisterClassExW(&ctrlWc);

    DWORD ctrlStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    g_controlHwnd = CreateWindowExW(
        WS_EX_TOPMOST,
        ctrlWc.lpszClassName, L"VholumeShaders Overlay (F8 Toggle | F9 Hide/Show)",
        ctrlStyle, 60, 60, 500, 360, nullptr, nullptr, hInstance, nullptr);

    BOOL useDark = TRUE;
    DwmSetWindowAttribute(g_controlHwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &useDark, sizeof(useDark));
    BOOL exclCtrl = SetWindowDisplayAffinity(g_controlHwnd, 0x00000011 /*WDA_EXCLUDEFROMCAPTURE*/);
    VSLOG("ControlPanel SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE) = %d", exclCtrl ? 1 : 0);

    g_statusLabel = CreateWindowExW(0, L"STATIC", L"Waiting for VHOLUME (Windowed Fullscreen / Windowed)...",
        WS_CHILD | WS_VISIBLE, 16, 12, 448, 20, g_controlHwnd, nullptr, hInstance, nullptr);
    SendMessageW(g_statusLabel, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontTitle), TRUE);

    g_masterCheck = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
        16, 40, 18, 18, g_controlHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdMasterEnable)), hInstance, nullptr);
    SendMessageW(g_masterCheck, BM_SETCHECK, BST_CHECKED, 0);
    g_masterLabel = CreateWindowExW(0, L"STATIC", L"Enable External Shader Overlay (F8)  |  Show/Hide Panel (F9)",
        WS_CHILD | WS_VISIBLE | SS_NOTIFY, 40, 38, 424, 20, g_controlHwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdMasterEnable + 100)), hInstance, nullptr);
    SendMessageW(g_masterLabel, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontNormal), TRUE);

    RebuildControlPanelLayout();

    RegisterHotKey(g_controlHwnd, kHotkeyToggleOverlay, MOD_NOREPEAT, VK_F8);
    RegisterHotKey(g_controlHwnd, kHotkeyTogglePanel, MOD_NOREPEAT, VK_F9);

    if (!g_engine.Initialize(g_overlayHwnd)) {
        MessageBoxW(g_controlHwnd, L"Failed to initialize D3D11 overlay engine. Check VholumeOverlay.log.",
            L"VholumeShaders Overlay", MB_ICONERROR);
        return 1;
    }

    if (launchMode) {
        // Stay out of the way when launched from Steam; F9 opens the panel anytime.
        ShowWindow(g_controlHwnd, showPanelFlag ? SW_SHOWNOACTIVATE : SW_HIDE);
    } else {
        ShowWindow(g_controlHwnd, nCmdShow);
    }
    UpdateWindow(g_controlHwnd);

    MSG msg{};
    bool running = true;
    bool overlayVisible = false;
    RECT lastOvRect = {};
    ULONGLONG lastGamePollMs = 0;
    ULONGLONG lastLaunchCheckMs = 0;
    bool sawShipping = false;
    GameWindowInfo cachedGameWin;

    while (running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) break;

        ULONGLONG now = GetTickCount64();
        if (now - lastGamePollMs >= 200) {
            lastGamePollMs = now;
            cachedGameWin = FindVholumeWindow();
        }

        if (launchMode && now - lastLaunchCheckMs >= 500) {
            lastLaunchCheckMs = now;
            bool shippingAlive = IsVholumeShippingProcessRunning();
            if (shippingAlive) sawShipping = true;
            bool launcherExited = (!launchedProc) || (WaitForSingleObject(launchedProc, 0) == WAIT_OBJECT_0);

            if (sawShipping && !shippingAlive && launcherExited) {
                VSLOG("VHOLUME exited; closing overlay so Steam returns to 'Play'.");
                running = false;
            } else if (!sawShipping && launcherExited && (now - launchStartMs) > 20000) {
                VSLOG("Launched process exited and VHOLUME never appeared within 20s; exiting.");
                running = false;
            }
            if (!running) break;
        }

        auto& reg = vs_shaders::ShaderRegistry::Get();
        reg.CheckHotReloads();
        std::vector<vs_shaders::ShaderPassSnapshot> passes;
        reg.GetRenderSnapshot(passes);

        HWND fg = GetForegroundWindow();
        bool fgIsTargetOrPanel = cachedGameWin.hwnd &&
            (fg == cachedGameWin.hwnd || fg == g_controlHwnd || IsChild(g_controlHwnd, fg));

        bool shouldShow = g_masterEnabled && cachedGameWin.hwnd && !passes.empty() && fgIsTargetOrPanel;

        if (!cachedGameWin.hwnd) {
            UpdateStatusLabel(L"Waiting for VHOLUME (Windowed Fullscreen / Windowed)...");
        } else if (!g_masterEnabled) {
            UpdateStatusLabel(L"Paused (F8 to enable) — VHOLUME untouched (runs valid)");
        } else if (passes.empty()) {
            UpdateStatusLabel(L"Ready: VHOLUME detected — toggle a shader on below");
        } else if (!fgIsTargetOrPanel) {
            UpdateStatusLabel(L"Standby (alt-tabbed) — focus VHOLUME to apply shaders");
        } else {
            wchar_t sb[128] = {};
            swprintf_s(sb, L"Active: VHOLUME (%ux%u) — Zero injection, runs valid",
                cachedGameWin.width, cachedGameWin.height);
            UpdateStatusLabel(sb);
        }

        if (shouldShow) {
            const RECT& r = cachedGameWin.clientRectScreen;
            if (!overlayVisible || std::memcmp(&r, &lastOvRect, sizeof(RECT)) != 0) {
                SetWindowPos(g_overlayHwnd, HWND_TOPMOST,
                    r.left, r.top, r.right - r.left, r.bottom - r.top,
                    SWP_NOACTIVATE | SWP_SHOWWINDOW);
                if (IsWindowVisible(g_controlHwnd)) {
                    SetWindowPos(g_controlHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                }
                lastOvRect = r;
                overlayVisible = true;
                g_uiDirty.store(true, std::memory_order_relaxed);
            }
            g_engine.RenderFrame(cachedGameWin, passes);
        } else {
            if (overlayVisible) {
                ShowWindow(g_overlayHwnd, SW_HIDE);
                overlayVisible = false;
            }
            Sleep(16);
        }
    }

    UnregisterHotKey(g_controlHwnd, kHotkeyToggleOverlay);
    UnregisterHotKey(g_controlHwnd, kHotkeyTogglePanel);
    if (launchedProc) CloseHandle(launchedProc);
    g_engine.Shutdown();
    DestroyWindow(g_overlayHwnd);
    if (g_fontNormal) DeleteObject(g_fontNormal);
    if (g_fontBold) DeleteObject(g_fontBold);
    if (g_fontTitle) DeleteObject(g_fontTitle);
    if (g_bgBrush) DeleteObject(g_bgBrush);
    vs_log::Shutdown();
    return 0;
}
