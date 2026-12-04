// AudioProbe: shows in the log how the game opens its sound device, and AudioDevice (INI) can pin
// it to one particular output.
//
// The symptom: in-game sound silent from the very start, while cutscene videos (which play through
// a different audio path) are heard. Switching TdEngine.ini's DeviceName from "Generic Hardware" to
// "Generic Software" fixed it once, and the same symptom came back with that setting still in place.
// The game's OpenAL opens whatever Windows' default output is AT THAT MOMENT and never follows a
// change - and SteamVR / Steam Link switch the default output to the headset around game start.
//
// The probe hooks the OpenAL router's alcOpenDevice / alcCreateContext and logs: the device name the
// game asked for, every output OpenAL offers, Windows' default output at that instant, and whether
// opening and creating a context succeeded. If the hooks went in too late, the first Present still
// logs which device is open.
//
// AudioDevice = <part of a name>, e.g. "Steam Streaming" or "Oculus", replaces the game's request
// with the first OpenAL output whose name contains that text (case-insensitive), so the game always
// uses that output whatever the Windows default is. Empty (default) changes nothing.
#include <objbase.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>

char g_audioDevice[128] = "";            // INI AudioDevice

typedef void*       (__cdecl *PFN_alcOpenDevice)(const char*);
typedef void*       (__cdecl *PFN_alcCreateContext)(void*, const int*);
typedef int         (__cdecl *PFN_alcGetError)(void*);
typedef const char* (__cdecl *PFN_alcGetString)(void*, int);
typedef void*       (__cdecl *PFN_alcGetCurrentContext)();
typedef void*       (__cdecl *PFN_alcGetContextsDevice)(void*);
static PFN_alcOpenDevice        g_origAlcOpenDevice = nullptr;
static PFN_alcCreateContext     g_origAlcCreateContext = nullptr;
static PFN_alcGetError          g_alcGetError = nullptr;
static PFN_alcGetString         g_alcGetString = nullptr;
static PFN_alcGetCurrentContext g_alcGetCurrentContext = nullptr;
static PFN_alcGetContextsDevice g_alcGetContextsDevice = nullptr;
static bool g_audioProbeHooked = false, g_audioOpened = false;
static char g_audioPinned[256] = "";

static const int kAlcDeviceSpecifier     = 0x1005;
static const int kAlcAllDevicesSpecifier = 0x1013;

// Windows' default render output's friendly name, through the MMDevice API. ole32 is loaded
// dynamically so the build needs no new import library.
static void AudioDefaultOutputName(char* out, size_t cap)
{
    snprintf(out, cap, "(unknown)");
    HMODULE ole = LoadLibraryW(L"ole32.dll");
    if (!ole) return;
    typedef HRESULT (WINAPI *PFN_CoInit)(LPVOID, DWORD);
    typedef void    (WINAPI *PFN_CoUninit)();
    typedef HRESULT (WINAPI *PFN_CoCreate)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
    typedef void    (WINAPI *PFN_CoTaskMemFree)(LPVOID);
    auto coInit   = (PFN_CoInit)GetProcAddress(ole, "CoInitializeEx");
    auto coUninit = (PFN_CoUninit)GetProcAddress(ole, "CoUninitialize");
    auto coCreate = (PFN_CoCreate)GetProcAddress(ole, "CoCreateInstance");
    auto ps = LoadLibraryW(L"propsys.dll");
    typedef HRESULT (WINAPI *PFN_PropClear)(PROPVARIANT*);
    auto propClear = ps ? (PFN_PropClear)GetProcAddress(ps, "PropVariantClear") : nullptr;
    if (!coInit || !coUninit || !coCreate) return;
    const HRESULT ci = coInit(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(coCreate(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                           __uuidof(IMMDeviceEnumerator), (void**)&en)) && en) {
        IMMDevice* dev = nullptr;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) && dev) {
            IPropertyStore* store = nullptr;
            if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store)) && store) {
                PROPVARIANT v; PropVariantInit(&v);
                if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
                    WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, out, (int)cap, nullptr, nullptr);
                if (propClear) propClear(&v);
                store->Release();
            }
            dev->Release();
        } else snprintf(out, cap, "(no default output)");
        en->Release();
    }
    if (SUCCEEDED(ci)) coUninit();
}

// Logs OpenAL's list of outputs; returns the first containing `want` (case-insensitive) in `pick`.
static void AudioListOutputs(const char* want, char* pick, size_t cap)
{
    if (pick && cap) pick[0] = 0;
    if (!g_alcGetString) return;
    const char* list = g_alcGetString(nullptr, kAlcAllDevicesSpecifier);
    if (!list || !*list) list = g_alcGetString(nullptr, kAlcDeviceSpecifier);
    if (!list) { Log("[audio] OpenAL lists no outputs"); return; }
    for (const char* p = list; *p; p += strlen(p) + 1) {
        Log("[audio]   output offered: \"%s\"", p);
        if (want && *want && pick && !pick[0]) {
            char a[256], b[128];
            snprintf(a, sizeof(a), "%s", p); snprintf(b, sizeof(b), "%s", want);
            _strlwr_s(a); _strlwr_s(b);
            if (strstr(a, b)) snprintf(pick, cap, "%s", p);
        }
    }
}

static void* __cdecl Hook_alcOpenDevice(const char* name)
{
    char def[256];
    AudioDefaultOutputName(def, sizeof(def));
    Log("[audio] game opens OpenAL device \"%s\" - Windows default output right now: %s",
        name ? name : "(default)", def);
    char pick[256];
    AudioListOutputs(g_audioDevice, pick, sizeof(pick));
    const char* use = name;
    if (g_audioDevice[0]) {
        if (pick[0]) {
            snprintf(g_audioPinned, sizeof(g_audioPinned), "%s", pick);
            use = g_audioPinned;
            Log("[audio] AudioDevice \"%s\" -> pinned to \"%s\"", g_audioDevice, use);
        } else Log("[audio] AudioDevice \"%s\" matched no output - keeping the game's choice", g_audioDevice);
    }
    void* dev = g_origAlcOpenDevice(use);
    if (!dev && use != name) {
        Log("[audio] pinned output failed to open - falling back to the game's choice");
        dev = g_origAlcOpenDevice(name);
    }
    const char* got = (dev && g_alcGetString) ? g_alcGetString(dev, kAlcDeviceSpecifier) : nullptr;
    Log("[audio] alcOpenDevice -> %p (%s)%s", dev, got ? got : "-",
        dev ? "" : "  *** FAILED: in-game sound will be silent");
    g_audioOpened = dev != nullptr;
    return dev;
}

static void* __cdecl Hook_alcCreateContext(void* dev, const int* attrs)
{
    void* ctx = g_origAlcCreateContext(dev, attrs);
    const int err = g_alcGetError ? g_alcGetError(dev) : 0;
    Log("[audio] alcCreateContext -> %p, error 0x%X%s", ctx, err,
        ctx ? "" : "  *** FAILED: in-game sound will be silent");
    return ctx;
}

// From Direct3DCreate9 - outside the loader lock, and early in the game's startup.
static void AudioProbeInstall()
{
    if (g_audioProbeHooked) return;
    g_audioProbeHooked = true;
    HMODULE al = GetModuleHandleW(L"OpenAL32.dll");
    const bool already = al != nullptr;
    if (!al) al = LoadLibraryW(L"OpenAL32.dll");
    if (!al) { Log("[audio] OpenAL32.dll not found - probe off"); return; }
    g_alcGetError          = (PFN_alcGetError)GetProcAddress(al, "alcGetError");
    g_alcGetString         = (PFN_alcGetString)GetProcAddress(al, "alcGetString");
    g_alcGetCurrentContext = (PFN_alcGetCurrentContext)GetProcAddress(al, "alcGetCurrentContext");
    g_alcGetContextsDevice = (PFN_alcGetContextsDevice)GetProcAddress(al, "alcGetContextsDevice");
    void* open = (void*)GetProcAddress(al, "alcOpenDevice");
    void* create = (void*)GetProcAddress(al, "alcCreateContext");
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) { Log("[audio] MinHook init failed"); return; }
    bool ok = false;
    if (open && MH_CreateHook(open, (void*)&Hook_alcOpenDevice, (void**)&g_origAlcOpenDevice) == MH_OK &&
        MH_EnableHook(open) == MH_OK) ok = true;
    if (create && MH_CreateHook(create, (void*)&Hook_alcCreateContext, (void**)&g_origAlcCreateContext) == MH_OK)
        MH_EnableHook(create);
    Log("[audio] OpenAL probe %s (OpenAL32.dll %s)%s%s%s", ok ? "installed" : "FAILED",
        already ? "already loaded" : "loaded by the mod",
        g_audioDevice[0] ? " - AudioDevice \"" : "", g_audioDevice, g_audioDevice[0] ? "\"" : "");
}

// From the first Presents: if the game opened sound before the hooks, say what it has.
static void AudioProbeReport()
{
    static int done = 0;
    if (done || !g_audioProbeHooked) return;
    static long frames = 0;
    if (++frames < 600) return;          // well after startup, menus included
    done = 1;
    if (g_audioOpened) return;
    void* ctx = g_alcGetCurrentContext ? g_alcGetCurrentContext() : nullptr;
    void* dev = (ctx && g_alcGetContextsDevice) ? g_alcGetContextsDevice(ctx) : nullptr;
    const char* name = (dev && g_alcGetString) ? g_alcGetString(dev, kAlcDeviceSpecifier) : nullptr;
    char def[256];
    AudioDefaultOutputName(def, sizeof(def));
    Log("[audio] by frame 600 the game never opened a device through the hook; current OpenAL"
        " context %p on \"%s\" | Windows default output: %s", ctx, name ? name : "-", def);
}
