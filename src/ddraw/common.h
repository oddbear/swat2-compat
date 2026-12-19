// SWAT 2 compatibility layer - shared declarations.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define INITGUID
#include <windows.h>
#include <ddraw.h>

// ---------------------------------------------------------------------------
// Configuration (read from ddraw.ini next to the game executable)
// ---------------------------------------------------------------------------
struct Config {
    bool log;              // write ddraw.log
    bool loadCodecs;       // register bundled Indeo video/audio codecs in-process
    bool singleCpu;        // pin the process to one CPU core
    bool fakeStaticColors; // force Windows' 20 static colours in windowed mode
    int  fullscreenMode;   // 0 = stretch to window, 1 = change real display mode (32bpp)
    int  refreshMs;        // re-present the whole primary every N ms (0 = off)
    bool perf;             // log drawing timings once per second
    bool batch;            // collect screen updates and send them once per display refresh
    int  timerRes;         // request this Windows timer resolution in ms (0 = leave as is)
    bool exactTimers;      // deliver the game's window timers (>= 20 ms) on time
    bool clampView;        // keep the game's map view inside its map buffer
    bool fixNarrowMaps;    // let the map buffer scroll on maps narrower than the window
};

extern Config g_cfg;
extern char   g_gameDir[MAX_PATH];

void LogF(const char* fmt, ...);
void LoadConfig();
void InstallLocalCodecs();
