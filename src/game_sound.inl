// Playing a SoundCue the game already owns (empty-gun click, bolt/pump, takedown foley).
//
// The cues themselves are known: a field on the gun (WeaponClickSnd), the cycle-cue scan, the
// takedown notify scan. What has to be found at run time is the FUNCTION that plays one:
// Weapon.WeaponPlaySound, a script function whose bytecode calls the native PlaySound. It always
// exists; only its address changes between launches. It is found three ways, cheapest first, and
// every candidate must be named WeaponPlaySound, be a Function, and be owned by class Weapon:
//   1. the GObjects slot it sat in last launch (sound.txt beside mevr.log) - one read, at startup;
//   2. a full GObjects scan, at startup - the route that missed once while a level was loading;
//   3. on use, the held weapon's own class chain (TdWeapon_X -> TdWeapon -> Weapon), the same
//      Children/Next/SuperField walk every property lookup relies on - microseconds, load-proof.
// A miss is never remembered: the next sound tries again. Only a function that is found and then
// fails validation (an indexed native, wrong parameters) is given up on, since that cannot change.
//
// Fallbacks, if WeaponPlaySound cannot run: Actor.PlaySound on the player pawn (only when it is not
// an indexed native, which ProcessEvent skips), then - for the click only - a short click played
// through Windows audio, so pulling an empty trigger is never silent.
#pragma comment(lib, "winmm.lib")
#include <mmsystem.h>

static wchar_t  g_soundHintPath[MAX_PATH] = L"";
static int      g_soundFnState = 0;          // 0 not found yet, 1 usable, -1 found but unusable

static bool SoundIsWeaponPlaySound(uintptr_t fn)
{
    uint32_t cls = 0, outer = 0;
    return fn >= 0x10000 && g_offOuter >= 0 && ObjNameIs(fn, "WeaponPlaySound") &&
           SafeU32(fn + kUObjectClassOff, &cls) && ObjNameIs(cls, "Function") &&
           SafeU32(fn + g_offOuter, &outer) && outer >= 0x10000 && ObjNameIs(outer, "Weapon");
}

static void SoundHintPath()
{
    if (g_soundHintPath[0]) return;
    wchar_t base[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n && n < MAX_PATH) _snwprintf_s(g_soundHintPath, _TRUNCATE, L"%s\\MirrorsEdgeVR\\sound.txt", base);
}

static void SoundSaveHint(uint32_t index)
{
    SoundHintPath();
    if (!g_soundHintPath[0]) return;
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_soundHintPath, L"w") == 0 && f) { fprintf(f, "WeaponPlaySound %u\n", index); fclose(f); }
}

// Its slot in GObjects, by pointer compare only (no name reads), so a later launch can try it first.
static void SoundRememberSlot(uintptr_t fn)
{
    uint32_t data = 0, count = 0;
    if (!g_gobjAddr || !SafeU32(g_gobjAddr, &data) || !SafeU32(g_gobjAddr + 4, &count) || count > 4000000) return;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t obj = 0;
        if (SafeU32(data + i * 4, &obj) && obj == fn) { SoundSaveHint(i); return; }
    }
}

// Found: check it is runnable through ProcessEvent with Sound at +0, then publish it.
static bool SoundAdopt(uintptr_t fn, const char* how)
{
    uint32_t flags = 0; uint16_t index = 0;
    const bool read = SafeU32(fn + 0x90, &flags) && SafeRead(fn + 0x94, &index, 2);
    const bool callable = read && !((flags & 0x400) && index != 0);
    const bool params = callable && CombatParameter(fn, "Sound", "ObjectProperty", 0);
    if (!params) {
        g_soundFnState = -1;
        Log("[sound] Weapon.WeaponPlaySound %p (%s) is UNUSABLE: flags %08X native index %u%s", (void*)fn, how,
            flags, (unsigned)index, !callable ? " (an indexed native)" : " (Sound is not the first parameter)");
        return false;
    }
    g_gunWeaponPlaySoundFn = fn;
    g_soundFnState = 1;
    Log("[sound] Weapon.WeaponPlaySound %p found via %s", (void*)fn, how);
    return true;
}

// Background metadata thread: the remembered slot, else the full scan (which records the slot).
static void SoundResolveAtStartup()
{
    uint32_t data = 0, count = 0;
    if (!g_gobjAddr || g_offOuter < 0 || !SafeU32(g_gobjAddr, &data) || !SafeU32(g_gobjAddr + 4, &count)) {
        Log("[sound] WeaponPlaySound startup lookup skipped (object table not ready) - will look it up on first use");
        return;
    }
    SoundHintPath();
    FILE* f = nullptr;
    uint32_t hint = 0xFFFFFFFFu;
    if (g_soundHintPath[0] && _wfopen_s(&f, g_soundHintPath, L"r") == 0 && f) {
        if (fscanf_s(f, "WeaponPlaySound %u", &hint) != 1) hint = 0xFFFFFFFFu;
        fclose(f);
    }
    uint32_t obj = 0;
    if (hint < count && SafeU32(data + hint * 4, &obj) && SoundIsWeaponPlaySound(obj)) {
        SoundAdopt(obj, "last launch's slot");
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!SafeU32(data + i * 4, &obj) || obj < 0x10000 || !SoundIsWeaponPlaySound(obj)) continue;
        if (SoundAdopt(obj, "the startup scan")) SoundSaveHint(i);
        return;
    }
    Log("[sound] WeaponPlaySound not found by the startup scan (%u objects) - will look it up from the gun on first use", count);
}

// On use: the cached function, else the weapon's class chain. Cheap enough to retry on every sound.
static uintptr_t SoundWeaponPlayFn(uint32_t weapon)
{
    if (g_soundFnState == 1 && g_gunWeaponPlaySoundFn) return g_gunWeaponPlaySoundFn;
    if (g_soundFnState < 0 || !weapon || g_offChildren < 0 || g_offNext < 0) return 0;
    uint32_t cls = 0;
    if (!SafeU32(weapon + kUObjectClassOff, &cls)) return 0;
    for (int depth = 0; cls >= 0x10000 && depth < 16; ++depth) {
        uint32_t p = 0;
        SafeU32(cls + g_offChildren, &p);
        for (int n = 0; p >= 0x10000 && n < 1024; ++n) {
            if (SoundIsWeaponPlaySound(p)) {
                if (!SoundAdopt(p, "the gun's class")) return 0;
                SoundRememberSlot(p);
                return p;
            }
            uint32_t next = 0;
            if (!SafeU32(p + g_offNext, &next) || next == p) break;
            p = next;
        }
        uint32_t super = 0;
        if (!SafeU32(cls + 0x3C, &super)) break;   // UStruct::SuperField, as LookupProp
        cls = super;
    }
    static double s_lastMiss = -1e9;
    if (NowMs() - s_lastMiss > 5000.0) {
        s_lastMiss = NowMs();
        Log("[sound] WeaponPlaySound not in the class chain of weapon %p - will retry", (void*)(uintptr_t)weapon);
    }
    return 0;
}

// Actor.PlaySound(cue, bNotFirstPerson?, bNoRepToOwner?, bStopWhenOwnerDestroyed?, SoundLocation) on the
// pawn: only when ProcessEvent will run it (not an indexed native).
static bool SoundActorPlay(uint32_t cue, const MEVR_Vec3* where)
{
    if (!g_gunPlaySoundFn || !g_playerPawn) return false;
    static int s_ok = -1, s_locOff = -1, s_notRepOff = -1;
    if (s_ok < 0) {
        uint32_t flags = 0; uint16_t index = 0;
        s_ok = SafeU32(g_gunPlaySoundFn + 0x90, &flags) && SafeRead(g_gunPlaySoundFn + 0x94, &index, 2) &&
               !((flags & 0x400) && index != 0) &&
               CombatParameter(g_gunPlaySoundFn, "InSoundCue", "ObjectProperty", 0) ? 1 : 0;
        s_locOff = GunFunctionParamOffset(g_gunPlaySoundFn, "SoundLocation");
        s_notRepOff = GunFunctionParamOffset(g_gunPlaySoundFn, "bNotReplicated");
        Log("[sound] Actor.PlaySound fallback: %s (flags %08X, native index %u)",
            s_ok ? "available" : "unavailable", flags, (unsigned)index);
    }
    if (!s_ok) return false;
    alignas(4) uint8_t parms[64]{};
    memcpy(parms, &cue, 4);
    if (s_notRepOff >= 4 && s_notRepOff <= 60) { const uint32_t one = 1; memcpy(parms + s_notRepOff, &one, 4); }
    MEVR_Vec3 at{};
    if (!where && g_offActorLocation >= 0 && SafeRead(g_playerPawn + g_offActorLocation, &at, sizeof(at))) where = &at;
    if (where && s_locOff >= 4 && s_locOff <= 52) memcpy(parms + s_locOff, where, sizeof(MEVR_Vec3));
    return CombatCall(g_playerPawn, g_gunPlaySoundFn, parms);
}

enum { kSoundNone = 0, kSoundWeapon = 1, kSoundActor = 2 };
static const char* SoundRouteName(int r)
{
    return r == kSoundWeapon ? "played (WeaponPlaySound)" : r == kSoundActor ? "played (Actor.PlaySound fallback)" : "NOT PLAYED";
}

// Plays the game's own cue on `weapon` (at the weapon), else at the pawn. Returns the route used.
static int GamePlayCue(uint32_t weapon, uint32_t cue, const MEVR_Vec3* where = nullptr)
{
    if (!cue) return kSoundNone;
    if (const uintptr_t fn = SoundWeaponPlayFn(weapon)) {
        struct { uint32_t sound; float noise; uint32_t pad[6]; } wp{ cue, 0.0f, {} };
        if (CombatCall(weapon, fn, &wp)) return kSoundWeapon;
    }
    return SoundActorPlay(cue, where) ? kSoundActor : kSoundNone;
}

// Last resort for the empty-gun click: a short hammer-fall click generated once and played by
// Windows on the default output device. Not positional and not on the game's volume - which is
// why it is only used when neither game route could run.
static void SoundWindowsClick()
{
    static uint8_t s_wav[44 + 2 * 1764];   // 40 ms of 44.1 kHz mono 16-bit
    static bool s_built = false;
    if (!s_built) {
        const int rate = 44100, samples = 1764;
        auto put32 = [](uint8_t* p, uint32_t v) { memcpy(p, &v, 4); };
        auto put16 = [](uint8_t* p, uint16_t v) { memcpy(p, &v, 2); };
        memcpy(s_wav, "RIFF", 4); put32(s_wav + 4, 36 + samples * 2); memcpy(s_wav + 8, "WAVEfmt ", 8);
        put32(s_wav + 16, 16); put16(s_wav + 20, 1); put16(s_wav + 22, 1); put32(s_wav + 24, rate);
        put32(s_wav + 28, rate * 2); put16(s_wav + 32, 2); put16(s_wav + 34, 16);
        memcpy(s_wav + 36, "data", 4); put32(s_wav + 40, samples * 2);
        uint32_t noise = 0x2545F491u;
        for (int i = 0; i < samples; ++i) {
            const float t = (float)i / rate;
            float v = 0.0f;
            // Hammer strike: a noise transient with two metallic ring modes, then the sear's smaller tick.
            for (const float at : { 0.0f, 0.011f }) {
                const float dt = t - at;
                if (dt < 0.0f) continue;
                const float gain = at == 0.0f ? 1.0f : 0.45f;
                noise ^= noise << 13; noise ^= noise >> 17; noise ^= noise << 5;
                const float white = (float)(noise & 0xFFFF) / 32767.5f - 1.0f;
                v += gain * (white * expf(-dt / 0.0007f) * 0.8f +
                             sinf(6.2831853f * 3150.0f * dt) * expf(-dt / 0.004f) * 0.5f +
                             sinf(6.2831853f * 5230.0f * dt) * expf(-dt / 0.0025f) * 0.3f);
            }
            const float s = v * 0.32f;
            const int q = (int)(s > 1.0f ? 32767 : s < -1.0f ? -32767 : s * 32767.0f);
            put16(s_wav + 44 + i * 2, (uint16_t)(int16_t)q);
        }
        s_built = true;
    }
    // SND_MEMORY: the "name" is the WAV image itself, not a string.
#pragma warning(suppress: 6054)
    PlaySoundW((LPCWSTR)s_wav, nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}
