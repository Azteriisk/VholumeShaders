#include "renderer_hook.h"
#include "hook.h"
#include "log.h"
#include "shader_registry.h"
#include "shaders/pixelation.h"

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace vs_renderer {

// Constant buffer shared by every HLSL shader pass (64 bytes, 16-byte aligned).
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

enum class Backend { None, D3D11, D3D12 };

static Backend g_backend = Backend::None;
static IDXGISwapChain* g_mainSwapChain = nullptr;
static std::atomic<DWORD> g_presentThreadId{ 0 };
static std::atomic<bool> g_appliedBeforeSlate{ false };
static std::atomic<uint64_t> g_frameCounter{ 0 };
static auto g_startTime = std::chrono::steady_clock::now();

static float GetElapsedSeconds() {
    auto now = std::chrono::steady_clock::now();
    return std::chrono::duration<float>(now - g_startTime).count();
}

static DXGI_FORMAT MakeViewFormat(DXGI_FORMAT fmt) {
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

static bool CompileShaderBlob(const std::string& src, const char* entry, const char* target, ComPtr<ID3DBlob>& outBlob) {
    static pD3DCompile s_d3dCompile = nullptr;
    if (!s_d3dCompile) {
        HMODULE mod = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!mod) mod = LoadLibraryW(L"d3dcompiler_43.dll");
        if (mod) s_d3dCompile = reinterpret_cast<pD3DCompile>(GetProcAddress(mod, "D3DCompile"));
        if (!s_d3dCompile) {
            VSLOG("ERROR: Could not load d3dcompiler_47.dll!");
            return false;
        }
    }
    ComPtr<ID3DBlob> err;
    UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    HRESULT hr = s_d3dCompile(
        src.data(), src.size(), nullptr, nullptr, nullptr,
        entry, target, flags, 0, outBlob.GetAddressOf(), err.GetAddressOf());
    if (FAILED(hr)) {
        VSLOG("D3DCompile failed (%s/%s) hr=0x%08X: %s",
            entry, target, static_cast<unsigned>(hr),
            err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown");
        return false;
    }
    return true;
}

// ============================================================================
// D3D11 Modular Post-Process Pipeline (VHOLUME default RHI)
// ============================================================================
struct D3D11State {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;

    ComPtr<ID3D11VertexShader> fullscreenVS;
    std::vector<ComPtr<ID3D11PixelShader>> pixelShaders;
    std::vector<uint32_t> compiledGen;

    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> pointSampler;
    ComPtr<ID3D11SamplerState> linearSampler;
    ComPtr<ID3D11RasterizerState> rastState;
    ComPtr<ID3D11DepthStencilState> dsState;
    ComPtr<ID3D11BlendState> blendState;

    // Resolution-dependent ping-pong resources
    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D11Texture2D> pingTex[2];
    ComPtr<ID3D11ShaderResourceView> pingSRV[2];
    ComPtr<ID3D11RenderTargetView> pingRTV[2];

    bool initialized = false;
    bool loggedDiag = false;

    void ReleaseSizeDependent() {
        for (int i = 0; i < 2; ++i) {
            pingRTV[i].Reset();
            pingSRV[i].Reset();
            pingTex[i].Reset();
        }
        width = 0;
        height = 0;
        format = DXGI_FORMAT_UNKNOWN;
    }

    void ReleaseAll() {
        ReleaseSizeDependent();
        pixelShaders.clear();
        compiledGen.clear();
        fullscreenVS.Reset();
        cb.Reset();
        pointSampler.Reset();
        linearSampler.Reset();
        rastState.Reset();
        dsState.Reset();
        blendState.Reset();
        ctx.Reset();
        device.Reset();
        initialized = false;
    }

    bool EnsureInitialized(ID3D11Device* dev) {
        if (initialized && device.Get() == dev) return true;
        ReleaseAll();
        if (!dev) return false;

        device = dev;
        dev->GetImmediateContext(ctx.GetAddressOf());
        if (!ctx) return false;

        // Compile shared fullscreen VS
        ComPtr<ID3DBlob> vsBlob;
        if (!CompileShaderBlob(vs_shaders::kFullscreenVS, "VSMain", "vs_5_0", vsBlob)) return false;
        if (FAILED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, fullscreenVS.GetAddressOf()))) {
            return false;
        }

        // Compile every registered shader pass
        auto& reg = vs_shaders::ShaderRegistry::Get();
        size_t count = reg.Count();
        pixelShaders.resize(count);
        compiledGen.assign(count, 0);
        for (size_t i = 0; i < count; ++i) {
            std::string hlsl = reg.GetResolvedHLSL(i);
            ComPtr<ID3DBlob> psBlob;
            if (CompileShaderBlob(hlsl, "PSMain", "ps_5_0", psBlob)) {
                HRESULT hr = device->CreatePixelShader(
                    psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, pixelShaders[i].GetAddressOf());
                if (SUCCEEDED(hr)) {
                    VSLOG("D3D11 compiled shader #%zu OK", i);
                } else {
                    VSLOG("D3D11 CreatePixelShader #%zu failed hr=0x%08X", i, static_cast<unsigned>(hr));
                }
            }
        }

        // Constant buffer
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(ShaderCBData);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device->CreateBuffer(&cbd, nullptr, cb.GetAddressOf()))) return false;

        // Samplers (PointClamp + LinearClamp)
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device->CreateSamplerState(&sd, pointSampler.GetAddressOf()))) return false;

        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        if (FAILED(device->CreateSamplerState(&sd, linearSampler.GetAddressOf()))) return false;

        // Pipeline states
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = FALSE;
        rd.ScissorEnable = FALSE;
        if (FAILED(device->CreateRasterizerState(&rd, rastState.GetAddressOf()))) return false;

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = FALSE;
        dsd.StencilEnable = FALSE;
        if (FAILED(device->CreateDepthStencilState(&dsd, dsState.GetAddressOf()))) return false;

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable = FALSE;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(&bd, blendState.GetAddressOf()))) return false;

        initialized = true;
        VSLOG("D3D11 modular shader pipeline initialized.");
        return true;
    }

    bool EnsurePingPong(UINT w, UINT h, DXGI_FORMAT viewFmt) {
        if (width == w && height == h && format == viewFmt && pingTex[0] && pingTex[1]) return true;
        ReleaseSizeDependent();

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = viewFmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = viewFmt;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MipLevels = 1;

        D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
        rtvd.Format = viewFmt;
        rtvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;

        for (int i = 0; i < 2; ++i) {
            if (FAILED(device->CreateTexture2D(&td, nullptr, pingTex[i].GetAddressOf()))) return false;
            if (FAILED(device->CreateShaderResourceView(pingTex[i].Get(), &srvd, pingSRV[i].GetAddressOf()))) return false;
            if (FAILED(device->CreateRenderTargetView(pingTex[i].Get(), &rtvd, pingRTV[i].GetAddressOf()))) return false;
        }
        width = w;
        height = h;
        format = viewFmt;
        VSLOG("D3D11 ping-pong targets ready: %ux%u fmt=%d", w, h, static_cast<int>(viewFmt));
        return true;
    }

    void EnsureShaderCompiled(size_t idx, uint32_t targetGen) {
        if (idx >= pixelShaders.size()) {
            pixelShaders.resize(idx + 1);
            compiledGen.resize(idx + 1, UINT32_MAX);
        }
        if (compiledGen[idx] == targetGen) return;

        std::string hlsl = vs_shaders::ShaderRegistry::Get().GetResolvedHLSL(idx);
        ComPtr<ID3DBlob> psBlob;
        if (CompileShaderBlob(hlsl, "PSMain", "ps_5_0", psBlob)) {
            ComPtr<ID3D11PixelShader> newPS;
            HRESULT hr = device->CreatePixelShader(
                psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, newPS.GetAddressOf());
            if (SUCCEEDED(hr)) {
                pixelShaders[idx] = std::move(newPS);
                VSLOG("D3D11 hot-recompiled shader #%zu (gen %u)", idx, targetGen);
            } else {
                VSLOG("D3D11 CreatePixelShader #%zu failed hr=0x%08X", idx, static_cast<unsigned>(hr));
            }
        }
        compiledGen[idx] = targetGen;
    }

    void Apply(IDXGISwapChain* sc, const char* phaseTag) {
        auto& reg = vs_shaders::ShaderRegistry::Get();
        reg.CheckHotReloads();

        std::vector<vs_shaders::ShaderPassSnapshot> passes;
        reg.GetRenderSnapshot(passes);
        if (passes.empty()) return;

        ComPtr<ID3D11Texture2D> backBuf;
        if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(backBuf.GetAddressOf())))) return;

        ComPtr<ID3D11Device> dev;
        backBuf->GetDevice(dev.GetAddressOf());
        if (!EnsureInitialized(dev.Get())) return;

        for (const auto& pass : passes) {
            EnsureShaderCompiled(pass.shaderIndex, pass.generation);
        }

        D3D11_TEXTURE2D_DESC bbDesc{};
        backBuf->GetDesc(&bbDesc);
        if (bbDesc.Width == 0 || bbDesc.Height == 0 || bbDesc.SampleDesc.Count != 1) return;

        DXGI_FORMAT viewFmt = MakeViewFormat(bbDesc.Format);
        if (!EnsurePingPong(bbDesc.Width, bbDesc.Height, viewFmt)) return;

        D3D11_RENDER_TARGET_VIEW_DESC bbRtvDesc{};
        bbRtvDesc.Format = viewFmt;
        bbRtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11RenderTargetView> bbRTV;
        if (FAILED(device->CreateRenderTargetView(backBuf.Get(), &bbRtvDesc, bbRTV.GetAddressOf()))) return;

        if (!loggedDiag) {
            loggedDiag = true;
            VSLOG("D3D11 applying %zu shader pass(es) at phase=%s (%ux%u fmt=%d -> viewFmt=%d)",
                passes.size(), phaseTag, bbDesc.Width, bbDesc.Height,
                static_cast<int>(bbDesc.Format), static_cast<int>(viewFmt));
        }

        // ---- Save full D3D11 context state ----
        ComPtr<ID3D11RenderTargetView> prevRTVs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
        ComPtr<ID3D11DepthStencilView> prevDSV;
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,
            reinterpret_cast<ID3D11RenderTargetView**>(prevRTVs), prevDSV.GetAddressOf());

        D3D11_VIEWPORT prevVPs[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        UINT numVPs = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ctx->RSGetViewports(&numVPs, prevVPs);

        D3D11_RECT prevScissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        UINT numScissors = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ctx->RSGetScissorRects(&numScissors, prevScissors);

        ComPtr<ID3D11RasterizerState> prevRS;
        ctx->RSGetState(prevRS.GetAddressOf());

        ComPtr<ID3D11DepthStencilState> prevDSS;
        UINT prevStencilRef = 0;
        ctx->OMGetDepthStencilState(prevDSS.GetAddressOf(), &prevStencilRef);

        ComPtr<ID3D11BlendState> prevBS;
        FLOAT prevBlendFactor[4] = {};
        UINT prevSampleMask = 0xFFFFFFFF;
        ctx->OMGetBlendState(prevBS.GetAddressOf(), prevBlendFactor, &prevSampleMask);

        ComPtr<ID3D11InputLayout> prevIL;
        ctx->IAGetInputLayout(prevIL.GetAddressOf());
        D3D11_PRIMITIVE_TOPOLOGY prevTopo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        ctx->IAGetPrimitiveTopology(&prevTopo);

        ComPtr<ID3D11VertexShader> prevVS;
        ComPtr<ID3D11PixelShader> prevPS;
        ComPtr<ID3D11GeometryShader> prevGS;
        ComPtr<ID3D11HullShader> prevHS;
        ComPtr<ID3D11DomainShader> prevDS;
        ctx->VSGetShader(prevVS.GetAddressOf(), nullptr, nullptr);
        ctx->PSGetShader(prevPS.GetAddressOf(), nullptr, nullptr);
        ctx->GSGetShader(prevGS.GetAddressOf(), nullptr, nullptr);
        ctx->HSGetShader(prevHS.GetAddressOf(), nullptr, nullptr);
        ctx->DSGetShader(prevDS.GetAddressOf(), nullptr, nullptr);

        ComPtr<ID3D11ShaderResourceView> prevSRV0;
        ctx->PSGetShaderResources(0, 1, prevSRV0.GetAddressOf());
        ComPtr<ID3D11SamplerState> prevSamplers[2];
        ctx->PSGetSamplers(0, 2, reinterpret_cast<ID3D11SamplerState**>(prevSamplers));
        ComPtr<ID3D11Buffer> prevCB0;
        ctx->PSGetConstantBuffers(0, 1, prevCB0.GetAddressOf());

        // ---- Unbind RTVs before copying backbuffer ----
        ID3D11RenderTargetView* nullRTVs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, nullRTVs, nullptr);

        // Copy scene backbuffer into pingTex[0]
        ctx->CopyResource(pingTex[0].Get(), backBuf.Get());

        // Set common fullscreen pass state
        D3D11_VIEWPORT vp{};
        vp.TopLeftX = 0.0f;
        vp.TopLeftY = 0.0f;
        vp.Width = static_cast<float>(bbDesc.Width);
        vp.Height = static_cast<float>(bbDesc.Height);
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(rastState.Get());
        ctx->OMSetDepthStencilState(dsState.Get(), 0);
        FLOAT zeroFactor[4] = {};
        ctx->OMSetBlendState(blendState.Get(), zeroFactor, 0xFFFFFFFF);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(fullscreenVS.Get(), nullptr, 0);
        ctx->GSSetShader(nullptr, nullptr, 0);
        ctx->HSSetShader(nullptr, nullptr, 0);
        ctx->DSSetShader(nullptr, nullptr, 0);

        ID3D11SamplerState* samplers[2] = { pointSampler.Get(), linearSampler.Get() };
        ctx->PSSetSamplers(0, 2, samplers);
        ID3D11Buffer* cbs[1] = { cb.Get() };
        ctx->PSSetConstantBuffers(0, 1, cbs);

        float elapsed = GetElapsedSeconds();
        size_t validExecuted = 0;
        for (size_t i = 0; i < passes.size(); ++i) {
            const auto& pass = passes[i];
            if (pass.shaderIndex >= pixelShaders.size() || !pixelShaders[pass.shaderIndex]) continue;

            int srcSlot = static_cast<int>(validExecuted & 1);
            int dstSlot = 1 - srcSlot;
            bool isLast = true;
            for (size_t k = i + 1; k < passes.size(); ++k) {
                if (passes[k].shaderIndex < pixelShaders.size() && pixelShaders[passes[k].shaderIndex]) {
                    isLast = false;
                    break;
                }
            }

            // Update CB
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                ShaderCBData data{};
                data.ViewportSize[0] = static_cast<float>(bbDesc.Width);
                data.ViewportSize[1] = static_cast<float>(bbDesc.Height);
                data.InvViewportSize[0] = 1.0f / static_cast<float>(bbDesc.Width);
                data.InvViewportSize[1] = 1.0f / static_cast<float>(bbDesc.Height);
                data.Time = elapsed;
                for (size_t p = 0; p < 8; ++p) data.Params[p] = pass.params[p];
                std::memcpy(mapped.pData, &data, sizeof(data));
                ctx->Unmap(cb.Get(), 0);
            }

            ID3D11ShaderResourceView* nullSRV[1] = { nullptr };
            ctx->PSSetShaderResources(0, 1, nullSRV);

            ID3D11RenderTargetView* targetRTV = isLast ? bbRTV.Get() : pingRTV[dstSlot].Get();
            ctx->OMSetRenderTargets(1, &targetRTV, nullptr);

            ID3D11ShaderResourceView* srcSRV = pingSRV[srcSlot].Get();
            ctx->PSSetShaderResources(0, 1, &srcSRV);
            ctx->PSSetShader(pixelShaders[pass.shaderIndex].Get(), nullptr, 0);

            ctx->Draw(3, 0);
            validExecuted++;
        }

        // ---- Restore full D3D11 context state ----
        ID3D11ShaderResourceView* restoreSRV[1] = { prevSRV0.Get() };
        ctx->PSSetShaderResources(0, 1, restoreSRV);
        ID3D11SamplerState* restoreSamplers[2] = { prevSamplers[0].Get(), prevSamplers[1].Get() };
        ctx->PSSetSamplers(0, 2, restoreSamplers);
        ID3D11Buffer* restoreCB[1] = { prevCB0.Get() };
        ctx->PSSetConstantBuffers(0, 1, restoreCB);

        ctx->VSSetShader(prevVS.Get(), nullptr, 0);
        ctx->PSSetShader(prevPS.Get(), nullptr, 0);
        ctx->GSSetShader(prevGS.Get(), nullptr, 0);
        ctx->HSSetShader(prevHS.Get(), nullptr, 0);
        ctx->DSSetShader(prevDS.Get(), nullptr, 0);
        ctx->IASetInputLayout(prevIL.Get());
        ctx->IASetPrimitiveTopology(prevTopo);
        ctx->RSSetState(prevRS.Get());
        ctx->RSSetViewports(numVPs, prevVPs);
        ctx->RSSetScissorRects(numScissors, prevScissors);
        ctx->OMSetDepthStencilState(prevDSS.Get(), prevStencilRef);
        ctx->OMSetBlendState(prevBS.Get(), prevBlendFactor, prevSampleMask);

        ID3D11RenderTargetView* restoreRTVs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
        for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) restoreRTVs[i] = prevRTVs[i].Get();
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, restoreRTVs, prevDSV.Get());
    }
};

static D3D11State g_d3d11;

// ============================================================================
// D3D12 Modular Post-Process Pipeline (for -dx12 launch option)
// ============================================================================
struct D3D12State {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> cmdAlloc;
    ComPtr<ID3D12GraphicsCommandList> cmdList;
    ComPtr<ID3D12Fence> fence;
    HANDLE fenceEvent = nullptr;
    UINT64 fenceValue = 0;

    ComPtr<ID3D12RootSignature> rootSig;
    ComPtr<ID3DBlob> vsBlob;
    std::vector<ComPtr<ID3DBlob>> psBlobs;
    std::vector<ComPtr<ID3D12PipelineState>> psos;
    std::vector<uint32_t> compiledGen;

    ComPtr<ID3D12DescriptorHeap> srvHeap; // 2 SRVs (pingTex[0], pingTex[1])
    ComPtr<ID3D12DescriptorHeap> rtvHeap; // 2 ping RTVs + up to 8 swapchain backbuffer RTVs
    UINT rtvDescSize = 0;
    UINT srvDescSize = 0;

    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D12Resource> pingTex[2];
    std::vector<ComPtr<ID3D12Resource>> backBuffers;

    bool initialized = false;

    void WaitGPU() {
        if (!queue || !fence || !fenceEvent) return;
        const UINT64 target = ++fenceValue;
        if (SUCCEEDED(queue->Signal(fence.Get(), target))) {
            if (fence->GetCompletedValue() < target) {
                fence->SetEventOnCompletion(target, fenceEvent);
                WaitForSingleObject(fenceEvent, 2000);
            }
        }
    }

    void ReleaseSizeDependent() {
        WaitGPU();
        backBuffers.clear();
        pingTex[0].Reset();
        pingTex[1].Reset();
        psos.clear();
        width = 0;
        height = 0;
        format = DXGI_FORMAT_UNKNOWN;
    }

    void ReleaseAll() {
        ReleaseSizeDependent();
        psBlobs.clear();
        compiledGen.clear();
        vsBlob.Reset();
        rootSig.Reset();
        srvHeap.Reset();
        rtvHeap.Reset();
        cmdList.Reset();
        cmdAlloc.Reset();
        fence.Reset();
        if (fenceEvent) {
            CloseHandle(fenceEvent);
            fenceEvent = nullptr;
        }
        queue.Reset();
        device.Reset();
        initialized = false;
    }

    bool EnsureInitialized(ID3D12CommandQueue* q) {
        if (initialized && queue.Get() == q) return true;
        ReleaseAll();
        if (!q) return false;

        queue = q;
        if (FAILED(q->GetDevice(IID_PPV_ARGS(device.GetAddressOf())))) return false;

        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(cmdAlloc.GetAddressOf())))) return false;
        if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cmdAlloc.Get(), nullptr, IID_PPV_ARGS(cmdList.GetAddressOf())))) return false;
        cmdList->Close();

        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.GetAddressOf())))) return false;
        fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        // Compile shaders
        if (!CompileShaderBlob(vs_shaders::kFullscreenVS, "VSMain", "vs_5_0", vsBlob)) return false;
        auto& reg = vs_shaders::ShaderRegistry::Get();
        psBlobs.resize(reg.Count());
        compiledGen.assign(reg.Count(), 0);
        for (size_t i = 0; i < reg.Count(); ++i) {
            CompileShaderBlob(reg.GetResolvedHLSL(i), "PSMain", "ps_5_0", psBlobs[i]);
        }

        // Root signature: param 0 = 16 root 32-bit constants (b0), param 1 = SRV table (t0), 2 static samplers (s0, s1)
        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 1;
        srvRange.BaseShaderRegister = 0;

        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0;
        params[0].Constants.Num32BitValues = sizeof(ShaderCBData) / 4;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &srvRange;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC samplers[2]{};
        samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        samplers[0].AddressU = samplers[0].AddressV = samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[0].ShaderRegister = 0;
        samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        samplers[1].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplers[1].AddressU = samplers[1].AddressV = samplers[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[1].ShaderRegister = 1;
        samplers[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = 2;
        rsd.pParameters = params;
        rsd.NumStaticSamplers = 2;
        rsd.pStaticSamplers = samplers;

        using FnSerializeRootSig = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
        HMODULE d3d12Mod = GetModuleHandleW(L"d3d12.dll");
        if (!d3d12Mod) d3d12Mod = LoadLibraryW(L"d3d12.dll");
        auto fnSerialize = d3d12Mod ? reinterpret_cast<FnSerializeRootSig>(GetProcAddress(d3d12Mod, "D3D12SerializeRootSignature")) : nullptr;
        if (!fnSerialize) return false;

        ComPtr<ID3DBlob> sigBlob, errBlob;
        if (FAILED(fnSerialize(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, sigBlob.GetAddressOf(), errBlob.GetAddressOf()))) return false;
        if (FAILED(device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(rootSig.GetAddressOf())))) return false;

        D3D12_DESCRIPTOR_HEAP_DESC srvHeapDesc{};
        srvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        srvHeapDesc.NumDescriptors = 2;
        srvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device->CreateDescriptorHeap(&srvHeapDesc, IID_PPV_ARGS(srvHeap.GetAddressOf())))) return false;

        D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
        rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvHeapDesc.NumDescriptors = 10;
        if (FAILED(device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(rtvHeap.GetAddressOf())))) return false;

        rtvDescSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        srvDescSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        initialized = true;
        VSLOG("D3D12 modular shader pipeline initialized.");
        return true;
    }

    bool EnsureTargetsAndPSOs(IDXGISwapChain3* sc3) {
        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        if (FAILED(sc3->GetDesc1(&scDesc))) return false;
        DXGI_FORMAT viewFmt = MakeViewFormat(scDesc.Format);
        if (width == scDesc.Width && height == scDesc.Height && format == viewFmt && !backBuffers.empty()) return true;

        ReleaseSizeDependent();

        // Cache backbuffers and create RTVs in slots [2..2+BufferCount)
        UINT bufCount = scDesc.BufferCount;
        if (bufCount > 8) bufCount = 8;
        backBuffers.resize(bufCount);

        D3D12_RENDER_TARGET_VIEW_DESC rtvd{};
        rtvd.Format = viewFmt;
        rtvd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

        D3D12_CPU_DESCRIPTOR_HANDLE rtvBase = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < bufCount; ++i) {
            if (FAILED(sc3->GetBuffer(i, IID_PPV_ARGS(backBuffers[i].GetAddressOf())))) return false;
            D3D12_CPU_DESCRIPTOR_HANDLE h = rtvBase;
            h.ptr += static_cast<SIZE_T>(2 + i) * rtvDescSize;
            device->CreateRenderTargetView(backBuffers[i].Get(), &rtvd, h);
        }

        // Create ping-pong textures
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = scDesc.Width;
        rd.Height = scDesc.Height;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = viewFmt;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        D3D12_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = viewFmt;
        srvd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvd.Texture2D.MipLevels = 1;

        D3D12_CPU_DESCRIPTOR_HANDLE srvBase = srvHeap->GetCPUDescriptorHandleForHeapStart();
        for (int i = 0; i < 2; ++i) {
            if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(pingTex[i].GetAddressOf())))) {
                return false;
            }
            D3D12_CPU_DESCRIPTOR_HANDLE rh = rtvBase;
            rh.ptr += static_cast<SIZE_T>(i) * rtvDescSize;
            device->CreateRenderTargetView(pingTex[i].Get(), &rtvd, rh);

            D3D12_CPU_DESCRIPTOR_HANDLE sh = srvBase;
            sh.ptr += static_cast<SIZE_T>(i) * srvDescSize;
            device->CreateShaderResourceView(pingTex[i].Get(), &srvd, sh);
        }

        // Build PSOs for this RTV format
        psos.resize(psBlobs.size());
        for (size_t i = 0; i < psBlobs.size(); ++i) {
            if (!psBlobs[i]) continue;
            D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
            psoDesc.pRootSignature = rootSig.Get();
            psoDesc.VS = { vsBlob->GetBufferPointer(), vsBlob->GetBufferSize() };
            psoDesc.PS = { psBlobs[i]->GetBufferPointer(), psBlobs[i]->GetBufferSize() };
            psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            psoDesc.SampleMask = UINT_MAX;
            psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            psoDesc.NumRenderTargets = 1;
            psoDesc.RTVFormats[0] = viewFmt;
            psoDesc.SampleDesc.Count = 1;
            device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(psos[i].GetAddressOf()));
        }

        width = scDesc.Width;
        height = scDesc.Height;
        format = viewFmt;
        VSLOG("D3D12 ping-pong targets & PSOs ready: %ux%u fmt=%d", width, height, static_cast<int>(viewFmt));
        return true;
    }

    void Apply(IDXGISwapChain* sc) {
        auto& reg = vs_shaders::ShaderRegistry::Get();
        reg.CheckHotReloads();

        std::vector<vs_shaders::ShaderPassSnapshot> passes;
        reg.GetRenderSnapshot(passes);
        if (passes.empty() || !queue) return;

        ComPtr<IDXGISwapChain3> sc3;
        if (FAILED(sc->QueryInterface(IID_PPV_ARGS(sc3.GetAddressOf())))) return;
        if (!EnsureInitialized(queue.Get())) return;
        if (!EnsureTargetsAndPSOs(sc3.Get())) return;

        UINT bbIdx = sc3->GetCurrentBackBufferIndex();
        if (bbIdx >= backBuffers.size()) return;
        ID3D12Resource* bb = backBuffers[bbIdx].Get();

        WaitGPU();

        for (const auto& pass : passes) {
            size_t idx = pass.shaderIndex;
            if (idx < compiledGen.size() && compiledGen[idx] != pass.generation) {
                std::string hlsl = reg.GetResolvedHLSL(idx);
                ComPtr<ID3DBlob> newBlob;
                if (CompileShaderBlob(hlsl, "PSMain", "ps_5_0", newBlob)) {
                    D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
                    psoDesc.pRootSignature = rootSig.Get();
                    psoDesc.VS = { vsBlob->GetBufferPointer(), vsBlob->GetBufferSize() };
                    psoDesc.PS = { newBlob->GetBufferPointer(), newBlob->GetBufferSize() };
                    psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
                    psoDesc.SampleMask = UINT_MAX;
                    psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
                    psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
                    psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
                    psoDesc.NumRenderTargets = 1;
                    psoDesc.RTVFormats[0] = format;
                    psoDesc.SampleDesc.Count = 1;
                    ComPtr<ID3D12PipelineState> newPSO;
                    if (SUCCEEDED(device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(newPSO.GetAddressOf())))) {
                        psBlobs[idx] = std::move(newBlob);
                        psos[idx] = std::move(newPSO);
                        VSLOG("D3D12 hot-recompiled shader #%zu (gen %u)", idx, pass.generation);
                    }
                }
                compiledGen[idx] = pass.generation;
            }
        }

        cmdAlloc->Reset();
        cmdList->Reset(cmdAlloc.Get(), nullptr);

        auto barrier = [](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = res;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = before;
            b.Transition.StateAfter = after;
            return b;
        };

        // Transition BB: PRESENT -> COPY_SOURCE, pingTex[0]: PIXEL_SHADER_RESOURCE -> COPY_DEST
        D3D12_RESOURCE_BARRIER bCopyIn[2] = {
            barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE),
            barrier(pingTex[0].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST)
        };
        cmdList->ResourceBarrier(2, bCopyIn);
        cmdList->CopyResource(pingTex[0].Get(), bb);

        D3D12_RESOURCE_BARRIER bCopyOut[2] = {
            barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            barrier(pingTex[0].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
        };
        cmdList->ResourceBarrier(2, bCopyOut);

        D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
        D3D12_RECT scissor{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
        cmdList->RSSetViewports(1, &vp);
        cmdList->RSSetScissorRects(1, &scissor);
        cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmdList->SetGraphicsRootSignature(rootSig.Get());
        ID3D12DescriptorHeap* heaps[1] = { srvHeap.Get() };
        cmdList->SetDescriptorHeaps(1, heaps);

        D3D12_CPU_DESCRIPTOR_HANDLE rtvBase = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE srvGpuBase = srvHeap->GetGPUDescriptorHandleForHeapStart();
        float elapsed = GetElapsedSeconds();

        size_t validExecuted = 0;
        for (size_t i = 0; i < passes.size(); ++i) {
            const auto& pass = passes[i];
            if (pass.shaderIndex >= psos.size() || !psos[pass.shaderIndex]) continue;

            int srcSlot = static_cast<int>(validExecuted & 1);
            int dstSlot = 1 - srcSlot;
            bool isLast = true;
            for (size_t k = i + 1; k < passes.size(); ++k) {
                if (passes[k].shaderIndex < psos.size() && psos[passes[k].shaderIndex]) {
                    isLast = false;
                    break;
                }
            }

            if (!isLast) {
                auto bToRT = barrier(pingTex[dstSlot].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
                cmdList->ResourceBarrier(1, &bToRT);
            }

            D3D12_CPU_DESCRIPTOR_HANDLE targetRTV = rtvBase;
            targetRTV.ptr += static_cast<SIZE_T>(isLast ? (2 + bbIdx) : dstSlot) * rtvDescSize;
            cmdList->OMSetRenderTargets(1, &targetRTV, FALSE, nullptr);

            D3D12_GPU_DESCRIPTOR_HANDLE srcSRV = srvGpuBase;
            srcSRV.ptr += static_cast<UINT64>(srcSlot) * srvDescSize;

            ShaderCBData cbData{};
            cbData.ViewportSize[0] = static_cast<float>(width);
            cbData.ViewportSize[1] = static_cast<float>(height);
            cbData.InvViewportSize[0] = 1.0f / static_cast<float>(width);
            cbData.InvViewportSize[1] = 1.0f / static_cast<float>(height);
            cbData.Time = elapsed;
            for (size_t p = 0; p < 8; ++p) cbData.Params[p] = pass.params[p];

            cmdList->SetPipelineState(psos[pass.shaderIndex].Get());
            cmdList->SetGraphicsRoot32BitConstants(0, sizeof(ShaderCBData) / 4, &cbData, 0);
            cmdList->SetGraphicsRootDescriptorTable(1, srcSRV);
            cmdList->DrawInstanced(3, 1, 0, 0);

            if (!isLast) {
                auto bToSRV = barrier(pingTex[dstSlot].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                cmdList->ResourceBarrier(1, &bToSRV);
            }
            validExecuted++;
        }

        auto bPresent = barrier(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        cmdList->ResourceBarrier(1, &bPresent);
        cmdList->Close();

        ID3D12CommandList* lists[1] = { cmdList.Get() };
        queue->ExecuteCommandLists(1, lists);
    }
};

static D3D12State g_d3d12;

// ============================================================================
// DXGI & Slate Render-Thread Hooks
// ============================================================================
using FnCreateDXGIFactory = HRESULT(WINAPI*)(REFIID, void**);
using FnCreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
using FnCreateSwapChain = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using FnCreateSwapChainForHwnd = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
using FnPresent = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using FnPresent1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using FnResizeBuffers = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using FnDrawWindowRT = void(__fastcall*)(void*, void*, void*, void*, void*);

static FnCreateDXGIFactory g_origCreateFactory = nullptr;
static FnCreateDXGIFactory1 g_origCreateFactory1 = nullptr;
static FnCreateSwapChain g_origCreateSwapChain = nullptr;
static FnCreateSwapChainForHwnd g_origCreateSwapChainForHwnd = nullptr;
static FnPresent g_origPresent = nullptr;
static FnPresent1 g_origPresent1 = nullptr;
static FnResizeBuffers g_origResizeBuffers = nullptr;
static FnDrawWindowRT g_origDrawWindowRT = nullptr;

static std::mutex g_hookMtx;

static HRESULT STDMETHODCALLTYPE Hook_Present(IDXGISwapChain* sc, UINT syncInterval, UINT flags) {
    if (sc == g_mainSwapChain) {
        g_presentThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);
        g_frameCounter.fetch_add(1, std::memory_order_relaxed);
        bool alreadyDone = g_appliedBeforeSlate.exchange(false, std::memory_order_acq_rel);
        if (!alreadyDone) {
            if (g_backend == Backend::D3D11) {
                g_d3d11.Apply(sc, "Present");
            } else if (g_backend == Backend::D3D12) {
                g_d3d12.Apply(sc);
            }
        }
    }
    return g_origPresent(sc, syncInterval, flags);
}

static HRESULT STDMETHODCALLTYPE Hook_Present1(IDXGISwapChain1* sc, UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    if (static_cast<IDXGISwapChain*>(sc) == g_mainSwapChain) {
        g_presentThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);
        g_frameCounter.fetch_add(1, std::memory_order_relaxed);
        bool alreadyDone = g_appliedBeforeSlate.exchange(false, std::memory_order_acq_rel);
        if (!alreadyDone) {
            if (g_backend == Backend::D3D11) {
                g_d3d11.Apply(sc, "Present1");
            } else if (g_backend == Backend::D3D12) {
                g_d3d12.Apply(sc);
            }
        }
    }
    return g_origPresent1(sc, syncInterval, flags, params);
}

static HRESULT STDMETHODCALLTYPE Hook_ResizeBuffers(IDXGISwapChain* sc, UINT bufCount, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
    if (sc == g_mainSwapChain) {
        VSLOG("ResizeBuffers: %ux%u fmt=%d", w, h, static_cast<int>(fmt));
        if (g_backend == Backend::D3D11) {
            g_d3d11.ReleaseSizeDependent();
        } else if (g_backend == Backend::D3D12) {
            g_d3d12.ReleaseSizeDependent();
        }
    }
    return g_origResizeBuffers(sc, bufCount, w, h, fmt, flags);
}

static void RegisterSwapChain(IUnknown* pDevice, IDXGISwapChain* sc) {
    if (!pDevice || !sc) return;
    std::lock_guard<std::mutex> lock(g_hookMtx);

    ComPtr<ID3D11Device> dev11;
    ComPtr<ID3D12CommandQueue> queue12;
    if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(dev11.GetAddressOf())))) {
        g_backend = Backend::D3D11;
        g_mainSwapChain = sc;
        VSLOG("Captured D3D11 SwapChain=%p Device=%p", sc, dev11.Get());
    } else if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(queue12.GetAddressOf())))) {
        g_backend = Backend::D3D12;
        g_mainSwapChain = sc;
        g_d3d12.queue = queue12;
        VSLOG("Captured D3D12 SwapChain=%p Queue=%p", sc, queue12.Get());
    } else {
        VSLOG("Unknown SwapChain pDevice=%p", pDevice);
        return;
    }

    void* origP = nullptr;
    if (vs_hook::PatchVTableSlot(sc, 8, reinterpret_cast<void*>(&Hook_Present), &origP) && !g_origPresent) {
        g_origPresent = reinterpret_cast<FnPresent>(origP);
    }
    void* origRB = nullptr;
    if (vs_hook::PatchVTableSlot(sc, 13, reinterpret_cast<void*>(&Hook_ResizeBuffers), &origRB) && !g_origResizeBuffers) {
        g_origResizeBuffers = reinterpret_cast<FnResizeBuffers>(origRB);
    }
    ComPtr<IDXGISwapChain1> sc1;
    if (SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(sc1.GetAddressOf())))) {
        void* origP1 = nullptr;
        if (vs_hook::PatchVTableSlot(sc1.Get(), 22, reinterpret_cast<void*>(&Hook_Present1), &origP1) && !g_origPresent1) {
            g_origPresent1 = reinterpret_cast<FnPresent1>(origP1);
        }
    }
}

static HRESULT STDMETHODCALLTYPE Hook_CreateSwapChain(
    IDXGIFactory* self, IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain) {
    HRESULT hr = g_origCreateSwapChain(self, pDevice, pDesc, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain) {
        RegisterSwapChain(pDevice, *ppSwapChain);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateSwapChainForHwnd(
    IDXGIFactory2* self, IUnknown* pDevice, HWND hWnd,
    const DXGI_SWAP_CHAIN_DESC1* pDesc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFsDesc,
    IDXGIOutput* pRestrict, IDXGISwapChain1** ppSwapChain) {
    HRESULT hr = g_origCreateSwapChainForHwnd(self, pDevice, hWnd, pDesc, pFsDesc, pRestrict, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain) {
        RegisterSwapChain(pDevice, *ppSwapChain);
    }
    return hr;
}

static void HookFactoryObject(IUnknown* factoryObj) {
    if (!factoryObj) return;
    std::lock_guard<std::mutex> lock(g_hookMtx);

    ComPtr<IDXGIFactory> f;
    if (SUCCEEDED(factoryObj->QueryInterface(IID_PPV_ARGS(f.GetAddressOf())))) {
        void* orig = nullptr;
        if (vs_hook::PatchVTableSlot(f.Get(), 10, reinterpret_cast<void*>(&Hook_CreateSwapChain), &orig) && !g_origCreateSwapChain) {
            g_origCreateSwapChain = reinterpret_cast<FnCreateSwapChain>(orig);
            VSLOG("Hooked IDXGIFactory::CreateSwapChain");
        }
    }
    ComPtr<IDXGIFactory2> f2;
    if (SUCCEEDED(factoryObj->QueryInterface(IID_PPV_ARGS(f2.GetAddressOf())))) {
        void* orig = nullptr;
        if (vs_hook::PatchVTableSlot(f2.Get(), 15, reinterpret_cast<void*>(&Hook_CreateSwapChainForHwnd), &orig) && !g_origCreateSwapChainForHwnd) {
            g_origCreateSwapChainForHwnd = reinterpret_cast<FnCreateSwapChainForHwnd>(orig);
            VSLOG("Hooked IDXGIFactory2::CreateSwapChainForHwnd");
        }
    }
}

static HRESULT WINAPI Hook_CreateDXGIFactory(REFIID riid, void** ppFactory) {
    HRESULT hr = g_origCreateFactory(riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) {
        HookFactoryObject(static_cast<IUnknown*>(*ppFactory));
    }
    return hr;
}

static HRESULT WINAPI Hook_CreateDXGIFactory1(REFIID riid, void** ppFactory) {
    HRESULT hr = g_origCreateFactory1(riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) {
        HookFactoryObject(static_cast<IUnknown*>(*ppFactory));
    }
    return hr;
}

// Called right before UE5 Slate draws HUD/menus on top of the 3D scene!
static void __fastcall Hook_DrawWindowRT(void* self, void* rhiCmdList, void* vpInfo, void* winElemList, void* cmdParams) {
    static bool loggedThread = false;
    if (g_backend == Backend::D3D11 && g_mainSwapChain && vs_shaders::ShaderRegistry::Get().ApplyBeforeHUD()) {
        DWORD presTid = g_presentThreadId.load(std::memory_order_relaxed);
        DWORD curTid = GetCurrentThreadId();
        if (!loggedThread && presTid != 0) {
            loggedThread = true;
            VSLOG("DrawWindow_RenderThread active! curTid=%lu presentTid=%lu (same=%s)",
                curTid, presTid, curTid == presTid ? "YES" : "NO");
        }
        if (presTid != 0 && curTid == presTid && !g_appliedBeforeSlate.load(std::memory_order_relaxed)) {
            g_d3d11.Apply(g_mainSwapChain, "BeforeSlateHUD");
            g_appliedBeforeSlate.store(true, std::memory_order_release);
        }
    }
    g_origDrawWindowRT(self, rhiCmdList, vpInfo, winElemList, cmdParams);
}

bool InstallEarlyDXGI() {
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return false;

    void* orig0 = nullptr;
    void* orig1 = nullptr;
    bool ok0 = vs_hook::PatchIAT(exe, "dxgi.dll", "CreateDXGIFactory", reinterpret_cast<void*>(&Hook_CreateDXGIFactory), &orig0);
    bool ok1 = vs_hook::PatchIAT(exe, "dxgi.dll", "CreateDXGIFactory1", reinterpret_cast<void*>(&Hook_CreateDXGIFactory1), &orig1);
    if (ok0) g_origCreateFactory = reinterpret_cast<FnCreateDXGIFactory>(orig0);
    if (ok1) g_origCreateFactory1 = reinterpret_cast<FnCreateDXGIFactory1>(orig1);
    VSLOG("DXGI IAT hooks: CreateDXGIFactory=%d CreateDXGIFactory1=%d", ok0 ? 1 : 0, ok1 ? 1 : 0);
    return ok0 || ok1;
}

bool InstallSlateHook() {
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return false;

    // Hook FSlateRHIRenderer::DrawWindow_RenderThread so shaders apply to 3D world BEFORE crisp HUD/Settings UI!
    uint8_t* drawWinAddr = vs_hook::ScanModulePattern(exe,
        "4C 8B DC 55 53 57 41 54 41 55 41 57 49 8D AB F8 F4 FF FF 48 81 EC D8 0B 00 00");
    if (!drawWinAddr) {
        drawWinAddr = reinterpret_cast<uint8_t*>(exe) + 0x2B8ABE0;
        VSLOG("DrawWindow_RenderThread pattern fallback to RVA 0x2B8ABE0");
    } else {
        VSLOG("Found DrawWindow_RenderThread via pattern at RVA 0x%llX",
            static_cast<unsigned long long>(drawWinAddr - reinterpret_cast<uint8_t*>(exe)));
    }

    void* tramp = nullptr;
    if (vs_hook::InstallInlineHook(drawWinAddr, reinterpret_cast<void*>(&Hook_DrawWindowRT), 19, &tramp)) {
        g_origDrawWindowRT = reinterpret_cast<FnDrawWindowRT>(tramp);
        VSLOG("Installed Before-Slate HUD hook cleanly.");
        return true;
    } else {
        VSLOG("WARN: Could not install DrawWindow_RenderThread hook (will apply in Present).");
        return false;
    }
}

void Shutdown() {
    g_d3d11.ReleaseAll();
    g_d3d12.ReleaseAll();
}

} // namespace vs_renderer
