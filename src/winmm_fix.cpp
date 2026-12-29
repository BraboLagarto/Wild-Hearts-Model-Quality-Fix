// Minimal WILD HEARTS model-quality fix, shipped as a winmm.dll proxy.
//
// - Forwards all system winmm.dll exports (names + ordinals) to
//   %SystemRoot%\System32\winmm.dll, resolved lazily on first use.
// - Hooks WILD HEARTS.exe 1.0.3.3 graphics-config row loader (RVA 0x38cf3c0) with a
//   prologue-validated MinHook detour and floors CGameHardwareDependentGraphicsConfig
//   .modelQualityID (+0x28) to 3, matching the High preset. This prevents static field
//   objects (trees, staircases, railings, rubble, etc.) from collapsing into tiny proxy
//   LODs / disappearing at near-mid distances.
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
#include <cstring>
#include <iterator>

extern "C" const WinmmExport g_winmm_exports[];
extern "C" const size_t g_winmm_export_count;
extern "C" void EnsureWinmmResolved();

namespace {

constexpr int kModelQualityFloor = 3;
constexpr uint32_t kGfxCfgRva = 0x38cf3c0;
// WILD HEARTS.exe 1.0.3.3 (Steam): CGameHardwareDependentGraphicsConfig row loader prologue.
constexpr uint8_t kGfxCfgPrologue[16] = {
    0x4c, 0x8b, 0xdc, 0x55, 0x56, 0x48, 0x8b, 0xec, 0x48, 0x83, 0xec, 0x68, 0x48, 0x8b, 0x05, 0xfd,
};

using FnGfxCfg = uint64_t (*)(uint64_t, uint64_t, uint64_t);

FnGfxCfg g_origGfxCfg = nullptr;
std::atomic<uint32_t> g_fixCount{0};
std::atomic<int> g_loggedFixes{0};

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
    if (IsRangeAccessible(a, 0x78, false))
    {
        int* mq = reinterpret_cast<int*>(a + 0x28);
        if (IsRangeAccessible(a + 0x28, sizeof(int), true))
        {
            const int old = *mq;
            if (old < kModelQualityFloor)
            {
                *mq = kModelQualityFloor;
                const uint32_t n = g_fixCount.fetch_add(1, std::memory_order_relaxed);
                const int ln = g_loggedFixes.fetch_add(1, std::memory_order_relaxed);
                if (ln < 32)
                    LogLine("cfgfix: row=%llu modelQualityID(+0x28) %d -> %d",
                            (unsigned long long)c, old, kModelQualityFloor);
                (void)n;
            }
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
            kModelQualityFloor);
}

DWORD WINAPI InitThread(LPVOID)
{
    Sleep(100); // let the loader finish before loading system DLLs / hooking
    EnsureWinmmResolved();
    InstallGfxCfgHook();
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
