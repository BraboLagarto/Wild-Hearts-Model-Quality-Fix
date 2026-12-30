// Minimal WILD HEARTS model-quality fix + live-reloadable graphics-config overrides,
// shipped as a winmm.dll proxy.
//
// - Forwards all system winmm.dll exports (names + ordinals) to
//   %SystemRoot%\System32\winmm.dll, resolved lazily on first use.
// - Hooks WILD HEARTS.exe 1.0.3.3 graphics-config row loader (RVA 0x38cf3c0) with a
//   prologue-validated MinHook detour, floors CGameHardwareDependentGraphicsConfig
//   .modelQualityID (+0x28) to 3 (High preset), and applies optional WHLodFix.ini
//   overrides to the loaded rows.
// - Live reload: a thread registers reload_key (default F2, RegisterHotKey) and on press
//   re-reads WHLodFix.ini and re-applies changed overrides to every loaded row in memory
//   without restarting the game. Removing a key restores that field from the row's
//   original (pre-mod) snapshot; deleting the ini restores defaults (floor=3, overrides off).
// - Fail-closed: if the executable build/prologue does not match, no hook is installed.
//
// No other game files, shaders, D3D12 hooks, or overlays are touched.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "MinHook.h"
#include "winmm_exports.h"

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <vector>

extern "C" const WinmmExport g_winmm_exports[];
extern "C" const size_t g_winmm_export_count;
extern "C" void EnsureWinmmResolved();

namespace {

constexpr int kDefaultModelQualityFloor = 3;
constexpr uint32_t kGfxCfgRva = 0x38cf3c0;
constexpr size_t kRowBytes = 0x78;
constexpr size_t kMaxRows = 64;
// WILD HEARTS.exe 1.0.3.3 (Steam): CGameHardwareDependentGraphicsConfig row loader prologue.
constexpr uint8_t kGfxCfgPrologue[16] = {
    0x4c, 0x8b, 0xdc, 0x55, 0x56, 0x48, 0x8b, 0xec, 0x48, 0x83, 0xec, 0x68, 0x48, 0x8b, 0x05, 0xfd,
};

using FnGfxCfg = uint64_t (*)(uint64_t, uint64_t, uint64_t);

FnGfxCfg g_origGfxCfg = nullptr;
std::atomic<int> g_loggedFixes{0};

struct CfgIntDef
{
    int offset;
    bool isByte;
    const char* name;
    const char* key;
    bool live; // true: re-read by engine per frame/pass (safe to apply with F2)
};
constexpr CfgIntDef kCfgIntDefs[] = {
    {0x24, false, "configPresetID", "cfg_preset_id", false},
    {0x2c, false, "textureFilteringID", "cfg_texture_filtering_id", false},
    {0x30, false, "shadowQualityID", "cfg_shadow_quality_id", false},
    {0x34, false, "reflectionQualityID", "cfg_reflection_quality_id", false},
    {0x38, false, "globalIlluminationID", "cfg_gi_id", false},
    {0x3c, false, "cloudQualityID", "cfg_cloud_quality_id", false},
    {0x48, false, "particleVisibleNumType", "cfg_particle_visible_id", false},
    {0x4c, false, "proceduralDensityID", "cfg_procedural_density_id", false},
    // Post-process feature toggles: boolean pass flags read per frame (motion blur verified live).
    {0x59, true, "enableHDR", "cfg_enable_hdr", false},
    {0x5a, true, "enableMotionBlur", "cfg_enable_motion_blur", true},
    {0x5b, true, "enableAmbientOcclusion", "cfg_enable_ao", true},
    {0x5c, true, "enableDOF", "cfg_enable_dof", true},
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
    int reloadKey = VK_F2;
    char reloadKeyName[32] = "F2";
};

int ParseKeyName(const char* name, char* outName, size_t outNameCap)
{
    if (!name || !*name)
        return 0;
    char up[32] = {};
    size_t n = std::strlen(name);
    if (n >= sizeof(up))
        n = sizeof(up) - 1;
    for (size_t i = 0; i < n; ++i)
    {
        char c = name[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        up[i] = c;
    }
    if (up[0] == 'F' && up[1] >= '0' && up[1] <= '9')
    {
        const int num = std::atoi(up + 1);
        if (num >= 1 && num <= 24)
        {
            if (outName)
                std::snprintf(outName, outNameCap, "F%d", num);
            return VK_F1 + (num - 1);
        }
    }
    struct NamedKey { const char* name; int vk; };
    static const NamedKey named[] = {
        {"INSERT", VK_INSERT}, {"INS", VK_INSERT}, {"DELETE", VK_DELETE}, {"DEL", VK_DELETE},
        {"HOME", VK_HOME}, {"END", VK_END}, {"PAGEUP", VK_PRIOR}, {"PGUP", VK_PRIOR},
        {"PAGEDOWN", VK_NEXT}, {"PGDN", VK_NEXT}, {"PAUSE", VK_PAUSE}, {"SCROLLLOCK", VK_SCROLL},
        {"SPACE", VK_SPACE}, {"TAB", VK_TAB}, {"BACKSPACE", VK_BACK}, {"ENTER", VK_RETURN},
    };
    for (const NamedKey& k : named)
    {
        if (std::strcmp(up, k.name) == 0)
        {
            if (outName)
                std::snprintf(outName, outNameCap, "%s", k.name);
            return k.vk;
        }
    }
    // Hex (0xNN) or decimal virtual-key code.
    char* end = nullptr;
    long v = std::strtol(up, &end, 0);
    if (end && *end == 0 && v >= 1 && v <= 254)
    {
        if (outName)
            std::snprintf(outName, outNameCap, "VK_0x%02X", (unsigned)v);
        return (int)v;
    }
    return 0;
}

struct RowState
{
    uint64_t ptr = 0;
    uint32_t index = 0;
    uint8_t original[kRowBytes] = {};
};

std::mutex g_stateMu;
CfgOverrides g_cfg;
std::vector<RowState> g_rows;
wchar_t g_cfgPath[MAX_PATH * 2] = {};
wchar_t g_modDir[MAX_PATH * 2] = {};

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
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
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

void ApplyConfigLine(char* line, CfgOverrides* cfg, bool logKeys)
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

    if (_stricmp(key, "reload_key") == 0)
    {
        char nm[32] = {};
        const int vk = ParseKeyName(val, nm, sizeof(nm));
        if (vk > 0)
        {
            cfg->reloadKey = vk;
            std::snprintf(cfg->reloadKeyName, sizeof(cfg->reloadKeyName), "%s", nm);
            if (logKeys)
                LogLine("config: reload_key=%s (VK=0x%02X)", nm, (unsigned)vk);
        }
        else if (logKeys)
        {
            LogLine("config: reload_key '%s' invalid; keeping %s", val, cfg->reloadKeyName);
        }
        return;
    }

    if (_stricmp(key, "model_quality_floor") == 0)
    {
        int v = std::atoi(val);
        if (v < 0)
            v = 0;
        if (v > 3)
            v = 3;
        cfg->modelQualityFloor = v;
        if (logKeys)
            LogLine("config: model_quality_floor=%d [restart-required]", v);
        return;
    }
    for (size_t i = 0; i < kCfgIntCount; ++i)
    {
        if (_stricmp(key, kCfgIntDefs[i].key) != 0)
            continue;
        const int raw = std::atoi(val);
        if (raw < 0)
        {
            cfg->hasInt[i] = false;
            if (logKeys)
                LogLine("config: %s=off", kCfgIntDefs[i].key);
            return;
        }
        int v = raw;
        if (kCfgIntDefs[i].isByte)
            v = (v != 0) ? 1 : 0;
        else if (v > 31)
            v = 31;
        cfg->hasInt[i] = true;
        cfg->intValue[i] = v;
        if (logKeys)
            LogLine("config: %s=%d (%s +0x%x) [%s]", kCfgIntDefs[i].key, v, kCfgIntDefs[i].name,
                    kCfgIntDefs[i].offset, kCfgIntDefs[i].live ? "live" : "restart-required");
        return;
    }
    for (size_t i = 0; i < kCfgFloatCount; ++i)
    {
        if (_stricmp(key, kCfgFloatDefs[i].key) != 0)
            continue;
        const double d = std::atof(val);
        if (!(d == d) || d < 0.0 || d > 1000.0)
        {
            cfg->hasFloat[i] = false;
            if (logKeys)
                LogLine("config: %s invalid/ignored (%s)", kCfgFloatDefs[i].key, val);
            return;
        }
        cfg->hasFloat[i] = true;
        cfg->floatValue[i] = (float)d;
        if (logKeys)
            LogLine("config: %s=%.6g (%s +0x%x) [live]", kCfgFloatDefs[i].key, d, kCfgFloatDefs[i].name,
                    kCfgFloatDefs[i].offset);
        return;
    }
    if (logKeys)
        LogLine("config: unknown key '%s' ignored", key);
}

// Parses path into *out (defaults first). Returns false if the file does not exist/could not be read.
bool LoadConfigFile(const wchar_t* path, CfgOverrides* out, bool logKeys, const char* context)
{
    *out = CfgOverrides();
    char buf[65536] = {};
    size_t len = 0;
    if (!ReadWholeFile(path, buf, sizeof(buf), &len))
    {
        if (logKeys)
            LogLine("%s: no WHLodFix.ini; defaults (floor=%d, overrides off)", context, out->modelQualityFloor);
        return false;
    }
    if (logKeys)
        LogLine("%s: loaded WHLodFix.ini (%zu bytes)", context, len);
    char* p = buf;
    while (*p)
    {
        char* next = std::strchr(p, '\n');
        if (!next)
        {
            ApplyConfigLine(p, out, logKeys);
            break;
        }
        *next = 0;
        ApplyConfigLine(p, out, logKeys);
        p = next + 1;
    }
    return true;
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

// Apply floor + current overrides to one row, using its original snapshot to restore fields
// when an override is removed. Caller holds g_stateMu.
void ApplyRowLocked(RowState& r, const CfgOverrides& cfg, bool reload)
{
    if (!IsRangeAccessible(r.ptr, kRowBytes, false))
    {
        if (reload)
            LogLine("reapply: row=%llu ptr=0x%llx inaccessible; skipped", (unsigned long long)r.index,
                    (unsigned long long)r.ptr);
        return;
    }
    uint8_t* live = reinterpret_cast<uint8_t*>(r.ptr);
    const char* tag = reload ? "reapply" : "cfg";

    // modelQualityID (+0x28) has one control only: model_quality_floor.
    // Floor 1..3 raises lower rows to that level; 0 restores the row's original value.
    if (IsRangeAccessible(r.ptr + 0x28, sizeof(int), true))
    {
        int origMq = 0;
        std::memcpy(&origMq, r.original + 0x28, 4);
        int wantMq = origMq;
        if (cfg.modelQualityFloor > 0 && wantMq < cfg.modelQualityFloor)
            wantMq = cfg.modelQualityFloor;
        int curMq = 0;
        std::memcpy(&curMq, live + 0x28, 4);
        if (curMq != wantMq)
        {
            std::memcpy(live + 0x28, &wantMq, 4);
            LogLine("%s: row=%llu modelQualityID(+0x28) %d -> %d", reload ? "reapply" : "cfgfix",
                    (unsigned long long)r.index, curMq, wantMq);
        }
    }

    for (size_t i = 0; i < kCfgIntCount; ++i)
    {
        const CfgIntDef& d = kCfgIntDefs[i];
        if (!IsRangeAccessible(r.ptr + d.offset, d.isByte ? 1 : 4, true))
            continue;
        int desired = 0;
        if (d.isByte)
        {
            desired = r.original[d.offset];
        }
        else
        {
            std::memcpy(&desired, r.original + d.offset, 4);
        }
        if (cfg.hasInt[i])
            desired = cfg.intValue[i];

        if (d.isByte)
        {
            const unsigned cur = live[d.offset];
            const unsigned nv = (unsigned)(desired ? 1 : 0);
            if (cur != nv)
            {
                live[d.offset] = (uint8_t)nv;
                LogLine("%s: row=%llu %s(+0x%x) %u -> %u", reload ? "reapply" : tag,
                        (unsigned long long)r.index, d.name, d.offset, cur, nv);
            }
        }
        else
        {
            int cur = 0;
            std::memcpy(&cur, live + d.offset, 4);
            if (cur != desired)
            {
                std::memcpy(live + d.offset, &desired, 4);
                LogLine("%s: row=%llu %s(+0x%x) %d -> %d", reload ? "reapply" : tag,
                        (unsigned long long)r.index, d.name, d.offset, cur, desired);
            }
        }
    }
    for (size_t i = 0; i < kCfgFloatCount; ++i)
    {
        const CfgFloatDef& d = kCfgFloatDefs[i];
        if (!IsRangeAccessible(r.ptr + d.offset, sizeof(float), true))
            continue;
        float desired = 0.0f;
        std::memcpy(&desired, r.original + d.offset, 4);
        if (cfg.hasFloat[i])
            desired = cfg.floatValue[i];
        float cur = 0.0f;
        std::memcpy(&cur, live + d.offset, 4);
        if (std::memcmp(&cur, &desired, sizeof(float)) != 0)
        {
            std::memcpy(live + d.offset, &desired, sizeof(float));
            LogLine("%s: row=%llu %s(+0x%x) %.6g -> %.6g", reload ? "reapply" : tag,
                    (unsigned long long)r.index, d.name, d.offset, (double)cur, (double)desired);
        }
    }
}

// CGameHardwareDependentGraphicsConfig row loader: (configRow, assetData, rowIndex).
uint64_t DetourGfxCfg(uint64_t a, uint64_t b, uint64_t c)
{
    uint64_t ret = g_origGfxCfg(a, b, c);
    if (!IsRangeAccessible(a, kRowBytes, false))
        return ret;

    std::lock_guard<std::mutex> lock(g_stateMu);
    RowState* rs = nullptr;
    for (RowState& r : g_rows)
    {
        if (r.ptr == a)
        {
            rs = &r;
            break;
        }
    }
    bool newRow = false;
    if (!rs)
    {
        if (g_rows.size() >= kMaxRows)
            return ret;
        g_rows.emplace_back();
        rs = &g_rows.back();
        rs->ptr = a;
        newRow = true;
    }
    // The loader just filled this row: snapshot the untouched values, then apply active config.
    int rawMq = -1;
    std::memcpy(&rawMq, reinterpret_cast<const uint8_t*>(a) + 0x28, 4);
    std::memcpy(rs->original, reinterpret_cast<const uint8_t*>(a), kRowBytes);
    rs->index = static_cast<uint32_t>(c);
    if (newRow)
        LogLine("rowload: idx=%u ptr=0x%llx raw_modelQualityID=%d (tracked_rows=%zu)", (unsigned)c,
                (unsigned long long)a, rawMq, g_rows.size());
    ApplyRowLocked(*rs, g_cfg, false);
    return ret;
}

bool InstallGfxCfgHook()
{
    HMODULE main = GetModuleHandleW(nullptr);
    if (!main)
    {
        LogLine("hook: no main module; skipped");
        return false;
    }
    const uint64_t base = reinterpret_cast<uint64_t>(main);
    uint8_t* target = reinterpret_cast<uint8_t*>(base + kGfxCfgRva);
    if (!IsRangeAccessible(reinterpret_cast<uint64_t>(target), sizeof(kGfxCfgPrologue), false))
    {
        LogLine("hook: target 0x%llx not readable; skipped (unsupported build)", (unsigned long long)(uint64_t)target);
        return false;
    }
    if (std::memcmp(target, kGfxCfgPrologue, sizeof(kGfxCfgPrologue)) != 0)
    {
        LogLine("hook: prologue mismatch at base=0x%llx rva=0x%x; skipped (unsupported build)",
                (unsigned long long)base, kGfxCfgRva);
        return false;
    }
    MH_STATUS s = MH_Initialize();
    if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED)
    {
        LogLine("hook: MH_Initialize failed (%d)", (int)s);
        return false;
    }
    s = MH_CreateHook(target, reinterpret_cast<LPVOID>(&DetourGfxCfg), reinterpret_cast<LPVOID*>(&g_origGfxCfg));
    if (s != MH_OK)
    {
        LogLine("hook: MH_CreateHook failed (%d)", (int)s);
        return false;
    }
    s = MH_EnableHook(target);
    if (s != MH_OK)
    {
        LogLine("hook: MH_EnableHook failed (%d)", (int)s);
        MH_RemoveHook(target);
        return false;
    }
    LogLine("hook: installed base=0x%llx rva=0x%x floor=%d hotkey_reload=1", (unsigned long long)base, kGfxCfgRva,
            g_cfg.modelQualityFloor);
    return true;
}

std::atomic<int> g_reloadKey{VK_F2};

void ReloadFromHotkey()
{
    CfgOverrides next;
    if (GetFileAttributesW(g_cfgPath) != INVALID_FILE_ATTRIBUTES)
    {
        if (!LoadConfigFile(g_cfgPath, &next, true, "hotkey"))
        {
            LogLine("hotkey: failed to read WHLodFix.ini; keeping current config");
            return;
        }
    }
    else
    {
        next = CfgOverrides();
        LogLine("hotkey: WHLodFix.ini missing; restoring defaults (floor=%d, overrides off)", next.modelQualityFloor);
    }
    bool restartChanged = false;
    {
        std::lock_guard<std::mutex> lock(g_stateMu);
        if (next.modelQualityFloor != g_cfg.modelQualityFloor)
            restartChanged = true;
        for (size_t i = 0; i < kCfgIntCount; ++i)
        {
            if (!kCfgIntDefs[i].live &&
                (next.hasInt[i] != g_cfg.hasInt[i] ||
                 (next.hasInt[i] && next.intValue[i] != g_cfg.intValue[i])))
                restartChanged = true;
        }
        g_cfg = next;
        g_reloadKey.store(g_cfg.reloadKey, std::memory_order_relaxed);
        for (RowState& r : g_rows)
            ApplyRowLocked(r, g_cfg, true);
    }
    LogLine("hotkey: applied WHLodFix.ini (reload_key=%s)", g_cfg.reloadKeyName);
    if (restartChanged)
        LogLine("hotkey: NOTE restart-required keys changed; row memory was updated live, but the engine may use "
                "cached startup values until the game is restarted (e.g. shadowQualityID live can break lighting)");
}

DWORD WINAPI KeyThread(LPVOID)
{
    constexpr int kHotkeyId = 0x5748;
    MSG initMsg = {};
    PeekMessageW(&initMsg, nullptr, 0, 0, PM_NOREMOVE); // ensure thread message queue exists
    int attemptedKey = 0;
    int registeredKey = 0;
    for (;;)
    {
        const int vk = g_reloadKey.load(std::memory_order_relaxed);
        if (vk != attemptedKey)
        {
            if (registeredKey)
                UnregisterHotKey(nullptr, kHotkeyId);
            registeredKey = 0;
            attemptedKey = vk;
            if (vk > 0)
            {
                if (RegisterHotKey(nullptr, kHotkeyId, MOD_NOREPEAT, (UINT)vk))
                    registeredKey = vk;
                else
                    LogLine("hotkey: RegisterHotKey failed for VK=0x%02X err=%lu", (unsigned)vk, GetLastError());
            }
        }
        MSG msg = {};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_HOTKEY && msg.wParam == (WPARAM)kHotkeyId)
            {
                const int cur = g_reloadKey.load(std::memory_order_relaxed);
                LogLine("hotkey: key VK=0x%02X pressed -> reloading WHLodFix.ini", (unsigned)cur);
                ReloadFromHotkey();
            }
        }
        Sleep(30);
    }
    return 0;
}

void StartKeyThread()
{
    HANDLE h = CreateThread(nullptr, 0, KeyThread, nullptr, 0, nullptr);
    if (h)
        CloseHandle(h);
}

INIT_ONCE g_initOnce = INIT_ONCE_STATIC_INIT;

DWORD WINAPI InitThread(LPVOID)
{
    Sleep(100); // let the loader finish before loading system DLLs / hooking
    InitOnceExecuteOnce(
        &g_initOnce,
        [](PINIT_ONCE, PVOID, PVOID*) -> BOOL {
            wchar_t modPath[MAX_PATH * 2] = {};
            HMODULE self = nullptr;
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(&LoadConfigFile), &self) &&
                self && GetModuleFileNameW(self, modPath, (DWORD)std::size(modPath)) > 0)
            {
                wchar_t* slash = wcsrchr(modPath, L'\\');
                if (slash)
                    slash[1] = 0;
                wcscpy_s(g_modDir, modPath);
                swprintf_s(g_cfgPath, L"%sWHLodFix.ini", modPath);
            }
            LoadConfigFile(g_cfgPath, &g_cfg, true, "config");
            EnsureWinmmResolved();
            InstallGfxCfgHook();
            g_reloadKey.store(g_cfg.reloadKey, std::memory_order_relaxed);
            LogLine("init: hotkey reload enabled (key=%s, VK=0x%02X); press to reload WHLodFix.ini",
                    g_cfg.reloadKeyName, (unsigned)g_cfg.reloadKey);
            StartKeyThread();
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
