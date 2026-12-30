// Minimal WILD HEARTS model-quality fix + optional graphics-config overrides, shipped as a
// winmm.dll proxy.
//
// - Forwards all system winmm.dll exports (names + ordinals) to
//   %SystemRoot%\System32\winmm.dll, resolved lazily on first use.
// - Hooks WILD HEARTS.exe 1.0.3.3 graphics-config row loader (RVA 0x38cf3c0) with a
//   prologue-validated MinHook detour and floors CGameHardwareDependentGraphicsConfig
//   .modelQualityID (+0x28) to 3 (High preset) by default.
// - Optional WildHeartsModelQualityFix.ini next to winmm.dll can override the other
//   CGameHardwareDependentGraphicsConfig row fields found in 1.0.3.3 (quality IDs,
//   feature toggles, and the four float scale fields incl. shadowClipDistScale,
//   fieldObjectClipDistScale, fieldObjectLODDistScale and RLRSampleScale).
// - Fail-closed: if the executable build/prologue does not match, no hook is installed.
//
// No other game files, shaders, D3D12 hooks, or overlays are touched.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "MinHook.h"
#include "winmm_exports.h"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

extern "C" const WinmmExport g_winmm_exports[];
extern "C" const size_t g_winmm_export_count;
extern "C" void EnsureWinmmResolved();

namespace {

constexpr int kDefaultModelQualityFloor = 3;
constexpr uint32_t kGfxCfgRva = 0x38cf3c0;
// WILD HEARTS.exe 1.0.3.3 (Steam): CGameHardwareDependentGraphicsConfig row loader prologue.
constexpr uint8_t kGfxCfgPrologue[16] = {
    0x4c, 0x8b, 0xdc, 0x55, 0x56, 0x48, 0x8b, 0xec, 0x48, 0x83, 0xec, 0x68, 0x48, 0x8b, 0x05, 0xfd,
};

using FnGfxCfg = uint64_t (*)(uint64_t, uint64_t, uint64_t);

FnGfxCfg g_origGfxCfg = nullptr;
std::atomic<uint32_t> g_fixCount{0};
std::atomic<int> g_loggedFixes{0};

struct CfgIntDef
{
    int offset;
    bool isByte;
    const char* name;
    const char* key;
};
constexpr CfgIntDef kCfgIntDefs[] = {
    {0x24, false, "configPresetID", "cfg_preset_id"},
    {0x28, false, "modelQualityID", "cfg_model_quality_id"},
    {0x2c, false, "textureFilteringID", "cfg_texture_filtering_id"},
    {0x30, false, "shadowQualityID", "cfg_shadow_quality_id"},
    {0x34, false, "reflectionQualityID", "cfg_reflection_quality_id"},
    {0x38, false, "globalIlluminationID", "cfg_gi_id"},
    {0x3c, false, "cloudQualityID", "cfg_cloud_quality_id"},
    {0x48, false, "particleVisibleNumType", "cfg_particle_visible_id"},
    {0x4c, false, "proceduralDensityID", "cfg_procedural_density_id"},
    {0x59, true, "enableHDR", "cfg_enable_hdr"},
    {0x5c, true, "enableDOF", "cfg_enable_dof"},
    {0x5a, true, "enableMotionBlur", "cfg_enable_motion_blur"},
    {0x5b, true, "enableAmbientOcclusion", "cfg_enable_ao"},
};
constexpr size_t kCfgIntCount = sizeof(kCfgIntDefs) / sizeof(kCfgIntDefs[0]);

struct CfgFloatDef
{
    int offset;
    const char* name;
    const char* key;
};
constexpr CfgFloatDef kCfgFloatDefs[] = {
    {0x68, "RLRSampleScale", "cfg_rlr_sample_scale"},
    {0x6c, "shadowClipDistScale", "cfg_shadow_clip_scale"},
    {0x70, "fieldObjectClipDistScale", "cfg_field_clip_scale"},
    {0x74, "fieldObjectLODDistScale", "cfg_field_lod_scale"},
};
constexpr size_t kCfgFloatCount = sizeof(kCfgFloatDefs) / sizeof(kCfgFloatDefs[0]);

struct CfgOverrides
{
    int modelQualityFloor = kDefaultModelQualityFloor;
    bool hasInt[kCfgIntCount] = {};
    int intValue[kCfgIntCount] = {};
    bool hasFloat[kCfgFloatCount] = {};
    float floatValue[kCfgFloatCount] = {};
};
CfgOverrides g_cfg;

void LogLine(const char* fmt, ...)
{
    wchar_t base[MAX_PATH * 2] = {};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, (DWORD)std::size(base));
    if (n == 0 || n >= std::size(base) - 48)
        return;

    wchar_t dir[MAX_PATH * 2] = {};
    swprintf_s(dir, L"%s\\WildHeartsModelQualityFix", base);
    CreateDirectoryW(dir, nullptr);

    wchar_t path[MAX_PATH * 2] = {};
    swprintf_s(path, L"%s\\fix.log", dir);

    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return;

    char body[512] = {};
    va_list args;
    va_start(args, fmt);
    vsnprintf(body, sizeof(body), fmt, args);
    va_end(args);

    SYSTEMTIME st = {};
    GetLocalTime(&st);
    char line[640] = {};
    const int len = std::snprintf(line, sizeof(line), "[%04u-%02u-%02u %02u:%02u:%02u] pid=%lu %s\r\n",
                                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                                  (unsigned long)GetCurrentProcessId(), body);
    if (len > 0)
    {
        DWORD written = 0;
        WriteFile(f, line, (DWORD)(len < (int)sizeof(line) ? len : (int)sizeof(line) - 1), &written, nullptr);
    }
    CloseHandle(f);
}

bool ReadWholeFile(const wchar_t* path, char* out, size_t cap, size_t* outLen)
{
    if (outLen)
        *outLen = 0;
    if (!path || !out || cap < 2)
        return false;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(f, &size) || size.QuadPart < 0 || (uint64_t)size.QuadPart >= cap)
    {
        CloseHandle(f);
        return false;
    }
    DWORD got = 0;
    const BOOL ok = ReadFile(f, out, (DWORD)size.QuadPart, &got, nullptr);
    CloseHandle(f);
    if (!ok)
        return false;
    out[got] = 0;
    if (outLen)
        *outLen = got;
    return true;
}

char* Trim(char* s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        ++s;
    size_t n = std::strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
    return s;
}

void ApplyConfigLine(char* line)
{
    char* s = Trim(line);
    if (!*s || *s == '#' || *s == ';')
        return;
    char* eq = std::strchr(s, '=');
    if (!eq)
        return;
    *eq = 0;
    char* key = Trim(s);
    char* val = Trim(eq + 1);
    if (!*key)
        return;

    if (_stricmp(key, "model_quality_floor") == 0)
    {
        int v = std::atoi(val);
        if (v < 0)
            v = 0;
        if (v > 3)
            v = 3;
        g_cfg.modelQualityFloor = v;
        LogLine("config: model_quality_floor=%d", v);
        return;
    }
    for (size_t i = 0; i < kCfgIntCount; ++i)
    {
        if (_stricmp(key, kCfgIntDefs[i].key) != 0)
            continue;
        int v = std::atoi(val);
        if (v < 0)
        {
            g_cfg.hasInt[i] = false;
            LogLine("config: %s=off", kCfgIntDefs[i].key);
            return;
        }
        if (kCfgIntDefs[i].isByte)
            v = (v != 0) ? 1 : 0;
        else if (v > 31)
            v = 31;
        g_cfg.hasInt[i] = true;
        g_cfg.intValue[i] = v;
        LogLine("config: %s=%d (%s +0x%x)", kCfgIntDefs[i].key, v, kCfgIntDefs[i].name, kCfgIntDefs[i].offset);
        return;
    }
    for (size_t i = 0; i < kCfgFloatCount; ++i)
    {
        if (_stricmp(key, kCfgFloatDefs[i].key) != 0)
            continue;
        const double d = std::atof(val);
        if (!(d == d) || d < 0.0 || d > 1000.0)
        {
            g_cfg.hasFloat[i] = false;
            LogLine("config: %s invalid/ignored (%s)", kCfgFloatDefs[i].key, val);
            return;
        }
        g_cfg.hasFloat[i] = true;
        g_cfg.floatValue[i] = (float)d;
        LogLine("config: %s=%.6g (%s +0x%x)", kCfgFloatDefs[i].key, d, kCfgFloatDefs[i].name, kCfgFloatDefs[i].offset);
        return;
    }
    LogLine("config: unknown key '%s' ignored", key);
}

void LoadConfig()
{
    wchar_t modPath[MAX_PATH * 2] = {};
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&LoadConfig), &self) ||
        !self || GetModuleFileNameW(self, modPath, (DWORD)std::size(modPath)) == 0)
        return;
    wchar_t* slash = wcsrchr(modPath, L'\\');
    if (slash)
        slash[1] = 0;
    wchar_t cfgPath[MAX_PATH * 2] = {};
    swprintf_s(cfgPath, L"%sWildHeartsModelQualityFix.ini", modPath);

    char buf[65536] = {};
    size_t len = 0;
    if (!ReadWholeFile(cfgPath, buf, sizeof(buf), &len))
    {
        LogLine("config: no WildHeartsModelQualityFix.ini next to winmm.dll; defaults (floor=%d, overrides off)",
                g_cfg.modelQualityFloor);
        return;
    }
    wchar_t shown[MAX_PATH * 2] = {};
    swprintf_s(shown, L"%s", cfgPath);
    char shownA[MAX_PATH * 4] = {};
    WideCharToMultiByte(CP_ACP, 0, shown, -1, shownA, sizeof(shownA), nullptr, nullptr);
    LogLine("config: loaded %s (%zu bytes)", shownA, len);

    char* p = buf;
    while (*p)
    {
        char* next = std::strchr(p, '\n');
        if (!next)
        {
            ApplyConfigLine(p);
            break;
        }
        *next = 0;
        ApplyConfigLine(p);
        p = next + 1;
    }
}

uintptr_t WinmmMissing()
{
    return 0;
}

bool ResolveWinmmExports()
{
    wchar_t sysDir[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(sysDir, (UINT)std::size(sysDir));
    if (n == 0 || n >= std::size(sysDir) - 16)
        return false;
    wcscat_s(sysDir, L"\\winmm.dll");
    HMODULE real = LoadLibraryW(sysDir);
    if (!real)
    {
        LogLine("init: failed to load system winmm.dll err=%lu", GetLastError());
        return false;
    }
    size_t ok = 0;
    for (size_t i = 0; i < g_winmm_export_count; ++i)
    {
        const WinmmExport& e = g_winmm_exports[i];
        FARPROC p = nullptr;
        if (e.name[0] == 'O' && e.name[1] == 'r' && e.name[2] == 'd' && e.name[3] == '_')
            p = GetProcAddress(real, MAKEINTRESOURCEA(e.ordinal));
        else
        {
            p = GetProcAddress(real, e.name);
            if (!p)
                p = GetProcAddress(real, MAKEINTRESOURCEA(e.ordinal));
        }
        if (!p)
        {
            *e.target = reinterpret_cast<uintptr_t>(&WinmmMissing);
            continue;
        }
        *e.target = reinterpret_cast<uintptr_t>(p);
        ++ok;
    }
    LogLine("init: resolved %zu/%zu winmm exports from system32", ok, g_winmm_export_count);
    return ok > 0;
}

bool IsRangeAccessible(uint64_t addr, size_t len, bool needWrite)
{
    if (!addr || !len)
        return false;
    uint64_t cur = addr;
    const uint64_t end = addr + len;
    while (cur < end)
    {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0)
            return false;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD) || (mbi.Protect & PAGE_NOACCESS))
            return false;
        const DWORD p = mbi.Protect & 0xFF;
        const bool readable =
            p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_WRITECOPY ||
            p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
        const bool writable =
            p == PAGE_READWRITE || p == PAGE_WRITECOPY || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
        if (!readable || (needWrite && !writable))
            return false;
        const uint64_t rEnd = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (rEnd <= cur)
            return false;
        cur = rEnd;
    }
    return true;
}

// CGameHardwareDependentGraphicsConfig row loader: (configRow, assetData, rowIndex).
uint64_t DetourGfxCfg(uint64_t a, uint64_t b, uint64_t c)
{
    uint64_t ret = g_origGfxCfg(a, b, c);
    if (!IsRangeAccessible(a, 0x78, false))
        return ret;

    // 1) Model-quality floor (default 3 = High preset) so static field objects keep full LODs.
    if (g_cfg.modelQualityFloor > 0 && IsRangeAccessible(a + 0x28, sizeof(int), true))
    {
        int* mq = reinterpret_cast<int*>(a + 0x28);
        const int old = *mq;
        if (old < g_cfg.modelQualityFloor)
        {
            *mq = g_cfg.modelQualityFloor;
            const int ln = g_loggedFixes.fetch_add(1, std::memory_order_relaxed);
            if (ln < 32)
                LogLine("cfgfix: row=%llu modelQualityID(+0x28) %d -> %d",
                        (unsigned long long)c, old, g_cfg.modelQualityFloor);
        }
    }

    // 2) Optional explicit overrides (applied after the floor; cfg_model_quality_id can lower it).
    for (size_t i = 0; i < kCfgIntCount; ++i)
    {
        if (!g_cfg.hasInt[i])
            continue;
        const CfgIntDef& d = kCfgIntDefs[i];
        if (!IsRangeAccessible(a + d.offset, d.isByte ? 1 : 4, true))
            continue;
        if (d.isByte)
        {
            uint8_t* p = reinterpret_cast<uint8_t*>(a + d.offset);
            const unsigned old = *p;
            const unsigned nv = (unsigned)(g_cfg.intValue[i] ? 1 : 0);
            if (old != nv)
            {
                *p = (uint8_t)nv;
                LogLine("cfgsweep: row=%llu %s(+0x%x) %u -> %u",
                        (unsigned long long)c, d.name, d.offset, old, nv);
            }
        }
        else
        {
            int* p = reinterpret_cast<int*>(a + d.offset);
            const int old = *p;
            const int nv = g_cfg.intValue[i];
            if (old != nv)
            {
                *p = nv;
                LogLine("cfgsweep: row=%llu %s(+0x%x) %d -> %d",
                        (unsigned long long)c, d.name, d.offset, old, nv);
            }
        }
    }
    for (size_t i = 0; i < kCfgFloatCount; ++i)
    {
        if (!g_cfg.hasFloat[i])
            continue;
        const CfgFloatDef& d = kCfgFloatDefs[i];
        if (!IsRangeAccessible(a + d.offset, sizeof(float), true))
            continue;
        float* p = reinterpret_cast<float*>(a + d.offset);
        const float old = *p;
        const float nv = g_cfg.floatValue[i];
        if (old != nv)
        {
            *p = nv;
            LogLine("cfgsweep: row=%llu %s(+0x%x) %.6g -> %.6g",
                    (unsigned long long)c, d.name, d.offset, (double)old, (double)nv);
        }
    }
    return ret;
}

void InstallGfxCfgHook()
{
    HMODULE main = GetModuleHandleW(nullptr);
    if (!main)
    {
        LogLine("hook: no main module; skipped");
        return;
    }
    const uint64_t base = reinterpret_cast<uint64_t>(main);
    uint8_t* target = reinterpret_cast<uint8_t*>(base + kGfxCfgRva);
    if (!IsRangeAccessible(reinterpret_cast<uint64_t>(target), sizeof(kGfxCfgPrologue), false))
    {
        LogLine("hook: target 0x%llx not readable; skipped (unsupported build)", (unsigned long long)(uint64_t)target);
        return;
    }
    if (std::memcmp(target, kGfxCfgPrologue, sizeof(kGfxCfgPrologue)) != 0)
    {
        LogLine("hook: prologue mismatch at base=0x%llx rva=0x%x; skipped (unsupported build)",
                (unsigned long long)base, kGfxCfgRva);
        return;
    }
    MH_STATUS s = MH_Initialize();
    if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED)
    {
        LogLine("hook: MH_Initialize failed (%d)", (int)s);
        return;
    }
    s = MH_CreateHook(target, reinterpret_cast<LPVOID>(&DetourGfxCfg), reinterpret_cast<LPVOID*>(&g_origGfxCfg));
    if (s != MH_OK)
    {
        LogLine("hook: MH_CreateHook failed (%d)", (int)s);
        return;
    }
    s = MH_EnableHook(target);
    if (s != MH_OK)
    {
        LogLine("hook: MH_EnableHook failed (%d)", (int)s);
        MH_RemoveHook(target);
        return;
    }
    LogLine("hook: installed base=0x%llx rva=0x%x floor=%d", (unsigned long long)base, kGfxCfgRva,
            g_cfg.modelQualityFloor);
}

INIT_ONCE g_initOnce = INIT_ONCE_STATIC_INIT;

DWORD WINAPI InitThread(LPVOID)
{
    Sleep(100); // let the loader finish before loading system DLLs / hooking
    InitOnceExecuteOnce(
        &g_initOnce,
        [](PINIT_ONCE, PVOID, PVOID*) -> BOOL {
            LoadConfig();
            EnsureWinmmResolved();
            InstallGfxCfgHook();
            return TRUE;
        },
        nullptr, nullptr);
    return 0;
}

} // namespace

// Called lazily by winmm_proxy.asm forwarders when the first export is invoked.
extern "C" void EnsureWinmmResolved()
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(
        &once,
        [](PINIT_ONCE, PVOID, PVOID*) -> BOOL {
            ResolveWinmmExports();
            return TRUE;
        },
        nullptr, nullptr);
}

BOOL APIENTRY DllMain(HMODULE instance, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(instance);
        HANDLE h = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
        if (h)
            CloseHandle(h);
    }
    return TRUE;
}
