// OpenXR runtime selection hardening. Runs once, before the first OpenXR loader call, on the
// game's render thread (never under DllMain's loader lock). It changes only THIS process's
// environment (SetEnvironmentVariableW); the machine-wide ActiveRuntime is never written.
//
// Why: SteamVR ships its own 32-bit OpenXR runtime (steamxr_win32.json -> bin\vrclient.dll,
// SteamVR 2.17.2 and later), and "Set SteamVR as OpenXR Runtime" registers it under the 32-bit
// (WOW6432Node) Khronos key. Two things still put a 32-bit game on the wrong runtime:
//  * A game started from SteamVR, or from a tool, can inherit XR_RUNTIME_JSON pointing at
//    steamxr_win64.json, a 64-bit DLL this x86 process cannot load. That is replaced with the
//    32-bit sibling manifest when one exists, otherwise cleared so the 32-bit registration
//    is used.
//  * Implicit API layers registered for 32-bit whose DLL is missing or not x86 (or ReShade's
//    and OBS's OpenXR layers) can fail xrCreateInstance or keep the game flat. Each one that
//    publishes a disable_environment variable is turned off for this process only.
// A 32-bit test runtime selected through XR_RUNTIME_JSON (the fakexr harness) is left alone.
// Depends on the helpers in xr_diagnostics.inl.
#include <tlhelp32.h>

enum class XrPeKind { Missing, Unreadable, X86, X64, Other };

static const char* XrPeKindName(XrPeKind kind)
{
    switch (kind) {
        case XrPeKind::Missing:    return "missing";
        case XrPeKind::Unreadable: return "unreadable/not a PE file";
        case XrPeKind::X86:        return "x86";
        case XrPeKind::X64:        return "x64";
        default:                   return "not x86";
    }
}

static XrPeKind XrPeMachine(const std::wstring& path)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? XrPeKind::Missing : XrPeKind::Unreadable;
    }
    IMAGE_DOS_HEADER dos{}; DWORD got = 0, signature = 0; IMAGE_FILE_HEADER pe{};
    LARGE_INTEGER size{}, offset{};
    bool valid = GetFileSizeEx(file, &size) && ReadFile(file, &dos, sizeof(dos), &got, nullptr) &&
        got == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew >= (LONG)sizeof(dos);
    offset.QuadPart = dos.e_lfanew;
    valid = valid && offset.QuadPart + sizeof(signature) + sizeof(pe) <= size.QuadPart &&
        SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) &&
        ReadFile(file, &signature, sizeof(signature), &got, nullptr) && got == sizeof(signature) &&
        signature == IMAGE_NT_SIGNATURE && ReadFile(file, &pe, sizeof(pe), &got, nullptr) && got == sizeof(pe);
    CloseHandle(file);
    if (!valid) return XrPeKind::Unreadable;
    if (pe.Machine == IMAGE_FILE_MACHINE_I386) return XrPeKind::X86;
    if (pe.Machine == IMAGE_FILE_MACHINE_AMD64) return XrPeKind::X64;
    return XrPeKind::Other;
}

// The result of looking at one manifest: whether it parsed, and what its DLL is.
struct XrManifestCheck {
    bool exists = false, parsed = false, searchPath = false;
    XrManifestFields fields;
    std::wstring library;               // resolved absolute path, empty if unresolved
    XrPeKind pe = XrPeKind::Missing;
    // Definitely unusable by an x86 process: no manifest, no DLL, or a DLL of another bitness.
    // A malformed manifest or a DLL named only by search path is NOT judged; the loader decides.
    bool unusable() const {
        if (!exists) return true;
        if (!parsed || searchPath) return false;
        return pe != XrPeKind::X86;
    }
    bool usable() const { return exists && parsed && !searchPath && pe == XrPeKind::X86; }
};

static XrManifestCheck XrCheckManifest(const std::wstring& path, const char* section)
{
    XrManifestCheck check;
    if (path.empty()) return check;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        // A manifest that exists but cannot be opened is not judged unusable.
        check.exists = !(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
        return check;
    }
    check.exists = true;
    LARGE_INTEGER size{}; DWORD got = 0;
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 1 || size.QuadPart > 65536) { CloseHandle(file); return check; }
    std::string text((size_t)size.QuadPart, '\0');
    const bool read = ReadFile(file, &text[0], (DWORD)text.size(), &got, nullptr) && got == text.size();
    CloseHandle(file);
    if (!read || !XrManifestReader(text, section, check.fields).Read()) return check;
    std::wstring library = XrWide(check.fields.library);
    if (library.empty()) return check;
    check.parsed = true;
    if (library.find_first_of(L"\\/") == std::wstring::npos) { check.searchPath = true; return check; }
    if (!(library.size() > 1 && library[1] == ':') && library[0] != '\\' && library[0] != '/') {
        const size_t slash = path.find_last_of(L"\\/");
        library = (slash == std::wstring::npos ? L"" : path.substr(0, slash + 1)) + library;
    }
    check.library = library;
    check.pe = XrPeMachine(library);
    return check;
}

static std::wstring XrLower(std::wstring s)
{
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

// The 32-bit sibling of a runtime manifest: "...win64..." -> "...win32..." in the same folder,
// then SteamVR's steamxr_win32.json in the same folder. Empty if neither is a usable x86 runtime.
static std::wstring XrSibling32(const std::wstring& manifest)
{
    const size_t slash = manifest.find_last_of(L"\\/");
    const std::wstring dir = slash == std::wstring::npos ? L"" : manifest.substr(0, slash + 1);
    const std::wstring name = slash == std::wstring::npos ? manifest : manifest.substr(slash + 1);
    std::vector<std::wstring> candidates;
    const size_t at = XrLower(name).find(L"win64");
    if (at != std::wstring::npos) candidates.push_back(dir + name.substr(0, at) + L"win32" + name.substr(at + 5));
    candidates.push_back(dir + L"steamxr_win32.json");
    for (const auto& candidate : candidates) {
        if (XrLower(candidate) == XrLower(manifest)) continue;
        if (XrCheckManifest(candidate, "runtime").usable()) return candidate;
    }
    return {};
}

// What to do with an inherited XR_RUNTIME_JSON. Pure apart from file reads, so it is testable.
struct XrOverrideDecision {
    enum Action { None, Keep, Replace, Clear } action = None;
    std::wstring value;                 // the new value for Replace
    std::string reason;
};

static XrOverrideDecision XrDecideOverride(const std::wstring& env)
{
    XrOverrideDecision d;
    if (env.empty()) { d.reason = "XR_RUNTIME_JSON not set; the registered 32-bit runtime is used"; return d; }
    const XrManifestCheck check = XrCheckManifest(env, "runtime");
    if (!check.unusable()) {
        d.action = XrOverrideDecision::Keep;
        d.reason = check.usable() ? "XR_RUNTIME_JSON names an x86 runtime; kept"
                                  : "XR_RUNTIME_JSON could not be judged (malformed manifest or search-path DLL); kept, the loader decides";
        return d;
    }
    std::string why = !check.exists ? "the manifest does not exist" :
        std::string("its runtime DLL is ") + XrPeKindName(check.pe);
    d.value = XrSibling32(env);
    if (!d.value.empty()) {
        d.action = XrOverrideDecision::Replace;
        d.reason = "XR_RUNTIME_JSON is unusable by this 32-bit game (" + why + "); replaced with the 32-bit sibling manifest";
    } else {
        d.action = XrOverrideDecision::Clear;
        d.reason = "XR_RUNTIME_JSON is unusable by this 32-bit game (" + why + ") and has no 32-bit sibling; cleared so the registered 32-bit runtime is used";
    }
    return d;
}

// Known-problem implicit layers, matched on the layer name. Both ship 32-bit OpenXR layers that
// have kept games flat or failed instance creation; neither is needed for play.
static bool XrKnownBadLayer(const std::string& name)
{
    std::string lower = name;
    for (auto& c : lower) c = (char)tolower((unsigned char)c);
    return lower.find("reshade") != std::string::npos || lower.find("obsmirror") != std::string::npos ||
           lower.find("obs_mirror") != std::string::npos;
}

// Whether an enabled implicit layer should be turned off for this process, and why.
static const char* XrLayerDisableReason(const XrManifestCheck& layer)
{
    if (!layer.parsed || layer.fields.disable.empty()) return nullptr;    // cannot be disabled by env
    if (XrKnownBadLayer(layer.fields.name)) return "known to break 32-bit OpenXR games";
    if (!layer.searchPath && layer.pe != XrPeKind::X86) return "its DLL cannot load into this x86 process";
    return nullptr;
}

static int XrDisableBadLayers(HKEY hive, const char* hiveName)
{
    HKEY opened = nullptr; int disabled = 0;
    if (RegOpenKeyExW(hive, L"SOFTWARE\\Khronos\\OpenXR\\1\\ApiLayers\\Implicit", 0,
                      KEY_QUERY_VALUE | KEY_WOW64_32KEY, &opened) != ERROR_SUCCESS) return 0;
    for (DWORD i = 0; i < 128; ++i) {
        std::vector<wchar_t> path(32768); DWORD chars = (DWORD)path.size(), type = 0, value = 0, bytes = sizeof(value);
        const LSTATUS status = RegEnumValueW(opened, i, path.data(), &chars, nullptr, &type, (BYTE*)&value, &bytes);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS || chars >= path.size() || type != REG_DWORD || value != 0) continue;   // registry-disabled already
        const std::wstring manifest(path.data(), chars);
        const XrManifestCheck layer = XrCheckManifest(manifest, "api_layer");
        if (!layer.parsed) continue;
        const char* reason = XrLayerDisableReason(layer);
        if (!reason) continue;
        const std::wstring variable = XrWide(layer.fields.disable);
        if (variable.empty() || variable.find(L'=') != std::wstring::npos) continue;
        if (SetEnvironmentVariableW(variable.c_str(), L"1")) {
            ++disabled;
            Log("[xr-runtime] %s implicit layer '%s' disabled for this process (%s; DLL %s)", hiveName,
                layer.fields.name.c_str(), reason, XrPeKindName(layer.pe));
        }
    }
    RegCloseKey(opened);
    return disabled;
}

static std::wstring XrRegistered32Runtime()
{
    HKEY key = nullptr; std::wstring result;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", 0, KEY_QUERY_VALUE | KEY_WOW64_32KEY, &key) != ERROR_SUCCESS)
        return result;
    std::vector<wchar_t> value(32768); DWORD size = (DWORD)(value.size() * sizeof(wchar_t)), type = 0;
    if (RegQueryValueExW(key, L"ActiveRuntime", nullptr, &type, (BYTE*)value.data(), &size) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && size >= sizeof(wchar_t) && size % sizeof(wchar_t) == 0) {
        value[(std::min)(value.size() - 1, (size_t)(size / sizeof(wchar_t)))] = L'\0';
        result = value.data();
    }
    RegCloseKey(key);
    return result;
}

// SteamVR's Win32 manifest, found through the running vrserver.exe (...\SteamVR\bin\win64\).
// Empty if SteamVR is not running or ships no usable 32-bit runtime.
static std::wstring XrRunningSteamVr32()
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return {};
    PROCESSENTRY32W entry{ sizeof(entry) }; std::wstring found;
    for (BOOL ok = Process32FirstW(snap, &entry); ok && found.empty(); ok = Process32NextW(snap, &entry)) {
        if (_wcsicmp(entry.szExeFile, L"vrserver.exe") != 0) continue;
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        if (!process) continue;
        wchar_t image[MAX_PATH * 4]{}; DWORD chars = (DWORD)_countof(image);
        if (QueryFullProcessImageNameW(process, 0, image, &chars) && chars < _countof(image)) {
            std::wstring root(image, chars);
            for (int up = 0; up < 3; ++up) {                  // vrserver.exe, win64, bin
                const size_t slash = root.find_last_of(L"\\/");
                if (slash == std::wstring::npos) { root.clear(); break; }
                root.resize(slash);
            }
            if (!root.empty()) {
                const std::wstring manifest = root + L"\\steamxr_win32.json";
                if (XrCheckManifest(manifest, "runtime").usable()) found = manifest;
            }
        }
        CloseHandle(process);
    }
    CloseHandle(snap);
    return found;
}

static bool XrProcessElevated()
{
    HANDLE token = nullptr; TOKEN_ELEVATION elevation{}; DWORD got = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    const bool ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &got) != 0;
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

static bool g_xrNoRuntime = false;      // no usable 32-bit runtime found; drives the flat-screen help

static void XrLogNoRuntimeHelp()
{
    Log("*** [xr-runtime] NO USABLE 32-BIT OPENXR RUNTIME. The game will run flat.");
    Log("*** [xr-runtime] SteamVR (incl. Quest over Steam Link): update SteamVR to 2.17.2 or newer, then");
    Log("*** [xr-runtime]   SteamVR Settings > OpenXR > 'Set SteamVR as OpenXR Runtime', restart SteamVR,");
    Log("*** [xr-runtime]   start SteamVR first, then launch the game. Or use Virtual Desktop (VDXR).");
}

// Process-only. Returns nothing; every decision is logged with the reason.
static void XrSelectRuntime()
{
    try {
        const bool elevated = XrProcessElevated();
        const XrOverrideDecision d = XrDecideOverride(XrEnvironment(L"XR_RUNTIME_JSON"));
        Log("[xr-runtime] %s", d.reason.c_str());
        if (d.action == XrOverrideDecision::Replace) {
            XrLogText("XR_RUNTIME_JSON was", XrUtf8(XrEnvironment(L"XR_RUNTIME_JSON")));
            SetEnvironmentVariableW(L"XR_RUNTIME_JSON", d.value.c_str());
        } else if (d.action == XrOverrideDecision::Clear) {
            XrLogText("XR_RUNTIME_JSON was", XrUtf8(XrEnvironment(L"XR_RUNTIME_JSON")));
            SetEnvironmentVariableW(L"XR_RUNTIME_JSON", nullptr);
        }

        std::wstring chosen = XrEnvironment(L"XR_RUNTIME_JSON");
        const char* source = "XR_RUNTIME_JSON (process only)";
        if (!chosen.empty() && elevated) {
            Log("[xr-runtime] WARNING: the game is running elevated (as administrator); the OpenXR loader"
                " ignores XR_RUNTIME_JSON there and uses the registered runtime. Do not run the game as administrator.");
            chosen.clear();
        }
        if (chosen.empty()) {
            chosen = XrRegistered32Runtime();
            source = "registered 32-bit ActiveRuntime (HKLM WOW6432Node)";
            XrManifestCheck registered = XrCheckManifest(chosen, "runtime");
            // Meta's 32-bit runtime fails in xrCreateSession; a registered runtime that is
            // missing or not x86 cannot work at all. Either way, a running SteamVR with a usable
            // Win32 runtime is the better choice, applied for this process only.
            const bool meta = XrLower(chosen).find(L"oculus") != std::wstring::npos;
            if (!elevated && (chosen.empty() || registered.unusable() || meta)) {
                const std::wstring steamVr = XrRunningSteamVr32();
                if (!steamVr.empty()) {
                    Log("[xr-runtime] registered 32-bit runtime %s; SteamVR is running with a usable Win32 runtime,"
                        " so this process uses it", chosen.empty() ? "is not set" : meta ? "is Meta's" : "is unusable");
                    SetEnvironmentVariableW(L"XR_RUNTIME_JSON", steamVr.c_str());
                    chosen = steamVr; source = "running SteamVR's Win32 runtime (process only)";
                }
            }
        }
        const XrManifestCheck picked = XrCheckManifest(chosen, "runtime");
        XrLogText("chosen runtime manifest", chosen.empty() ? std::string("<none>") : XrUtf8(chosen));
        Log("[xr-runtime] source: %s", source);
        if (picked.parsed && !picked.searchPath) {
            XrLogText("runtime library", XrUtf8(picked.library));
            Log("[xr-runtime] runtime library bitness: %s%s", XrPeKindName(picked.pe),
                picked.pe == XrPeKind::X86 ? " (matches this 32-bit game)" : " - CANNOT load into this 32-bit game");
        } else if (picked.searchPath) {
            XrLogText("runtime library (DLL search path, not checked)", picked.fields.library);
        } else if (!chosen.empty()) {
            Log("[xr-runtime] runtime manifest %s", picked.exists ? "could not be parsed" : "does not exist");
        }
        g_xrNoRuntime = chosen.empty() || picked.unusable();
        if (g_xrNoRuntime) XrLogNoRuntimeHelp();

        int disabled = XrDisableBadLayers(HKEY_LOCAL_MACHINE, "HKLM");
        disabled += XrDisableBadLayers(HKEY_CURRENT_USER, "HKCU");
        Log("[xr-runtime] implicit API layers disabled for this process: %d", disabled);
        if (!XrEnvironment(L"XR_ENABLE_API_LAYERS").empty())
            Log("[xr-runtime] note: XR_ENABLE_API_LAYERS is set and enables explicit layers; unset it if VR fails to start");
    } catch (...) {
        Log("[xr-runtime] runtime selection incomplete; the OpenXR loader's own choice applies");
    }
}
