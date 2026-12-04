// vr_vignette.inl - GPU radial comfort vignette drawn straight onto an OpenXR D3D11 swapchain
// texture (STRIDE T25 / F.E.A.R. VR principle 2: narrow the periphery during speed / falls).
//
// Included by d3d9.cpp at FILE SCOPE, AFTER g_dev11 / g_ctx11 / g_scFormat and Log() are
// declared and BEFORE FillEye(). It needs <d3d11.h> and <cstdint> (it includes the latter).
//
// Public entry points (every static function here is referenced, so /w34505 stays quiet):
//   static void VrVignetteApply(ID3D11Texture2D* tex, uint32_t w, uint32_t h, float strength);
//   static void VrVignetteShutdown();
// VrVignetteInit / VrVignetteReleaseObjects are internal (called by Apply / Shutdown).
//
// No runtime shader compiler: the VS/PS bytecode is precompiled in vignette_shaders.h.
// The draw is self-contained: g_ctx11 is only used for OpenXR swapchain copies/clears in this
// mod, so every stage this touches is set explicitly and the RTV is unbound afterwards.
#pragma once

#include <cstdint>
#include "vignette_shaders.h"

struct VrVignetteCB {
    float strength;
    float aspect;
    float pad[2];
};
static_assert(sizeof(VrVignetteCB) == 16, "VrVignetteCB must be one 16-byte register");

static ID3D11Device*        g_vigDev      = nullptr;   // device the objects below belong to
static ID3D11VertexShader*  g_vigVS       = nullptr;
static ID3D11PixelShader*   g_vigPS       = nullptr;
static ID3D11Buffer*        g_vigCB       = nullptr;
static ID3D11BlendState*    g_vigBlend    = nullptr;
static ID3D11RasterizerState* g_vigRaster = nullptr;
static bool                 g_vigInitFailed = false;   // init failed once: stay off, log once
static bool                 g_vigRtvFailLogged = false;

static void VrVignetteReleaseObjects()
{
    if (g_vigRaster) { g_vigRaster->Release(); g_vigRaster = nullptr; }
    if (g_vigBlend)  { g_vigBlend->Release();  g_vigBlend  = nullptr; }
    if (g_vigCB)     { g_vigCB->Release();     g_vigCB     = nullptr; }
    if (g_vigPS)     { g_vigPS->Release();     g_vigPS     = nullptr; }
    if (g_vigVS)     { g_vigVS->Release();     g_vigVS     = nullptr; }
    g_vigDev = nullptr;
}

static bool VrVignetteInit()
{
    HRESULT hr = g_dev11->CreateVertexShader(g_vignetteVS, sizeof(g_vignetteVS), nullptr, &g_vigVS);
    if (FAILED(hr)) { Log("[vignette] CreateVertexShader FAILED hr=0x%08lX", (unsigned long)hr); return false; }
    hr = g_dev11->CreatePixelShader(g_vignettePS, sizeof(g_vignettePS), nullptr, &g_vigPS);
    if (FAILED(hr)) { Log("[vignette] CreatePixelShader FAILED hr=0x%08lX", (unsigned long)hr); return false; }

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth      = sizeof(VrVignetteCB);
    bd.Usage          = D3D11_USAGE_DYNAMIC;
    bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = g_dev11->CreateBuffer(&bd, nullptr, &g_vigCB);
    if (FAILED(hr)) { Log("[vignette] CreateBuffer FAILED hr=0x%08lX", (unsigned long)hr); return false; }

    D3D11_BLEND_DESC bld{};
    bld.RenderTarget[0].BlendEnable           = TRUE;
    bld.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
    bld.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
    bld.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ZERO;
    bld.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ONE;     // keep destination alpha
    bld.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED |
                                                D3D11_COLOR_WRITE_ENABLE_GREEN |
                                                D3D11_COLOR_WRITE_ENABLE_BLUE;
    hr = g_dev11->CreateBlendState(&bld, &g_vigBlend);
    if (FAILED(hr)) { Log("[vignette] CreateBlendState FAILED hr=0x%08lX", (unsigned long)hr); return false; }

    D3D11_RASTERIZER_DESC rs{};
    rs.FillMode        = D3D11_FILL_SOLID;
    rs.CullMode        = D3D11_CULL_NONE;
    rs.DepthClipEnable = TRUE;
    hr = g_dev11->CreateRasterizerState(&rs, &g_vigRaster);
    if (FAILED(hr)) { Log("[vignette] CreateRasterizerState FAILED hr=0x%08lX", (unsigned long)hr); return false; }

    g_vigDev = g_dev11;
    return true;
}

// Darken the periphery of `tex` (an OpenXR swapchain image of size w x h) in place.
// Call right after the eye copy, before xrReleaseSwapchainImage. Cheap no-op at strength ~0.
static void VrVignetteApply(ID3D11Texture2D* tex, uint32_t w, uint32_t h, float strength)
{
    if (!(strength > 0.005f) || !g_dev11 || !g_ctx11 || !tex || !w || !h) return;
    if (g_vigDev && g_vigDev != g_dev11) { VrVignetteReleaseObjects(); g_vigInitFailed = false; }
    if (g_vigInitFailed) return;
    if (!g_vigVS) {
        if (!VrVignetteInit()) {
            g_vigInitFailed = true;               // logged by VrVignetteInit; never retry/spam
            VrVignetteReleaseObjects();
            return;
        }
    }

    // OpenXR swapchain textures are usually TYPELESS: the view format must be explicit.
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format        = (DXGI_FORMAT)g_scFormat;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ID3D11RenderTargetView* rtv = nullptr;
    HRESULT hr = g_dev11->CreateRenderTargetView(tex, &rd, &rtv);
    if (FAILED(hr) || !rtv) {
        if (!g_vigRtvFailLogged) {
            g_vigRtvFailLogged = true;
            Log("[vignette] CreateRenderTargetView FAILED hr=0x%08lX (view format %lld) - vignette off",
                (unsigned long)hr, (long long)g_scFormat);
        }
        return;
    }

    D3D11_MAPPED_SUBRESOURCE ms{};
    if (SUCCEEDED(g_ctx11->Map(g_vigCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        const bool mapped = (ms.pData != nullptr);
        if (mapped) {
            VrVignetteCB* cb = (VrVignetteCB*)ms.pData;
            cb->strength = strength > 1.0f ? 1.0f : strength;
            cb->aspect   = (float)w / (float)h;
            cb->pad[0] = cb->pad[1] = 0.0f;
        }
        g_ctx11->Unmap(g_vigCB, 0);

        if (mapped) {
            D3D11_VIEWPORT vp{};
            vp.Width    = (float)w;
            vp.Height   = (float)h;
            vp.MaxDepth = 1.0f;
            const FLOAT blendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

            g_ctx11->OMSetRenderTargets(1, &rtv, nullptr);
            g_ctx11->OMSetBlendState(g_vigBlend, blendFactor, 0xFFFFFFFFu);
            g_ctx11->OMSetDepthStencilState(nullptr, 0);
            g_ctx11->RSSetState(g_vigRaster);
            g_ctx11->RSSetViewports(1, &vp);
            g_ctx11->RSSetScissorRects(0, nullptr);
            g_ctx11->IASetInputLayout(nullptr);
            g_ctx11->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            g_ctx11->VSSetShader(g_vigVS, nullptr, 0);
            g_ctx11->GSSetShader(nullptr, nullptr, 0);
            g_ctx11->PSSetShader(g_vigPS, nullptr, 0);
            g_ctx11->PSSetConstantBuffers(0, 1, &g_vigCB);
            g_ctx11->Draw(3, 0);

            // Unbind so the swapchain image is not left bound as an RTV when released to OpenXR.
            ID3D11RenderTargetView* nullRtv = nullptr;
            g_ctx11->OMSetRenderTargets(1, &nullRtv, nullptr);
        }
    }
    rtv->Release();
}

static void VrVignetteShutdown()
{
    VrVignetteReleaseObjects();
    g_vigInitFailed    = false;
    g_vigRtvFailLogged = false;
}
