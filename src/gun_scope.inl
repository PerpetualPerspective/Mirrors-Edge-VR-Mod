// gun_scope.inl - D3D11 picture-in-picture magnified optic for the Barrett M95 sniper rifle.
//
// Drawn directly onto the Barrett's 3D ocular lens disc in FillEye() right before VrVignetteApply(),
// using the exact world->clip matrix UE3 rendered that eye with. Zero extra D3D9 scene passes:
// one GPU CopyResource + one pixel shader draw only when an eye is actually behind the scope.
//
// Included by d3d9.cpp right after vr_vignette.inl (so g_dev11, g_ctx11, g_scFormat, Log() are
// declared). Reads g_gunScope / g_scopeEyeVP / g_scopeEyePos published by GunPresent and
// BuildEyeMatrixUncached.
#pragma once

#include <cstdint>
#include <cmath>
#include "gun_handling.h"
#include "gun_scope_shaders.h"

// Published Barrett M95 scope geometry in world space for the D3D11 scope lens pass in FillEye().
struct GunScopeWorld {
    bool active = false;
    MEVR_Vec3 ocular{};      // rear eyepiece lens center (world UU)
    MEVR_Vec3 objective{};   // front objective lens center (world UU)
    MEVR_Vec3 muzzle{};      // muzzle socket position (world UU, bullet origin)
    MEVR_Vec3 fwd{};         // optical/barrel axis unit vector (world)
    MEVR_Vec3 right{};       // scope right unit vector (world)
    MEVR_Vec3 up{};          // scope up unit vector (world)
    float radiusUU = 2.3f;   // ocular lens radius (world UU)
    long frame = -1000;
};
static SRWLOCK       g_gunScopeLock = SRWLOCK_INIT;
static GunScopeWorld g_gunScope{};
// Which eye (0 or 1, or -1 if none) is currently looking through the Barrett M95 scope.
// Used by Hook_DrawIndexed to hide SK_M95 ONLY on the aiming eye so the scope doesn't see the
// opaque back of its own eyepiece tube.
static volatile LONG g_scopeAimEye = -1;
static float         g_scopeEyeVis[2] = { 0.0f, 0.0f };

static void GunPublishScope(const GunScopeWorld& s)
{
    AcquireSRWLockExclusive(&g_gunScopeLock);
    g_gunScope = s;
    ReleaseSRWLockExclusive(&g_gunScopeLock);
    if (!s.active) {
        g_scopeEyeVis[0] = g_scopeEyeVis[1] = 0.0f;
        InterlockedExchange(&g_scopeAimEye, -1);
    }
}
static bool GunReadScope(GunScopeWorld* out)
{
    if (!out) return false;
    AcquireSRWLockShared(&g_gunScopeLock);
    *out = g_gunScope;
    ReleaseSRWLockShared(&g_gunScopeLock);
    const bool ok = out->active && (g_frames - out->frame) <= 5;
    if (!ok) InterlockedExchange(&g_scopeAimEye, -1);
    return ok;
}

// Dedicated 768x768 HDR (D3DFMT_A16B16G16R16F) D3D9Ex -> D3D11 shared render target for the
// Barrett M95's front objective-lens camera. Rendered as a 3rd pass inside DuplicateDraw ONLY
// while an eye is looking through the scope, so the full 3D Barrett M95 stays visible in BOTH eyes!
static constexpr UINT             kScopeRtSize          = 768;
static IDirect3DDevice9*          g_scopeDev9           = nullptr;
static IDirect3DSurface9*         g_scopeRT9            = nullptr;
static IDirect3DSurface9*         g_scopeDS9            = nullptr;
static HANDLE                     g_scopeSharedH        = nullptr;
static ID3D11Texture2D*           g_scopeSharedTex      = nullptr;
static ID3D11ShaderResourceView*  g_scopeSharedSRV      = nullptr;
static bool                       g_scopeRtFailed       = false;
static long                       g_scopeRtClearedFrame = -1;
static long                       g_scopeRtDrawnFrame   = -1;
static long                       g_scopeCamGen         = -1;
static bool                       g_scopeCamValid       = false;
static float                      g_scopeCamVP[16]      = {};

static void VrScopeReleaseD3D9()
{
    if (g_scopeSharedSRV) { g_scopeSharedSRV->Release(); g_scopeSharedSRV = nullptr; }
    if (g_scopeSharedTex) { g_scopeSharedTex->Release(); g_scopeSharedTex = nullptr; }
    if (g_scopeDS9)       { g_scopeDS9->Release();       g_scopeDS9       = nullptr; }
    if (g_scopeRT9)       { g_scopeRT9->Release();       g_scopeRT9       = nullptr; }
    g_scopeSharedH        = nullptr;
    g_scopeDev9           = nullptr;
    g_scopeRtClearedFrame = -1;
    g_scopeRtDrawnFrame   = -1;
    g_scopeCamGen         = -1;
    g_scopeCamValid       = false;
}

static bool VrScopeEnsureD3D9(IDirect3DDevice9* dev)
{
    if (!dev || !g_devIsEx || !g_dev11) return false;
    if (g_scopeRtFailed) return false;
    if (g_scopeDev9 == dev && g_scopeRT9 && g_scopeDS9 && g_scopeSharedSRV) return true;
    VrScopeReleaseD3D9();

    g_scopeSharedH = nullptr;
    HRESULT hr = dev->CreateRenderTarget(kScopeRtSize, kScopeRtSize, D3DFMT_A16B16G16R16F,
                                         D3DMULTISAMPLE_NONE, 0, FALSE, &g_scopeRT9, &g_scopeSharedH);
    if (FAILED(hr) || !g_scopeRT9 || !g_scopeSharedH) {
        Log("[scope] CreateRenderTarget(768x768 A16B16G16R16F shared) FAILED hr=0x%08lX", (unsigned long)hr);
        VrScopeReleaseD3D9();
        g_scopeRtFailed = true;
        return false;
    }
    hr = dev->CreateDepthStencilSurface(kScopeRtSize, kScopeRtSize, D3DFMT_D24S8,
                                        D3DMULTISAMPLE_NONE, 0, TRUE, &g_scopeDS9, nullptr);
    if (FAILED(hr) || !g_scopeDS9) {
        Log("[scope] CreateDepthStencilSurface(768x768 D24S8) FAILED hr=0x%08lX", (unsigned long)hr);
        VrScopeReleaseD3D9();
        g_scopeRtFailed = true;
        return false;
    }
    hr = g_dev11->OpenSharedResource(g_scopeSharedH, __uuidof(ID3D11Texture2D), (void**)&g_scopeSharedTex);
    if (FAILED(hr) || !g_scopeSharedTex) {
        Log("[scope] OpenSharedResource(scope RT) FAILED hr=0x%08lX", (unsigned long)hr);
        VrScopeReleaseD3D9();
        g_scopeRtFailed = true;
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format                    = DXGI_FORMAT_R16G16B16A16_FLOAT;
    srvd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MostDetailedMip = 0;
    srvd.Texture2D.MipLevels       = 1;
    hr = g_dev11->CreateShaderResourceView(g_scopeSharedTex, &srvd, &g_scopeSharedSRV);
    if (FAILED(hr) || !g_scopeSharedSRV) {
        Log("[scope] CreateShaderResourceView(scope RT) FAILED hr=0x%08lX", (unsigned long)hr);
        VrScopeReleaseD3D9();
        g_scopeRtFailed = true;
        return false;
    }
    g_scopeDev9 = dev;
    Log("*** [scope] dedicated %ux%u HDR objective-lens render target live (rifle stays visible in both eyes)",
        kScopeRtSize, kScopeRtSize);
    return true;
}

// Eye view-projection matrices and world positions captured by BuildEyeMatrixUncached.
static SRWLOCK g_scopeEyeLock = SRWLOCK_INIT;
static float   g_scopeEyeVP[2][16] = {};
static float   g_scopeEyePos[2][3] = {};
static bool    g_scopeEyeValid[2]  = {};

// The objective camera's basis: at the front lens, aimed dead-on at the 50 m zero point along
// the exact bullet ray (sw.muzzle + sw.fwd * 50 m), level with world +Z (rifle up only when
// looking straight up/down). Both the camera and the lens pass use this, so they agree on axes.
static bool VrScopeCameraBasis(const GunScopeWorld& sw, float camPos[3], float F[3], float R[3], float U[3])
{
    const float uu = g_worldScale > 1.0f ? g_worldScale / 100.0f : 1.0f;
    const float zeroDist = 5000.0f * uu;
    camPos[0] = sw.objective.x; camPos[1] = sw.objective.y; camPos[2] = sw.objective.z;
    const float fx = (sw.muzzle.x + sw.fwd.x * zeroDist) - camPos[0];
    const float fy = (sw.muzzle.y + sw.fwd.y * zeroDist) - camPos[1];
    const float fz = (sw.muzzle.z + sw.fwd.z * zeroDist) - camPos[2];
    const float fl = sqrtf(fx * fx + fy * fy + fz * fz);
    if (!(fl > 1e-4f)) return false;
    F[0] = fx / fl; F[1] = fy / fl; F[2] = fz / fl;
    float rx = -F[1], ry = F[0], rz = 0.0f;               // (0,0,1) x F
    float rl = sqrtf(rx * rx + ry * ry + rz * rz);
    if (!(rl > 1e-3f)) {
        rx = sw.up.y * F[2] - sw.up.z * F[1];
        ry = sw.up.z * F[0] - sw.up.x * F[2];
        rz = sw.up.x * F[1] - sw.up.y * F[0];
        rl = sqrtf(rx * rx + ry * ry + rz * rz);
        if (!(rl > 1e-4f)) return false;
    }
    R[0] = rx / rl; R[1] = ry / rl; R[2] = rz / rl;
    U[0] = F[1] * R[2] - F[2] * R[1];
    U[1] = F[2] * R[0] - F[0] * R[2];
    U[2] = F[0] * R[1] - F[1] * R[0];
    return true;
}

// The camera's half-FOV tangent the lens pass must use to read the render target back.
static volatile float g_scopeCamTanHalf = 0.0f;

// Build the objective-lens world->clip matrix once per frame (keyed on g_eyeMatGen). Its field
// is the TRUE field at the chosen magnification: the lens's apparent size from the aiming eye
// divided by g_scopeMag. A fixed wide camera squeezed into a small lens shows the world smaller
// than the naked eye (field report 2026-12-01: 22 deg into a ~10 deg lens = ~0.5x).
static bool VrScopePrepareCamera(const float sceneMat[16], long gen)
{
    if (g_scopeCamGen == gen) return g_scopeCamValid;
    g_scopeCamGen = gen;
    g_scopeCamValid = false;
    const LONG aimEye = InterlockedCompareExchange(&g_scopeAimEye, -1, -1);
    if (aimEye < 0 || aimEye > 1) return false;
    GunScopeWorld sw{};
    if (!GunReadScope(&sw)) return false;
    float l3 = 0.0f, projA = 0.0f, projB = 0.0f;
    if (!mevr::ExtractProjectionDepth(sceneMat, &l3, &projA, &projB)) return false;
    float camPos[3], F[3], R[3], U[3];
    if (!VrScopeCameraBasis(sw, camPos, F, R, U)) return false;

    float eyePos[3]{};
    bool eyeOk = false;
    AcquireSRWLockShared(&g_scopeEyeLock);
    eyeOk = g_scopeEyeValid[aimEye];
    if (eyeOk) memcpy(eyePos, g_scopeEyePos[aimEye], sizeof(eyePos));
    ReleaseSRWLockShared(&g_scopeEyeLock);
    float lensTan = tanf(5.0f * mevr::gun::kDeg), offTan = 0.0f;
    if (eyeOk) {
        // Eye -> ocular, split along the optical axis and across it.
        const float tx = sw.ocular.x - eyePos[0], ty = sw.ocular.y - eyePos[1], tz = sw.ocular.z - eyePos[2];
        const float along = tx * F[0] + ty * F[1] + tz * F[2];
        if (along > 0.5f) {
            const float px = tx - F[0] * along, py = ty - F[1] * along, pz = tz - F[2] * along;
            lensTan = sw.radiusUU / along;
            offTan = sqrtf(px * px + py * py + pz * pz) / along;
        }
    }
    const float tanHalf = mevr::gun::ScopeCameraTanHalf(lensTan, offTan, g_scopeMag);
    g_scopeCamValid = mevr::BuildDirectEyeMatrixFromBasis(camPos, R, U, F, tanHalf, tanHalf,
                                                          l3, projA, projB, g_scopeCamVP);
    if (g_scopeCamValid) g_scopeCamTanHalf = tanHalf;
    return g_scopeCamValid;
}

// Hide SK_M95 ONLY in our 3rd objective-lens camera pass (eye == 2) so the rifle's own barrel/muzzle
// brake cannot clip the front lens. BOTH player eyes (0 and 1) keep the full 3D rifle visible!
static bool VrScopeShouldHideRifle(int eye, UINT startIndex, UINT primCount)
{
    if (eye != 2) return false;
    return (startIndex == 0 && primCount == 4851) || (startIndex == 14553 && primCount == 110);
}

// Matches cbuffer ScopeCB in gun_scope.hlsl.
struct VrScopeCB {
    float lensCenter[2];
    float lensRadius[2];
    float aimUV[2];
    float parallax[2];
    float zoom;
    float visibility;
    float cosRoll;
    float sinRoll;
    float texMap[4];
};
static_assert(sizeof(VrScopeCB) == 64, "VrScopeCB must be 4x 16-byte registers");

static void VrScopeCaptureEye(int eye, const float vp[16], const float eyePos[3])
{
    if (eye < 0 || eye > 1 || !vp || !eyePos) return;
    AcquireSRWLockExclusive(&g_scopeEyeLock);
    memcpy(g_scopeEyeVP[eye], vp, sizeof(float) * 16);
    memcpy(g_scopeEyePos[eye], eyePos, sizeof(float) * 3);
    g_scopeEyeValid[eye] = true;
    ReleaseSRWLockExclusive(&g_scopeEyeLock);
}

static ID3D11Device*             g_scopeDev       = nullptr;
static ID3D11VertexShader*       g_scopeVS        = nullptr;
static ID3D11PixelShader*        g_scopePS        = nullptr;
static ID3D11Buffer*             g_scopeCB        = nullptr;
static ID3D11SamplerState*       g_scopeSampler   = nullptr;
static ID3D11BlendState*         g_scopeBlend     = nullptr;
static ID3D11RasterizerState*    g_scopeRaster    = nullptr;
static ID3D11Texture2D*          g_scopeCopyTex   = nullptr;
static ID3D11ShaderResourceView* g_scopeCopySRV   = nullptr;
static uint32_t                  g_scopeCopyW     = 0;
static uint32_t                  g_scopeCopyH     = 0;
static bool                      g_scopeInitFail  = false;
static bool                      g_scopeLoggedUse = false;

static void VrScopeReleaseCopy()
{
    if (g_scopeCopySRV) { g_scopeCopySRV->Release(); g_scopeCopySRV = nullptr; }
    if (g_scopeCopyTex) { g_scopeCopyTex->Release(); g_scopeCopyTex = nullptr; }
    g_scopeCopyW = 0; g_scopeCopyH = 0;
}

static void VrScopeReleaseObjects()
{
    VrScopeReleaseCopy();
    if (g_scopeRaster)  { g_scopeRaster->Release();  g_scopeRaster  = nullptr; }
    if (g_scopeBlend)   { g_scopeBlend->Release();   g_scopeBlend   = nullptr; }
    if (g_scopeSampler) { g_scopeSampler->Release(); g_scopeSampler = nullptr; }
    if (g_scopeCB)      { g_scopeCB->Release();      g_scopeCB      = nullptr; }
    if (g_scopePS)      { g_scopePS->Release();      g_scopePS      = nullptr; }
    if (g_scopeVS)      { g_scopeVS->Release();      g_scopeVS      = nullptr; }
    g_scopeDev = nullptr;
}

static bool VrScopeInit()
{
    HRESULT hr = g_dev11->CreateVertexShader(g_gunScopeVS, sizeof(g_gunScopeVS), nullptr, &g_scopeVS);
    if (FAILED(hr)) { Log("[scope] CreateVertexShader FAILED hr=0x%08lX", (unsigned long)hr); return false; }
    hr = g_dev11->CreatePixelShader(g_gunScopePS, sizeof(g_gunScopePS), nullptr, &g_scopePS);
    if (FAILED(hr)) { Log("[scope] CreatePixelShader FAILED hr=0x%08lX", (unsigned long)hr); return false; }

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth      = sizeof(VrScopeCB);
    bd.Usage          = D3D11_USAGE_DYNAMIC;
    bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = g_dev11->CreateBuffer(&bd, nullptr, &g_scopeCB);
    if (FAILED(hr)) { Log("[scope] CreateBuffer FAILED hr=0x%08lX", (unsigned long)hr); return false; }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter         = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD         = D3D11_FLOAT32_MAX;
    hr = g_dev11->CreateSamplerState(&sd, &g_scopeSampler);
    if (FAILED(hr)) { Log("[scope] CreateSamplerState FAILED hr=0x%08lX", (unsigned long)hr); return false; }

    D3D11_BLEND_DESC bld{};
    bld.RenderTarget[0].BlendEnable           = TRUE;
    bld.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
    bld.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
    bld.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ZERO;
    bld.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ONE;
    bld.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED |
                                                D3D11_COLOR_WRITE_ENABLE_GREEN |
                                                D3D11_COLOR_WRITE_ENABLE_BLUE;
    hr = g_dev11->CreateBlendState(&bld, &g_scopeBlend);
    if (FAILED(hr)) { Log("[scope] CreateBlendState FAILED hr=0x%08lX", (unsigned long)hr); return false; }

    D3D11_RASTERIZER_DESC rs{};
    rs.FillMode        = D3D11_FILL_SOLID;
    rs.CullMode        = D3D11_CULL_NONE;
    rs.DepthClipEnable = TRUE;
    hr = g_dev11->CreateRasterizerState(&rs, &g_scopeRaster);
    if (FAILED(hr)) { Log("[scope] CreateRasterizerState FAILED hr=0x%08lX", (unsigned long)hr); return false; }

    g_scopeDev = g_dev11;
    return true;
}

static bool VrScopeEnsureCopy(ID3D11Texture2D* src, uint32_t w, uint32_t h)
{
    if (g_scopeCopyTex && g_scopeCopySRV && g_scopeCopyW == w && g_scopeCopyH == h) return true;
    VrScopeReleaseCopy();
    D3D11_TEXTURE2D_DESC td{};
    src->GetDesc(&td);
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = 0;
    td.CPUAccessFlags = 0;
    td.Usage = D3D11_USAGE_DEFAULT;
    HRESULT hr = g_dev11->CreateTexture2D(&td, nullptr, &g_scopeCopyTex);
    if (FAILED(hr) || !g_scopeCopyTex) {
        Log("[scope] CreateTexture2D copy FAILED hr=0x%08lX", (unsigned long)hr);
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format                    = (DXGI_FORMAT)g_scFormat;
    srvd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MostDetailedMip = 0;
    srvd.Texture2D.MipLevels       = 1;
    hr = g_dev11->CreateShaderResourceView(g_scopeCopyTex, &srvd, &g_scopeCopySRV);
    if (FAILED(hr) || !g_scopeCopySRV) {
        Log("[scope] CreateShaderResourceView FAILED hr=0x%08lX", (unsigned long)hr);
        VrScopeReleaseCopy();
        return false;
    }
    g_scopeCopyW = w; g_scopeCopyH = h;
    return true;
}

static bool VrScopeProject(const float m[16], const MEVR_Vec3& p, float* uOut, float* vOut)
{
    const float cx = p.x * m[0] + p.y * m[4] + p.z * m[8]  + m[12];
    const float cy = p.x * m[1] + p.y * m[5] + p.z * m[9]  + m[13];
    const float cw = p.x * m[3] + p.y * m[7] + p.z * m[11] + m[15];
    if (!(cw > 1.0f) || !std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cw)) return false;
    *uOut = 0.5f + 0.5f * (cx / cw);
    *vOut = 0.5f - 0.5f * (cy / cw);
    return true;
}

static void VrScopeApply(int eye, ID3D11Texture2D* tex, uint32_t w, uint32_t h)
{
    if (eye < 0 || eye > 1 || !g_gunTracking || !g_dev11 || !g_ctx11 || !tex || !w || !h) return;
    if (g_scopeInitFail) return;

    // Fast path: check whether a scoped gun is active before touching any GPU state.
    GunScopeWorld sw{};
    if (!GunReadScope(&sw)) return;

    float vp[16]{};
    float eyePos[3]{};
    bool valid = false;
    AcquireSRWLockShared(&g_scopeEyeLock);
    valid = g_scopeEyeValid[eye];
    if (valid) {
        memcpy(vp, g_scopeEyeVP[eye], sizeof(vp));
        memcpy(eyePos, g_scopeEyePos[eye], sizeof(eyePos));
    }
    ReleaseSRWLockShared(&g_scopeEyeLock);
    if (!valid) return;

    const float uu = g_worldScale > 1.0f ? g_worldScale / 100.0f : 1.0f;
    const mevr::gun::ScopeEyeResult sr = mevr::gun::EvaluateScopeEye(
        { eyePos[0] / uu, eyePos[1] / uu, eyePos[2] / uu },
        { sw.ocular.x / uu, sw.ocular.y / uu, sw.ocular.z / uu },
        { sw.fwd.x, sw.fwd.y, sw.fwd.z },
        { sw.right.x, sw.right.y, sw.right.z },
        { sw.up.x, sw.up.y, sw.up.z });
    g_scopeEyeVis[eye] = sr.visibility;
    // Choose the single eye with the best scope alignment (hysteresis favors the current aiming eye)
    // so the non-aiming eye keeps seeing the full 3D rifle while the aiming eye looks cleanly
    // through the PiP scope with zero self-occlusion.
    {
        const LONG cur = InterlockedCompareExchange(&g_scopeAimEye, -1, -1);
        LONG want = cur;
        const float v0 = g_scopeEyeVis[0], v1 = g_scopeEyeVis[1];
        if (v0 <= 0.10f && v1 <= 0.10f) want = -1;
        else if (cur == 0 && v0 >= 0.08f && v1 < v0 + 0.18f) want = 0;
        else if (cur == 1 && v1 >= 0.08f && v0 < v1 + 0.18f) want = 1;
        else want = (v0 >= v1) ? 0 : 1;
        if (want != cur) InterlockedExchange(&g_scopeAimEye, want);
    }
    if (!(sr.visibility > 0.01f) || InterlockedCompareExchange(&g_scopeAimEye, -1, -1) != eye) return;

    float cu = 0, cv = 0, ru = 0, rv = 0, uu2 = 0, uv2 = 0, au = 0, av = 0;
    const MEVR_Vec3 pRight = { sw.ocular.x + sw.right.x * sw.radiusUU,
                               sw.ocular.y + sw.right.y * sw.radiusUU,
                               sw.ocular.z + sw.right.z * sw.radiusUU };
    const MEVR_Vec3 pUp    = { sw.ocular.x + sw.up.x * sw.radiusUU,
                               sw.ocular.y + sw.up.y * sw.radiusUU,
                               sw.ocular.z + sw.up.z * sw.radiusUU };
    // The optical axis as the EYE sees it: the camera's forward direction, projected from the eye
    // at a distance that reads as infinity. Two small tangent steps along the camera's level
    // right/up give the screen axes of the world's horizon at that point (eR / eU), which is what
    // keeps the picture level when the head rolls or the rifle cants.
    float camPos[3], F[3], R[3], U[3];
    if (!VrScopeCameraBasis(sw, camPos, F, R, U)) return;
    const float kStep = 0.02f, farD = 20000.0f * uu;
    auto alongEye = [&](float a, float b) -> MEVR_Vec3 {
        return { eyePos[0] + (F[0] + R[0] * a + U[0] * b) * farD,
                 eyePos[1] + (F[1] + R[1] * a + U[1] * b) * farD,
                 eyePos[2] + (F[2] + R[2] * a + U[2] * b) * farD };
    };
    float sru = 0, srv = 0, suu = 0, suv = 0;
    if (!VrScopeProject(vp, sw.ocular, &cu, &cv) ||
        !VrScopeProject(vp, pRight, &ru, &rv) ||
        !VrScopeProject(vp, pUp, &uu2, &uv2) ||
        !VrScopeProject(vp, alongEye(0.0f, 0.0f), &au, &av) ||
        !VrScopeProject(vp, alongEye(kStep, 0.0f), &sru, &srv) ||
        !VrScopeProject(vp, alongEye(0.0f, kStep), &suu, &suv)) return;
    float texMap[4]{};
    const float camTan = g_scopeCamTanHalf;
    const bool haveMap = camTan > 0.0f &&
        mevr::gun::ScopeTexMap((sru - au) / kStep, (srv - av) / kStep, (suu - au) / kStep, (suv - av) / kStep,
                               g_scopeMag, camTan, texMap);

    const float drx = ru - cu, dry = rv - cv;
    const float dux = uu2 - cu, duy = uv2 - cv;
    const float rx = sqrtf(drx * drx + dry * dry);
    const float ry = sqrtf(dux * dux + duy * duy);
    if (!(rx > 0.004f && rx < 0.65f && ry > 0.004f && ry < 0.65f)) return;
    if (cu < -rx || cu > 1.0f + rx || cv < -ry || cv > 1.0f + ry) return;

    const float cosRoll = rx > 1e-5f ? drx / rx : 1.0f;
    const float sinRoll = rx > 1e-5f ? dry / rx : 0.0f;

    if (g_scopeDev && g_scopeDev != g_dev11) { VrScopeReleaseObjects(); g_scopeInitFail = false; }
    if (!g_scopeVS) {
        if (!VrScopeInit()) { g_scopeInitFail = true; VrScopeReleaseObjects(); return; }
    }
    const bool useObjectiveRT = haveMap && g_scopeSharedSRV != nullptr && (g_frames - g_scopeRtDrawnFrame) <= 2;
    if (!useObjectiveRT) {
        if (!VrScopeEnsureCopy(tex, w, h)) return;
        g_ctx11->CopyResource(g_scopeCopyTex, tex);
    }

    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format        = (DXGI_FORMAT)g_scFormat;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ID3D11RenderTargetView* rtv = nullptr;
    if (FAILED(g_dev11->CreateRenderTargetView(tex, &rd, &rtv)) || !rtv) return;

    D3D11_MAPPED_SUBRESOURCE ms{};
    if (SUCCEEDED(g_ctx11->Map(g_scopeCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)) && ms.pData) {
        VrScopeCB* cb = (VrScopeCB*)ms.pData;
        cb->lensCenter[0] = cu;
        cb->lensCenter[1] = cv;
        cb->lensRadius[0] = rx;
        cb->lensRadius[1] = ry;
        cb->aimUV[0]      = au;
        cb->aimUV[1]      = av;
        cb->parallax[0]   = sr.parallaxX;
        cb->parallax[1]   = -sr.parallaxY;   // screen V is downward
        cb->zoom          = useObjectiveRT ? -1.0f : g_scopeMag;   // fallback: magnify the eye image
        cb->visibility    = sr.visibility;
        cb->cosRoll       = cosRoll;
        cb->sinRoll       = sinRoll;
        memcpy(cb->texMap, texMap, sizeof(texMap));
        g_ctx11->Unmap(g_scopeCB, 0);
    }

    D3D11_VIEWPORT vp11{ 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
    const float blendFactor[4] = { 0, 0, 0, 0 };
    ID3D11ShaderResourceView* nullSRV = nullptr;
    ID3D11RenderTargetView*   nullRTV = nullptr;
    ID3D11ShaderResourceView* scopeSRV = useObjectiveRT ? g_scopeSharedSRV : g_scopeCopySRV;

    g_ctx11->OMSetRenderTargets(1, &rtv, nullptr);
    g_ctx11->OMSetBlendState(g_scopeBlend, blendFactor, 0xFFFFFFFFu);
    g_ctx11->RSSetState(g_scopeRaster);
    g_ctx11->RSSetViewports(1, &vp11);
    g_ctx11->IASetInputLayout(nullptr);
    g_ctx11->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx11->VSSetShader(g_scopeVS, nullptr, 0);
    g_ctx11->PSSetShader(g_scopePS, nullptr, 0);
    g_ctx11->PSSetConstantBuffers(0, 1, &g_scopeCB);
    g_ctx11->PSSetShaderResources(0, 1, &scopeSRV);
    g_ctx11->PSSetSamplers(0, 1, &g_scopeSampler);
    g_ctx11->Draw(3, 0);
    g_ctx11->PSSetShaderResources(0, 1, &nullSRV);
    g_ctx11->OMSetRenderTargets(1, &nullRTV, nullptr);
    rtv->Release();

    static bool  s_loggedObjective = false;
    static float s_loggedMag = 0.0f;
    if (!g_scopeLoggedUse || (useObjectiveRT && !s_loggedObjective) || s_loggedMag != g_scopeMag) {
        g_scopeLoggedUse = true;
        if (useObjectiveRT) s_loggedObjective = true;
        s_loggedMag = g_scopeMag;
        Log("*** [scope] Barrett M95 %s PiP scope at %.0fx (eye=%d, relief=%.1f cm, lens radius=%.3fx%.3f,"
            " camera half-FOV %.2f deg, axis at %.3f,%.3f vs lens %.3f,%.3f)",
            useObjectiveRT ? "objective-camera" : "fallback eye-image", (double)g_scopeMag, eye, sr.reliefCm,
            rx, ry, atanf(camTan) / mevr::gun::kDeg, au, av, cu, cv);
    }
}

static void VrScopeShutdown()
{
    VrScopeReleaseD3D9();
    VrScopeReleaseObjects();
    g_scopeInitFail = false;
    g_scopeRtFailed = false;
}
