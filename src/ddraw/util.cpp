// SWAT 2 compatibility layer - configuration, logging and codec loading.
#include "common.h"
#include <stdio.h>
#include <stdarg.h>
#include <vfw.h>
#include <mmreg.h>
#include <msacm.h>

Config g_cfg = { false, true, false, true, 0, 0, false, true, 1, true, false, true };
char   g_gameDir[MAX_PATH] = "";

static CRITICAL_SECTION g_logLock;
static FILE*            g_logFile = nullptr;

static bool IniBool(const char* ini, const char* key, bool def)
{
    return GetPrivateProfileIntA("ddraw", key, def ? 1 : 0, ini) != 0;
}

void LoadConfig()
{
    // Directory of the game executable.
    GetModuleFileNameA(nullptr, g_gameDir, MAX_PATH);
    char* slash = strrchr(g_gameDir, '\\');
    if (slash) slash[1] = 0;

    char ini[MAX_PATH];
    lstrcpyA(ini, g_gameDir);
    lstrcatA(ini, "ddraw.ini");

    g_cfg.log              = IniBool(ini, "log", g_cfg.log);
    g_cfg.loadCodecs       = IniBool(ini, "load_codecs", g_cfg.loadCodecs);
    g_cfg.singleCpu        = IniBool(ini, "single_cpu", g_cfg.singleCpu);
    g_cfg.fakeStaticColors = IniBool(ini, "static_colors", g_cfg.fakeStaticColors);
    g_cfg.fullscreenMode   = GetPrivateProfileIntA("ddraw", "fullscreen_mode", g_cfg.fullscreenMode, ini);
    g_cfg.refreshMs        = GetPrivateProfileIntA("ddraw", "refresh_ms", g_cfg.refreshMs, ini);
    g_cfg.perf             = GetPrivateProfileIntA("ddraw", "perf", g_cfg.perf, ini) != 0;
    g_cfg.batch            = GetPrivateProfileIntA("ddraw", "batch_updates", g_cfg.batch, ini) != 0;
    g_cfg.timerRes         = GetPrivateProfileIntA("ddraw", "timer_resolution", g_cfg.timerRes, ini);
    g_cfg.exactTimers      = GetPrivateProfileIntA("ddraw", "exact_timers", g_cfg.exactTimers, ini) != 0;
    g_cfg.clampView        = GetPrivateProfileIntA("ddraw", "clamp_view", g_cfg.clampView, ini) != 0;
    g_cfg.fixNarrowMaps    = GetPrivateProfileIntA("ddraw", "fix_narrow_maps", g_cfg.fixNarrowMaps, ini) != 0;

    InitializeCriticalSection(&g_logLock);
    if (g_cfg.log) {
        char path[MAX_PATH];
        lstrcpyA(path, g_gameDir);
        lstrcatA(path, "ddraw.log");
        g_logFile = fopen(path, "w");
    }
}

void LogF(const char* fmt, ...)
{
    if (!g_logFile) return;
    EnterCriticalSection(&g_logLock);
    fprintf(g_logFile, "[%8lu] ", GetTickCount());
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_logFile, fmt, ap);
    va_end(ap);
    fputc('\n', g_logFile);
    fflush(g_logFile);
    LeaveCriticalSection(&g_logLock);
}

// ---------------------------------------------------------------------------
// Indeo codecs
//
// All of the game's movies are Indeo Video 5 (IV50) with Indeo Audio (0x0402).
// Steam's RegisterGame.bat copies the codecs into %WINDIR%\system32, which on
// 64-bit Windows is the 64-bit system directory, so the 32-bit game can never
// load them. Instead of touching the system, register the copies shipped in
// __support\add for this process only (ICInstall / acmDriverAdd with a
// function pointer). Nothing is written to the registry or system folders.
// ---------------------------------------------------------------------------
static HMODULE LoadBundled(const char* name)
{
    const char* dirs[] = { "", "__support\\add\\" };
    for (const char* d : dirs) {
        char path[MAX_PATH];
        lstrcpyA(path, g_gameDir);
        lstrcatA(path, d);
        lstrcatA(path, name);
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) continue;
        HMODULE h = LoadLibraryExA(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (h) return h;
        LogF("codec: LoadLibrary(%s) failed, err=%lu", path, GetLastError());
    }
    return nullptr;
}

// Adapter in front of the Indeo Video DriverProc.
//
// When a codec is installed as a function, Windows' ICOpen first sends
// ICM_GETINFO with dwDriverId = 0 (no instance opened yet). ir50_32.dll treats
// dwDriverId as a pointer to its instance data and crashes on the NULL. Give
// such calls a private "query" instance instead.
typedef LRESULT(WINAPI* DriverProcFn)(DWORD_PTR, HDRVR, UINT, LPARAM, LPARAM);
static DriverProcFn     g_ir50Proc = nullptr;
static DWORD_PTR        g_ir50Probe = 0;
static CRITICAL_SECTION g_ir50Lock;

static LRESULT WINAPI Ir50DriverProc(DWORD_PTR id, HDRVR hdrv, UINT msg, LPARAM p1, LPARAM p2)
{
    if (id == 0 && msg >= DRV_USER) {
        EnterCriticalSection(&g_ir50Lock);
        if (!g_ir50Probe) {
            g_ir50Proc(0, hdrv, DRV_LOAD, 0, 0);
            g_ir50Proc(0, hdrv, DRV_ENABLE, 0, 0);
            ICOPEN open = {};
            open.dwSize = sizeof(open);
            open.fccType = ICTYPE_VIDEO;
            open.fccHandler = mmioFOURCC('i', 'v', '5', '0');
            open.dwVersion = ICVERSION;
            open.dwFlags = ICMODE_QUERY;
            g_ir50Probe = (DWORD_PTR)g_ir50Proc(0, hdrv, DRV_OPEN, 0, (LPARAM)&open);
            LogF("codec: Indeo Video query instance %p", (void*)g_ir50Probe);
        }
        id = g_ir50Probe;
        LeaveCriticalSection(&g_ir50Lock);
        if (!id) return ICERR_UNSUPPORTED;
    }
    return g_ir50Proc(id, hdrv, msg, p1, p2);
}

void InstallLocalCodecs()
{
    if (!g_cfg.loadCodecs) return;
    InitializeCriticalSection(&g_ir50Lock);

    if (HMODULE ir50 = LoadBundled("ir50_32.dll")) {
        g_ir50Proc = (DriverProcFn)GetProcAddress(ir50, "DriverProc");
        if (g_ir50Proc) {
            LPARAM proc = (LPARAM)Ir50DriverProc;
            BOOL a = ICInstall(ICTYPE_VIDEO, mmioFOURCC('i', 'v', '5', '0'), proc, nullptr, ICINSTALL_FUNCTION);
            BOOL b = ICInstall(ICTYPE_VIDEO, mmioFOURCC('I', 'V', '5', '0'), proc, nullptr, ICINSTALL_FUNCTION);
            LogF("codec: Indeo Video 5 installed locally (%d,%d)", a, b);
        }
    } else {
        LogF("codec: ir50_32.dll not found");
    }

    if (HMODULE iac = LoadBundled("iac25_32.ax")) {
        FARPROC proc = GetProcAddress(iac, "DriverProc");
        if (proc) {
            HACMDRIVERID had = nullptr;
            MMRESULT r = acmDriverAdd(&had, iac, (LPARAM)proc, 0, ACM_DRIVERADDF_FUNCTION);
            LogF("codec: Indeo Audio installed locally (mmr=%u)", r);
        }
    } else {
        LogF("codec: iac25_32.ax not found");
    }
}
