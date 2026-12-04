// Theatre-mode VR controller laser pointer for Mirror's Edge's native in-game menus.
// No external dock bars or overlays - points directly at the game's real menus with a crisp
// reticle and injects native Windows mouse move / click / drag events.
// Included in d3d9.cpp after flat_screen.inl and vr_menu.inl; runs on the Present thread.
#include "theatre_pointer.h"

static mevr::TheatrePointerController g_theatrePtr;
static volatile float g_theatreTrig[2] = { 0.0f, 0.0f };
static volatile LONG  g_theatrePointerAiming = 0; // 1 while laser points at the theatre screen
static int            g_theatreLastClientX = -1, g_theatreLastClientY = -1;
static bool           g_theatreWasActive = false;

// Independent 64x64 swapchain for the alpha-blended laser reticle (uploaded once).
static XrSwapchain g_theatreCursorSwap = XR_NULL_HANDLE;
static std::vector<ID3D11Texture2D*> g_theatreCursorImages;
static ID3D11Texture2D* g_theatreCursorUpload = nullptr;
static const int kTheatreCursorSize = 64;
static bool g_theatreCursorUploaded = false;

static bool TheatrePointerSuppressesPadTrigger()
{
    return InterlockedCompareExchange(&g_theatrePointerAiming, 0, 0) != 0;
}

static void TheatreSetTriggers(float leftTrig, float rightTrig)
{
    g_theatreTrig[0] = leftTrig;
    g_theatreTrig[1] = rightTrig;
}

// Pack premultiplied RGBA/BGRA matching g_scFormat.
static uint32_t TheatrePackPremul(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    const bool bgra = g_scFormat == DXGI_FORMAT_B8G8R8A8_UNORM || g_scFormat == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const uint32_t pr = ((uint32_t)r * a + 127u) / 255u;
    const uint32_t pg = ((uint32_t)g * a + 127u) / 255u;
    const uint32_t pb = ((uint32_t)b * a + 127u) / 255u;
    return bgra ? (((uint32_t)a << 24) | (pr << 16) | (pg << 8) | pb)
                : (((uint32_t)a << 24) | (pb << 16) | (pg << 8) | pr);
}

static bool TheatreEnsureCursorUploaded()
{
    if (!g_theatreCursorSwap || !g_theatreCursorUpload) {
        if (!g_dev11 || !g_xrSession) return false;
        if (g_theatreCursorSwap) {
            xrDestroySwapchain(g_theatreCursorSwap);
            g_theatreCursorSwap = XR_NULL_HANDLE;
            g_theatreCursorImages.clear();
        }
        XrSwapchainCreateInfo info{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.format = g_scFormat; info.sampleCount = 1;
        info.width = kTheatreCursorSize; info.height = kTheatreCursorSize;
        info.faceCount = info.arraySize = info.mipCount = 1;
        if (XR_FAILED(xrCreateSwapchain(g_xrSession, &info, &g_theatreCursorSwap))) return false;
        uint32_t count = 0;
        if (XR_FAILED(xrEnumerateSwapchainImages(g_theatreCursorSwap, 0, &count, nullptr)) || !count) return false;
        std::vector<XrSwapchainImageD3D11KHR> raw(count, { XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR });
        if (XR_FAILED(xrEnumerateSwapchainImages(g_theatreCursorSwap, count, &count,
                                                 (XrSwapchainImageBaseHeader*)raw.data())))
            return false;
        g_theatreCursorImages.clear();
        for (auto& im : raw) g_theatreCursorImages.push_back(im.texture);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kTheatreCursorSize; desc.Height = kTheatreCursorSize;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = (DXGI_FORMAT)g_scFormat; desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        if (FAILED(g_dev11->CreateTexture2D(&desc, nullptr, &g_theatreCursorUpload))) return false;
        g_theatreCursorUploaded = false;
    }
    if (g_theatreCursorUploaded) return true;
    std::vector<uint32_t> px(kTheatreCursorSize * kTheatreCursorSize, 0u);
    const float mid = (kTheatreCursorSize - 1) * 0.5f;
    for (int y = 0; y < kTheatreCursorSize; ++y) {
        for (int x = 0; x < kTheatreCursorSize; ++x) {
            const float dx = (float)x - mid, dy = (float)y - mid;
            const float r = sqrtf(dx * dx + dy * dy);
            uint8_t cr = 0, cg = 0, cb = 0, ca = 0;
            if (r <= 6.5f) {
                // Bright white center dot
                cr = 255; cg = 255; cb = 255;
                ca = (r <= 5.5f) ? 255 : (uint8_t)(255.0f * (6.5f - r));
            } else if (r <= 11.5f) {
                // Subtle dark contrast gap so the dot stays readable on white Mirror's Edge menus
                cr = 14; cg = 18; cb = 24; ca = 200;
            } else if (r <= 19.5f) {
                // Runner Vision red ring
                cr = 240; cg = 36; cb = 36;
                float edge = 1.0f;
                if (r < 12.5f) edge = r - 11.5f;
                else if (r > 18.5f) edge = 19.5f - r;
                ca = (uint8_t)(245.0f * (std::max)(0.0f, (std::min)(1.0f, edge)));
            } else if (r <= 23.0f) {
                cr = 10; cg = 14; cb = 20;
                ca = (uint8_t)(160.0f * (23.0f - r) / 3.5f);
            }
            if (ca > 0) px[y * kTheatreCursorSize + x] = TheatrePackPremul(cr, cg, cb, ca);
        }
    }
    g_ctx11->UpdateSubresource(g_theatreCursorUpload, 0, nullptr, px.data(), kTheatreCursorSize * 4, 0);
    g_theatreCursorUploaded = true;
    return true;
}

static bool TheatreCopyToSwapchain(XrSwapchain swap, const std::vector<ID3D11Texture2D*>& imgs, ID3D11Texture2D* upload)
{
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo ai{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    if (XR_FAILED(xrAcquireSwapchainImage(swap, &ai, &index))) return false;
    XrSwapchainImageWaitInfo wi{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    wi.timeout = XR_INFINITE_DURATION;
    const bool ready = XR_SUCCEEDED(xrWaitSwapchainImage(swap, &wi));
    if (ready && index < imgs.size()) g_ctx11->CopyResource(imgs[index], upload);
    XrSwapchainImageReleaseInfo ri{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
    const bool released = XR_SUCCEEDED(xrReleaseSwapchainImage(swap, &ri));
    return ready && released;
}

static void TheatreSendLeftButton(bool down, int clientX, int clientY)
{
    if (g_gameWnd && IsWindow(g_gameWnd)) {
        PostMessageW(g_gameWnd, down ? WM_LBUTTONDOWN : WM_LBUTTONUP,
                     down ? MK_LBUTTON : 0, MAKELPARAM(clientX, clientY));
    }
}

// Called once per Present frame when the flat theatre quad is active (layerKind == 0).
// Emits up to 1 alpha-blended layer (the laser reticle) into outLayers and returns the count.
static int TheatrePointerTickAndLayers(XrTime when, const XrCompositionLayerQuad& screenQuad,
                                       XrCompositionLayerQuad* outLayers, int maxLayers)
{
    const bool active = g_flatShown && FlatScreenMenuInputWanted() && !g_menuOpen &&
                        !g_cutsceneFlat && !g_standardControllerActive &&
                        g_actionsReady && screenQuad.space != XR_NULL_HANDLE;
    if (!active) {
        if (g_theatreWasActive) {
            if (g_theatrePtr.screenHeld() && g_theatreLastClientX >= 0)
                TheatreSendLeftButton(false, g_theatreLastClientX, g_theatreLastClientY);
            g_theatrePtr.reset();
            g_theatreWasActive = false;
        }
        InterlockedExchange(&g_theatrePointerAiming, 0);
        return 0;
    }
    g_theatreWasActive = true;

    // Build pure quad description in screenQuad.space (no external dock bar).
    mevr::TheatreQuad screen{};
    screen.pos    = { screenQuad.pose.position.x, screenQuad.pose.position.y, screenQuad.pose.position.z };
    screen.orient = { screenQuad.pose.orientation.x, screenQuad.pose.orientation.y,
                      screenQuad.pose.orientation.z, screenQuad.pose.orientation.w };
    screen.width  = screenQuad.size.width;
    screen.height = screenQuad.size.height;
    mevr::TheatreQuad noDock{}; noDock.width = 0.0f; noDock.height = 0.0f;

    // Locate both controllers' aim poses in screenQuad.space (LOCAL in world mode, VIEW in head mode).
    mevr::TheatreRay rays[2]{};
    const XrSpace aimSpaces[2]  = { g_sLAimPose,  g_sRAimPose  };
    const XrSpace gripSpaces[2] = { g_sLGripPose, g_sRGripPose };
    for (int h = 0; h < 2; ++h) {
        XrSpace sp = (aimSpaces[h] != XR_NULL_HANDLE) ? aimSpaces[h] : gripSpaces[h];
        if (sp == XR_NULL_HANDLE) continue;
        XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
        if (XR_FAILED(xrLocateSpace(sp, screenQuad.space, when, &loc))) continue;
        const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        if ((loc.locationFlags & need) != need) continue;
        rays[h].valid  = true;
        rays[h].origin = { loc.pose.position.x, loc.pose.position.y, loc.pose.position.z };
        rays[h].dir    = mevr::theatreForward({ loc.pose.orientation.x, loc.pose.orientation.y,
                                                loc.pose.orientation.z, loc.pose.orientation.w });
    }

    const float trig[2] = { g_theatreTrig[0], g_theatreTrig[1] };
    const auto out = g_theatrePtr.update(rays, trig, screen, noDock, 0, 0, 0);

    // Suppress gamepad trigger->A while pointing at the theatre screen so trigger clicks
    // only activate what the laser is aimed at.
    InterlockedExchange(&g_theatrePointerAiming, out.target == mevr::TheatreTarget::Screen ? 1 : 0);

    // Inject Windows mouse events into Mirror's Edge's real in-game menus.
    if (g_gameWnd && IsWindow(g_gameWnd)) {
        if (out.target == mevr::TheatreTarget::Screen) {
            RECT rc{};
            if (GetClientRect(g_gameWnd, &rc) && rc.right > 1 && rc.bottom > 1) {
                const int cx = (std::max)(0, (std::min)((int)rc.right - 1,  (int)(out.u * (float)(rc.right - 1))));
                const int cy = (std::max)(0, (std::min)((int)rc.bottom - 1, (int)(out.v * (float)(rc.bottom - 1))));
                if (cx != g_theatreLastClientX || cy != g_theatreLastClientY) {
                    POINT pt{ cx, cy };
                    if (ClientToScreen(g_gameWnd, &pt) && GetForegroundWindow() == g_gameWnd)
                        SetCursorPos(pt.x, pt.y);
                    PostMessageW(g_gameWnd, WM_MOUSEMOVE, out.triggerDown ? MK_LBUTTON : 0, MAKELPARAM(cx, cy));
                    g_theatreLastClientX = cx;
                    g_theatreLastClientY = cy;
                }
                if (out.screenPress) {
                    POINT pt{ cx, cy };
                    if (ClientToScreen(g_gameWnd, &pt) && GetForegroundWindow() == g_gameWnd)
                        SetCursorPos(pt.x, pt.y);
                    TheatreSendLeftButton(true, cx, cy);
                    if (out.hand >= 0) HapticSend(out.hand, 0.22f * g_hapticStrength, 0.020f);
                }
            }
        }
        if (out.screenRelease && g_theatreLastClientX >= 0) {
            TheatreSendLeftButton(false, g_theatreLastClientX, g_theatreLastClientY);
        }
    }

    // Crisp laser reticle floating 1.2 cm in front of the theatre screen.
    if (maxLayers > 0 && out.target == mevr::TheatreTarget::Screen && TheatreEnsureCursorUploaded()) {
        if (TheatreCopyToSwapchain(g_theatreCursorSwap, g_theatreCursorImages, g_theatreCursorUpload)) {
            const mevr::TheatreVec3 cpos = mevr::theatreFloatInFront(screen, out.hitPos, 0.012f);
            const float csize = out.triggerDown ? 0.036f : 0.048f;
            auto& layer = outLayers[0];
            layer = { XR_TYPE_COMPOSITION_LAYER_QUAD };
            layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            layer.space = screenQuad.space;
            layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            layer.pose.position = { cpos.x, cpos.y, cpos.z };
            layer.pose.orientation = screenQuad.pose.orientation;
            layer.size = { csize, csize };
            layer.subImage.swapchain = g_theatreCursorSwap;
            layer.subImage.imageRect = { { 0, 0 }, { kTheatreCursorSize, kTheatreCursorSize } };
            return 1;
        }
    }
    return 0;
}
