// SWAT 2 compatibility layer - software DirectDraw for 8-bit palettized games.
//
// Police Quest: SWAT 2 (1998) renders its tactical map through DirectDraw in
// DDSCL_NORMAL (windowed) mode and insists on an 8-bit (256 colour) desktop.
// Modern Windows has no real 8-bit modes; it emulates them through the
// "DWM8And16BitMitigation" shim, which is slow and has broken colours.
//
// This DLL replaces ddraw.dll for the game only. Every surface is an 8-bit
// DIB section held in system memory; blits are done in software, and whenever
// the game writes to the primary surface the affected area is converted with
// the current palette and drawn into the target window with GDI. The desktop
// can therefore stay at 32-bit colour.
#include "common.h"
#include <new>
#include <utility>
#include <mmsystem.h>
#include <vector>
#include <algorithm>

// ---------------------------------------------------------------------------
// Forward declarations
// ---------------------------------------------------------------------------
class DDraw;
class DDraw2;
class Surface;
class Palette;
class Clipper;

static CRITICAL_SECTION g_lock;
struct AutoLock { AutoLock() { EnterCriticalSection(&g_lock); } ~AutoLock() { LeaveCriticalSection(&g_lock); } };

static DDraw*   g_dd       = nullptr;  // the (single) DirectDraw object
static Surface* g_primary  = nullptr;  // the current primary surface
static void StartRefresh();
static void SyncWindowOrigin();
static void WatchWindow(HWND h);
static void CheckDumpKey();
static DWORD WINAPI DumpKeyThread(LPVOID);
static std::vector<Surface*> g_allSurfaces; // diagnostic dump
static Surface* g_largest = nullptr; // largest offscreen surface (diagnostic dump)
extern HWND g_viewHwnd;             // map window with a view limited to a small map
extern SIZE g_viewLimit;            // that view's size (0 = not limited)

static LONG g_diag = 0, g_diagBlt = 0; // limit noisy diagnostics
#define DIAG(...) do { if (g_diag < 3000) { g_diag++; LogF(__VA_ARGS__); } } while (0)
#define DIAGB(...) do { if (g_diagBlt < 60) { g_diagBlt++; LogF(__VA_ARGS__); } } while (0)

static const DWORD SURFACE_MAGIC = 0x53574132; // 'SWA2'

// Windows' 20 static system colours (what the real 8-bit desktop always showed
// in palette entries 0-9 and 246-255 for DDSCL_NORMAL applications).
static const PALETTEENTRY kStatic[20] = {
    {0x00,0x00,0x00,0},{0x80,0x00,0x00,0},{0x00,0x80,0x00,0},{0x80,0x80,0x00,0},
    {0x00,0x00,0x80,0},{0x80,0x00,0x80,0},{0x00,0x80,0x80,0},{0xC0,0xC0,0xC0,0},
    {0xC0,0xDC,0xC0,0},{0xA6,0xCA,0xF0,0},
    {0xFF,0xFB,0xF0,0},{0xA0,0xA0,0xA4,0},{0x80,0x80,0x80,0},{0xFF,0x00,0x00,0},
    {0x00,0xFF,0x00,0},{0xFF,0xFF,0x00,0},{0x00,0x00,0xFF,0},{0xFF,0x00,0xFF,0},
    {0x00,0xFF,0xFF,0},{0xFF,0xFF,0xFF,0},
};

// ---------------------------------------------------------------------------
// Palette
// ---------------------------------------------------------------------------
class Palette : public IDirectDrawPalette {
public:
    LONG         ref = 1;
    DWORD        caps = 0;
    PALETTEENTRY entries[256] = {};
    DWORD        version = 1;

    STDMETHOD(QueryInterface)(REFIID riid, LPVOID* ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDirectDrawPalette) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() override { return InterlockedIncrement(&ref); }
    STDMETHOD_(ULONG, Release)() override;
    STDMETHOD(GetCaps)(LPDWORD c) override { if (!c) return DDERR_INVALIDPARAMS; *c = caps; return DD_OK; }
    STDMETHOD(GetEntries)(DWORD, DWORD start, DWORD count, LPPALETTEENTRY e) override {
        if (!e || start + count > 256) return DDERR_INVALIDPARAMS;
        memcpy(e, entries + start, count * sizeof(PALETTEENTRY));
        return DD_OK;
    }
    STDMETHOD(Initialize)(LPDIRECTDRAW, DWORD, LPPALETTEENTRY) override { return DDERR_ALREADYINITIALIZED; }
    STDMETHOD(SetEntries)(DWORD, DWORD start, DWORD count, LPPALETTEENTRY e) override;
};

// ---------------------------------------------------------------------------
// Clipper
// ---------------------------------------------------------------------------
class Clipper : public IDirectDrawClipper {
public:
    LONG ref = 1;
    HWND hwnd = nullptr;

    STDMETHOD(QueryInterface)(REFIID riid, LPVOID* ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDirectDrawClipper) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() override { return InterlockedIncrement(&ref); }
    STDMETHOD_(ULONG, Release)() override {
        LONG r = InterlockedDecrement(&ref);
        if (r == 0) delete this;
        return r;
    }
    STDMETHOD(GetClipList)(LPRECT rect, LPRGNDATA data, LPDWORD size) override {
        if (!size) return DDERR_INVALIDPARAMS;
        RECT rc;
        if (hwnd) {
            GetClientRect(hwnd, &rc);
            MapWindowPoints(hwnd, nullptr, (POINT*)&rc, 2);
        } else {
            SetRect(&rc, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
        }
        if (rect) IntersectRect(&rc, &rc, rect);
        DWORD need = sizeof(RGNDATAHEADER) + sizeof(RECT);
        if (!data) { *size = need; return DD_OK; }
        if (*size < need) { *size = need; return DDERR_REGIONTOOSMALL; }
        data->rdh.dwSize = sizeof(RGNDATAHEADER);
        data->rdh.iType = RDH_RECTANGLES;
        data->rdh.nCount = 1;
        data->rdh.nRgnSize = sizeof(RECT);
        data->rdh.rcBound = rc;
        memcpy(data->Buffer, &rc, sizeof(RECT));
        return DD_OK;
    }
    STDMETHOD(GetHWnd)(HWND* h) override { if (!h) return DDERR_INVALIDPARAMS; *h = hwnd; return DD_OK; }
    STDMETHOD(Initialize)(LPDIRECTDRAW, DWORD) override { return DDERR_ALREADYINITIALIZED; }
    STDMETHOD(IsClipListChanged)(BOOL* b) override { if (b) *b = FALSE; return DD_OK; }
    STDMETHOD(SetClipList)(LPRGNDATA, DWORD) override { return DD_OK; }
    STDMETHOD(SetHWnd)(DWORD, HWND h) override {
        hwnd = h;
        LogF("Clipper::SetHWnd(%p)", h);
        if (h) { WatchWindow(h); WatchWindow(GetAncestor(h, GA_ROOT)); }
        return DD_OK;
    }
};

// ---------------------------------------------------------------------------
// DirectDraw object state
// ---------------------------------------------------------------------------
class DDraw : public IDirectDraw {
public:
    LONG    ref = 1;
    DDraw2* dd2 = nullptr;
    HWND    coopHwnd = nullptr;
    DWORD   coopFlags = 0;
    bool    exclusive = false;
    DWORD   modeW = 0, modeH = 0;  // emulated display mode (0 = desktop)
    bool    realModeChanged = false;

    DWORD ScreenW() const { return modeW ? modeW : (DWORD)GetSystemMetrics(SM_CXSCREEN); }
    DWORD ScreenH() const { return modeH ? modeH : (DWORD)GetSystemMetrics(SM_CYSCREEN); }

    STDMETHOD(QueryInterface)(REFIID riid, LPVOID* ppv) override;
    STDMETHOD_(ULONG, AddRef)() override { return InterlockedIncrement(&ref); }
    STDMETHOD_(ULONG, Release)() override;
    STDMETHOD(Compact)() override { return DD_OK; }
    STDMETHOD(CreateClipper)(DWORD, LPDIRECTDRAWCLIPPER* out, IUnknown*) override {
        if (!out) return DDERR_INVALIDPARAMS;
        *out = new Clipper();
        return DD_OK;
    }
    STDMETHOD(CreatePalette)(DWORD flags, LPPALETTEENTRY e, LPDIRECTDRAWPALETTE* out, IUnknown*) override;
    STDMETHOD(CreateSurface)(LPDDSURFACEDESC desc, LPDIRECTDRAWSURFACE* out, IUnknown*) override;
    STDMETHOD(DuplicateSurface)(LPDIRECTDRAWSURFACE, LPDIRECTDRAWSURFACE*) override { return DDERR_UNSUPPORTED; }
    STDMETHOD(EnumDisplayModes)(DWORD, LPDDSURFACEDESC, LPVOID ctx, LPDDENUMMODESCALLBACK cb) override;
    STDMETHOD(EnumSurfaces)(DWORD, LPDDSURFACEDESC, LPVOID, LPDDENUMSURFACESCALLBACK) override { return DDERR_UNSUPPORTED; }
    STDMETHOD(FlipToGDISurface)() override { return DD_OK; }
    STDMETHOD(GetCaps)(LPDDCAPS hw, LPDDCAPS hel) override;
    STDMETHOD(GetDisplayMode)(LPDDSURFACEDESC d) override;
    STDMETHOD(GetFourCCCodes)(LPDWORD n, LPDWORD) override { if (n) *n = 0; return DD_OK; }
    STDMETHOD(GetGDISurface)(LPDIRECTDRAWSURFACE* s) override;
    STDMETHOD(GetMonitorFrequency)(LPDWORD f) override { if (f) *f = 60; return DD_OK; }
    STDMETHOD(GetScanLine)(LPDWORD l) override { if (l) *l = 0; return DDERR_UNSUPPORTED; }
    STDMETHOD(GetVerticalBlankStatus)(LPBOOL b) override { if (b) *b = TRUE; return DD_OK; }
    STDMETHOD(Initialize)(GUID*) override { return DDERR_ALREADYINITIALIZED; }
    STDMETHOD(RestoreDisplayMode)() override;
    STDMETHOD(SetCooperativeLevel)(HWND h, DWORD flags) override;
    STDMETHOD(SetDisplayMode)(DWORD w, DWORD h, DWORD bpp) override;
    STDMETHOD(WaitForVerticalBlank)(DWORD, HANDLE) override { return DD_OK; }
};

// IDirectDraw2 shares all state with DDraw; only SetDisplayMode differs and
// GetAvailableVidMem is added.
class DDraw2 : public IDirectDraw2 {
public:
    DDraw* dd;
    explicit DDraw2(DDraw* d) : dd(d) {}
    STDMETHOD(QueryInterface)(REFIID riid, LPVOID* ppv) override { return dd->QueryInterface(riid, ppv); }
    STDMETHOD_(ULONG, AddRef)() override { return dd->AddRef(); }
    STDMETHOD_(ULONG, Release)() override { return dd->Release(); }
    STDMETHOD(Compact)() override { return dd->Compact(); }
    STDMETHOD(CreateClipper)(DWORD a, LPDIRECTDRAWCLIPPER* b, IUnknown* c) override { return dd->CreateClipper(a, b, c); }
    STDMETHOD(CreatePalette)(DWORD a, LPPALETTEENTRY b, LPDIRECTDRAWPALETTE* c, IUnknown* d) override { return dd->CreatePalette(a, b, c, d); }
    STDMETHOD(CreateSurface)(LPDDSURFACEDESC a, LPDIRECTDRAWSURFACE* b, IUnknown* c) override { return dd->CreateSurface(a, b, c); }
    STDMETHOD(DuplicateSurface)(LPDIRECTDRAWSURFACE a, LPDIRECTDRAWSURFACE* b) override { return dd->DuplicateSurface(a, b); }
    STDMETHOD(EnumDisplayModes)(DWORD a, LPDDSURFACEDESC b, LPVOID c, LPDDENUMMODESCALLBACK d) override { return dd->EnumDisplayModes(a, b, c, d); }
    STDMETHOD(EnumSurfaces)(DWORD a, LPDDSURFACEDESC b, LPVOID c, LPDDENUMSURFACESCALLBACK d) override { return dd->EnumSurfaces(a, b, c, d); }
    STDMETHOD(FlipToGDISurface)() override { return dd->FlipToGDISurface(); }
    STDMETHOD(GetCaps)(LPDDCAPS a, LPDDCAPS b) override { return dd->GetCaps(a, b); }
    STDMETHOD(GetDisplayMode)(LPDDSURFACEDESC a) override { return dd->GetDisplayMode(a); }
    STDMETHOD(GetFourCCCodes)(LPDWORD a, LPDWORD b) override { return dd->GetFourCCCodes(a, b); }
    STDMETHOD(GetGDISurface)(LPDIRECTDRAWSURFACE* a) override { return dd->GetGDISurface(a); }
    STDMETHOD(GetMonitorFrequency)(LPDWORD a) override { return dd->GetMonitorFrequency(a); }
    STDMETHOD(GetScanLine)(LPDWORD a) override { return dd->GetScanLine(a); }
    STDMETHOD(GetVerticalBlankStatus)(LPBOOL a) override { return dd->GetVerticalBlankStatus(a); }
    STDMETHOD(Initialize)(GUID* a) override { return dd->Initialize(a); }
    STDMETHOD(RestoreDisplayMode)() override { return dd->RestoreDisplayMode(); }
    STDMETHOD(SetCooperativeLevel)(HWND a, DWORD b) override { return dd->SetCooperativeLevel(a, b); }
    STDMETHOD(SetDisplayMode)(DWORD w, DWORD h, DWORD bpp, DWORD, DWORD) override { return dd->SetDisplayMode(w, h, bpp); }
    STDMETHOD(WaitForVerticalBlank)(DWORD a, HANDLE b) override { return dd->WaitForVerticalBlank(a, b); }
    STDMETHOD(GetAvailableVidMem)(LPDDSCAPS, LPDWORD total, LPDWORD freeMem) override {
        if (total) *total = 256u << 20;
        if (freeMem) *freeMem = 256u << 20;
        return DD_OK;
    }
};

// ---------------------------------------------------------------------------
// Surface: an 8-bit top-down DIB section.
// Implements IDirectDrawSurface3, whose vtable is a superset of v1/v2.
// ---------------------------------------------------------------------------
class Surface : public IDirectDrawSurface3 {
public:
    DWORD    magic = SURFACE_MAGIC;
    LONG     ref = 1;
    DWORD    caps = 0;
    int      width = 0, height = 0, pitch = 0;
    BYTE*    bits = nullptr;
    HBITMAP  dib = nullptr;
    HBITMAP  oldBmp = nullptr;
    HDC      memDC = nullptr;
    DWORD    dcPalVersion = 0;
    bool     dcOut = false;
    bool     hasSrcKey = false;
    DDCOLORKEY srcKey = {};
    bool     hasDestKey = false;
    DDCOLORKEY destKey = {};
    Palette* palette = nullptr;
    Clipper* clipper = nullptr;
    Surface* backBuffer = nullptr;   // attached back buffer (flipping chains)
    bool     isPrimary = false;
    RECT     lockRect = {};
    RECT     drawn = {};     // primary: area the game has drawn (screen coords)
    bool     locked = false;

    bool Create(int w, int h);
    ~Surface();

    void Present(const RECT* r);            // primary only: push area to the screen
    void PresentAll();
    bool GetClipRect(RECT* out);            // primary only: visible target area in surface coords
    void SyncDCPalette();
    void Update(const RECT& r);             // primary: the game changed this area
    void BlitToWindow(HDC dc, HWND hwnd, const RECT& area);

    STDMETHOD(QueryInterface)(REFIID riid, LPVOID* ppv) override;
    STDMETHOD_(ULONG, AddRef)() override { return InterlockedIncrement(&ref); }
    STDMETHOD_(ULONG, Release)() override;
    STDMETHOD(AddAttachedSurface)(LPDIRECTDRAWSURFACE3 s) override;
    STDMETHOD(AddOverlayDirtyRect)(LPRECT) override { return DDERR_UNSUPPORTED; }
    STDMETHOD(Blt)(LPRECT dst, LPDIRECTDRAWSURFACE3 src, LPRECT srcRect, DWORD flags, LPDDBLTFX fx) override;
    STDMETHOD(BltBatch)(LPDDBLTBATCH, DWORD, DWORD) override { return DDERR_UNSUPPORTED; }
    STDMETHOD(BltFast)(DWORD x, DWORD y, LPDIRECTDRAWSURFACE3 src, LPRECT srcRect, DWORD flags) override;
    STDMETHOD(DeleteAttachedSurface)(DWORD, LPDIRECTDRAWSURFACE3 s) override;
    STDMETHOD(EnumAttachedSurfaces)(LPVOID ctx, LPDDENUMSURFACESCALLBACK cb) override;
    STDMETHOD(EnumOverlayZOrders)(DWORD, LPVOID, LPDDENUMSURFACESCALLBACK) override { return DDERR_UNSUPPORTED; }
    STDMETHOD(Flip)(LPDIRECTDRAWSURFACE3, DWORD) override;
    STDMETHOD(GetAttachedSurface)(LPDDSCAPS c, LPDIRECTDRAWSURFACE3* out) override;
    STDMETHOD(GetBltStatus)(DWORD) override { return DD_OK; }
    STDMETHOD(GetCaps)(LPDDSCAPS c) override { if (!c) return DDERR_INVALIDPARAMS; c->dwCaps = caps; return DD_OK; }
    STDMETHOD(GetClipper)(LPDIRECTDRAWCLIPPER* c) override {
        if (!c) return DDERR_INVALIDPARAMS;
        if (!clipper) { *c = nullptr; return DDERR_NOCLIPPERATTACHED; }
        clipper->AddRef(); *c = clipper; return DD_OK;
    }
    STDMETHOD(GetColorKey)(DWORD flags, LPDDCOLORKEY k) override {
        if (!k) return DDERR_INVALIDPARAMS;
        if (flags & DDCKEY_SRCBLT) { if (!hasSrcKey) return DDERR_NOCOLORKEY; *k = srcKey; return DD_OK; }
        if (flags & DDCKEY_DESTBLT) { if (!hasDestKey) return DDERR_NOCOLORKEY; *k = destKey; return DD_OK; }
        return DDERR_UNSUPPORTED;
    }
    STDMETHOD(GetDC)(HDC* out) override;
    STDMETHOD(GetFlipStatus)(DWORD) override { return DD_OK; }
    STDMETHOD(GetOverlayPosition)(LPLONG, LPLONG) override { return DDERR_NOTAOVERLAYSURFACE; }
    STDMETHOD(GetPalette)(LPDIRECTDRAWPALETTE* p) override {
        if (!p) return DDERR_INVALIDPARAMS;
        if (!palette) { *p = nullptr; return DDERR_NOPALETTEATTACHED; }
        palette->AddRef(); *p = palette; return DD_OK;
    }
    STDMETHOD(GetPixelFormat)(LPDDPIXELFORMAT pf) override;
    STDMETHOD(GetSurfaceDesc)(LPDDSURFACEDESC d) override;
    STDMETHOD(Initialize)(LPDIRECTDRAW, LPDDSURFACEDESC) override { return DDERR_ALREADYINITIALIZED; }
    STDMETHOD(IsLost)() override { return DD_OK; }
    STDMETHOD(Lock)(LPRECT r, LPDDSURFACEDESC d, DWORD flags, HANDLE) override;
    STDMETHOD(ReleaseDC)(HDC dc) override;
    STDMETHOD(Restore)() override { return DD_OK; }
    STDMETHOD(SetClipper)(LPDIRECTDRAWCLIPPER c) override {
        Clipper* nc = static_cast<Clipper*>(c);
        if (nc) nc->AddRef();
        if (clipper) clipper->Release();
        clipper = nc;
        // The game's own screen surface is the one it attaches a clipper to
        // (movie playback creates extra primaries without one).
        if (isPrimary && nc && g_primary != this) { LogF("Primary %p: clipper attached, tracking it as the game screen", this); g_primary = this; }
        return DD_OK;
    }
    STDMETHOD(SetColorKey)(DWORD flags, LPDDCOLORKEY k) override {
        // Like DirectDraw, the high value only counts with DDCKEY_COLORSPACE;
        // otherwise it may be uninitialised and must be ignored.
        DDCOLORKEY key = {};
        if (k) { key = *k; if (!(flags & DDCKEY_COLORSPACE)) key.dwColorSpaceHighValue = key.dwColorSpaceLowValue; }
        static LONG n = 0;
        if (k && n++ < 60) LogF("SetColorKey(%p %dx%d, flags=%08lX, lo=%08lX hi=%08lX)", this, width, height, flags, k->dwColorSpaceLowValue, k->dwColorSpaceHighValue);
        if (flags & DDCKEY_SRCBLT) { hasSrcKey = k != nullptr; if (k) srcKey = key; }
        if (flags & DDCKEY_DESTBLT) { hasDestKey = k != nullptr; if (k) destKey = key; }
        return DD_OK;
    }
    STDMETHOD(SetOverlayPosition)(LONG, LONG) override { return DDERR_NOTAOVERLAYSURFACE; }
    STDMETHOD(SetPalette)(LPDIRECTDRAWPALETTE p) override;
    STDMETHOD(Unlock)(LPVOID) override;
    STDMETHOD(UpdateOverlay)(LPRECT, LPDIRECTDRAWSURFACE3, LPRECT, DWORD, LPDDOVERLAYFX) override { return DDERR_NOTAOVERLAYSURFACE; }
    STDMETHOD(UpdateOverlayDisplay)(DWORD) override { return DDERR_NOTAOVERLAYSURFACE; }
    STDMETHOD(UpdateOverlayZOrder)(DWORD, LPDIRECTDRAWSURFACE3) override { return DDERR_NOTAOVERLAYSURFACE; }
    STDMETHOD(GetDDInterface)(LPVOID* p) override { if (!p) return DDERR_INVALIDPARAMS; g_dd->AddRef(); *p = g_dd; return DD_OK; }
    STDMETHOD(PageLock)(DWORD) override { return DD_OK; }
    STDMETHOD(PageUnlock)(DWORD) override { return DD_OK; }
    STDMETHOD(SetSurfaceDesc)(LPDDSURFACEDESC, DWORD) override { return DDERR_UNSUPPORTED; }
};

static Surface* AsSurface(void* p)
{
    Surface* s = static_cast<Surface*>(reinterpret_cast<IDirectDrawSurface3*>(p));
    return (s && s->magic == SURFACE_MAGIC) ? s : nullptr;
}

// ---------------------------------------------------------------------------
// Presentation helpers
// ---------------------------------------------------------------------------
struct BMI256 { BITMAPINFOHEADER h; RGBQUAD c[256]; };

// Colour table used for presentation and for GDI access to surfaces.
// ---------------------------------------------------------------------------
// GDI palette tracking
//
// SWAT 2 never attaches a DirectDraw palette to its primary surface. On a real
// 256-colour desktop the colours came from the GDI palette the game realizes
// on its windows (that palette *is* the hardware palette DirectDraw shows).
// Hook RealizePalette / SetPaletteEntries / AnimatePalette in the game's
// modules and use the last realized logical palette as the screen palette.
// ---------------------------------------------------------------------------
static PALETTEENTRY g_gdiPal[256];
static bool         g_haveGdiPal = false;
static HPALETTE     g_gdiPalHandle = nullptr;
static DWORD        g_gdiPalVersion = 0;

static void CaptureGdiPalette(HPALETTE hp);

static void BuildColorTable(RGBQUAD out[256])
{
    Palette* p = g_primary ? g_primary->palette : nullptr;
    for (int i = 0; i < 256; i++) {
        PALETTEENTRY e = p ? p->entries[i]
                       : g_haveGdiPal ? g_gdiPal[i]
                       : PALETTEENTRY{ (BYTE)i, (BYTE)i, (BYTE)i, 0 };
        out[i].rgbRed = e.peRed; out[i].rgbGreen = e.peGreen; out[i].rgbBlue = e.peBlue; out[i].rgbReserved = 0;
    }
    bool windowed = !(g_dd && g_dd->exclusive);
    if (windowed && g_cfg.fakeStaticColors) {
        for (int i = 0; i < 10; i++) {
            const PALETTEENTRY& a = kStatic[i];
            const PALETTEENTRY& b = kStatic[10 + i];
            out[i]       = RGBQUAD{ a.peBlue, a.peGreen, a.peRed, 0 };
            out[246 + i] = RGBQUAD{ b.peBlue, b.peGreen, b.peRed, 0 };
        }
    }
}

static DWORD PaletteVersion()
{
    return ((g_primary && g_primary->palette) ? g_primary->palette->version : 0) + (g_gdiPalVersion << 16);
}

bool Surface::GetClipRect(RECT* out)
{
    RECT bounds = { 0, 0, width, height };
    if (g_dd && g_dd->exclusive) { *out = bounds; return true; }
    if (clipper && clipper->hwnd) {
        if (!IsWindow(clipper->hwnd) || IsIconic(clipper->hwnd)) return false;
        RECT rc;
        GetClientRect(clipper->hwnd, &rc);
        MapWindowPoints(clipper->hwnd, nullptr, (POINT*)&rc, 2);
        return IntersectRect(out, &rc, &bounds) != FALSE;
    }
    *out = bounds;
    return true;
}

// ---------------------------------------------------------------------------
// Window moves
//
// The primary holds the "screen" in desktop coordinates. On a real desktop,
// moving a window moves its pixels with it, so the game never redraws after
// a move. Emulate that: when the clipper window's client area has moved,
// shift its saved contents in the primary by the same amount.
// ---------------------------------------------------------------------------
static HWND g_originHwnd = nullptr;
static RECT g_originRect = {};  // last known client rect in screen coordinates

static void SyncWindowOrigin()
{
    Surface* p = g_primary;
    if (!p || (g_dd && g_dd->exclusive) || !p->clipper || !p->clipper->hwnd) return;
    HWND h = p->clipper->hwnd;
    if (!IsWindow(h) || IsIconic(h)) return;
    RECT rc;
    GetClientRect(h, &rc);
    MapWindowPoints(h, nullptr, (POINT*)&rc, 2);
    if (h != g_originHwnd) { g_originHwnd = h; g_originRect = rc; return; }
    int dx = rc.left - g_originRect.left, dy = rc.top - g_originRect.top;
    RECT old = g_originRect;
    g_originRect = rc;
    if (dx == 0 && dy == 0) return;

    // Move the old client area's pixels to the new position.
    RECT bounds = { 0, 0, p->width, p->height };
    RECT srcR;
    if (!IntersectRect(&srcR, &old, &bounds)) return;
    RECT dstR = srcR;
    OffsetRect(&dstR, dx, dy);
    RECT clipped;
    if (!IntersectRect(&clipped, &dstR, &bounds)) return;
    srcR.left += clipped.left - dstR.left;  srcR.top += clipped.top - dstR.top;
    srcR.right -= dstR.right - clipped.right; srcR.bottom -= dstR.bottom - clipped.bottom;
    int w = clipped.right - clipped.left, hgt = clipped.bottom - clipped.top;
    if (w <= 0 || hgt <= 0) return;
    BYTE* tmp = new (std::nothrow) BYTE[(size_t)w * hgt];
    if (!tmp) return;
    for (int y = 0; y < hgt; y++)
        memcpy(tmp + (size_t)y * w, p->bits + (size_t)(srcR.top + y) * p->pitch + srcR.left, w);
    for (int y = 0; y < hgt; y++)
        memcpy(p->bits + (size_t)(clipped.top + y) * p->pitch + clipped.left, tmp + (size_t)y * w, w);
    delete[] tmp;
    OffsetRect(&p->drawn, dx, dy);
    LogF("window moved by (%d,%d): shifted saved screen contents", dx, dy);
}

// ---------------------------------------------------------------------------
// Performance counters (perf=1 in ddraw.ini): one log line per second.
// ---------------------------------------------------------------------------
static double g_qpcMs = 0;
static inline double NowMs()
{
    LARGE_INTEGER c;
    if (g_qpcMs == 0) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpcMs = 1000.0 / f.QuadPart; }
    QueryPerformanceCounter(&c);
    return c.QuadPart * g_qpcMs;
}
struct PerfStats { LONG blts, primBlts, presents; double bltMs, presentMs; long long presentPx; double start; };
static PerfStats g_perf = {};
static thread_local int g_inBlt = 0; // Present inside Blt: count its time once
// Game timers (perf=1): SetTimer requests and WM_TIMER deliveries per second.
struct TimerStat { UINT_PTR id; UINT ms; LONG count; };
static TimerStat g_timers[24];
static void NoteTimerSet(UINT_PTR id, UINT ms)
{
    for (auto& t : g_timers) if (t.ms && t.id == id) { t.ms = ms; return; }
    for (auto& t : g_timers) if (!t.ms) { t.id = id; t.ms = ms ? ms : 1; LogF("game timer %Ix every %u ms", id, ms); return; }
}
static void NoteTimerFired(UINT_PTR id)
{
    for (auto& t : g_timers) if (t.ms && t.id == id) { InterlockedIncrement(&t.count); return; }
}

static void PerfTick()
{
    double t = NowMs();
    if (g_perf.start == 0) { g_perf.start = t; return; }
    if (t - g_perf.start < 1000) return;
    LogF("perf: %ld blts (%ld to screen) %.1f ms | %ld screen updates %.1f ms, %lld kpixels | %.0f%% of the second in ddraw",
         g_perf.blts, g_perf.primBlts, g_perf.bltMs, g_perf.presents, g_perf.presentMs, g_perf.presentPx / 1000,
         (g_perf.bltMs + g_perf.presentMs) * 100.0 / (t - g_perf.start));
    char buf[512]; int n = 0;
    for (auto& tm : g_timers) {
        if (!tm.ms) continue;
        LONG c = InterlockedExchange(&tm.count, 0);
        int avg = c ? (int)((t - g_perf.start) / c + 0.5) : 0;
        if (n < 440) n += wsprintfA(buf + n, " %Ix:%ums->%ld/s(%dms)", tm.id, tm.ms, c, avg);
    }
    if (n) LogF("perf: timers (id:requested->delivered/s(avg ms)):%s", buf);
    g_perf = {};
    g_perf.start = t;
}

// ---------------------------------------------------------------------------
// Front buffer: the 8-bit screen converted to 32-bit pixels with a lookup
// table, so updates reach the window as a plain 32-bit BitBlt (the fastest
// GDI path) instead of a palette conversion inside StretchDIBits.
// ---------------------------------------------------------------------------
static HBITMAP g_frontBmp = nullptr;
static HDC     g_frontDC = nullptr;
static DWORD*  g_frontBits = nullptr;
static int     g_frontW = 0, g_frontH = 0;
static DWORD   g_lut[256];
static DWORD   g_lutKey = 0xFFFFFFFF;

static bool EnsureFront(int w, int h)
{
    if (g_frontBmp && g_frontW >= w && g_frontH >= h) return true;
    if (g_frontDC) { DeleteDC(g_frontDC); g_frontDC = nullptr; }
    if (g_frontBmp) { DeleteObject(g_frontBmp); g_frontBmp = nullptr; }
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* p = nullptr;
    g_frontBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
    if (!g_frontBmp) return false;
    g_frontDC = CreateCompatibleDC(nullptr);
    SelectObject(g_frontDC, g_frontBmp);
    g_frontBits = (DWORD*)p; g_frontW = w; g_frontH = h;
    return true;
}

static void UpdateLut()
{
    DWORD key = PaletteVersion() ^ (g_cfg.fakeStaticColors ? 0x40000000u : 0) ^ (g_dd && g_dd->exclusive ? 0x80000000u : 0);
    if (key == g_lutKey) return;
    RGBQUAD t[256];
    BuildColorTable(t);
    for (int i = 0; i < 256; i++) g_lut[i] = ((DWORD)t[i].rgbRed << 16) | ((DWORD)t[i].rgbGreen << 8) | t[i].rgbBlue;
    g_lutKey = key;
}

void Surface::Present(const RECT* r)
{
    double perfStart = g_cfg.perf ? NowMs() : 0;
    struct PerfScope { double s; ~PerfScope() { if (s) { double d = NowMs() - s; g_perf.presents++; g_perf.presentMs += d; if (g_inBlt) g_perf.bltMs -= d; } } } perfScope{ perfStart };
    if (!isPrimary) return;
    SyncWindowOrigin();
    RECT area = r ? *r : RECT{ 0, 0, width, height };
    RECT clip;
    if (!GetClipRect(&clip) || !IntersectRect(&area, &area, &clip)) { DIAGB("Present %p: nothing visible", this); return; }

    BMI256 bmi = {};
    bmi.h.biSize = sizeof(BITMAPINFOHEADER);
    bmi.h.biWidth = width;
    bmi.h.biHeight = -height;
    bmi.h.biPlanes = 1;
    bmi.h.biBitCount = 8;
    bmi.h.biCompression = BI_RGB;
    bmi.h.biClrUsed = 256;
    BuildColorTable(bmi.c);

    if (g_dd && g_dd->exclusive && g_dd->coopHwnd) {
        // Fullscreen: scale the whole emulated mode onto the window's client area.
        HWND hwnd = g_dd->coopHwnd;
        RECT cr;
        GetClientRect(hwnd, &cr);
        HDC dc = ::GetDC(hwnd);
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchDIBits(dc, 0, 0, cr.right, cr.bottom, 0, 0, width, height, bits,
                      (BITMAPINFO*)&bmi, DIB_RGB_COLORS, SRCCOPY);
        ::ReleaseDC(hwnd, dc);
        return;
    }

    // Only ever draw into the game's own window. Without a clipper window a
    // real 8-bit primary would be the whole desktop; drawing that onto a
    // modern composited desktop paints over every other application.
    HWND hwnd = (clipper && clipper->hwnd) ? clipper->hwnd : nullptr;
    if (!hwnd || !IsWindowVisible(hwnd)) return;
    HDC dc = GetDCEx(hwnd, nullptr, DCX_CACHE | DCX_CLIPSIBLINGS | DCX_CLIPCHILDREN);
    if (!dc) return;
    BlitToWindow(dc, hwnd, area);
    ::ReleaseDC(hwnd, dc);
}

// Convert one area of the 8-bit screen and copy it into the window.
void Surface::BlitToWindow(HDC dc, HWND hwnd, const RECT& area)
{
    POINT dst = { area.left, area.top };
    ScreenToClient(hwnd, &dst);
    int w = area.right - area.left, h = area.bottom - area.top;
    if (w <= 0 || h <= 0) return;
    if (g_cfg.perf) g_perf.presentPx += (long long)w * h;
    if (EnsureFront(width, height)) {
        UpdateLut();
        GdiFlush();
        for (int y = area.top; y < area.bottom; y++) {
            const BYTE* srow = bits + (size_t)y * pitch + area.left;
            DWORD* drow = g_frontBits + (size_t)y * g_frontW + area.left;
            for (int x = 0; x < w; x++) drow[x] = g_lut[srow[x]];
        }
        BitBlt(dc, dst.x, dst.y, w, h, g_frontDC, area.left, area.top, SRCCOPY);
        return;
    }
    // Fallback (no memory for the front buffer).
    // Describe only the rows being sent: a bitmap that starts at row
    // area.top and is exactly h rows tall. With a top-down DIB and a source
    // rectangle that does not span the whole height, GDI may count the
    // source Y from the bottom, which put tile updates at the wrong place.
    BMI256 bmi = {};
    bmi.h.biSize = sizeof(BITMAPINFOHEADER);
    bmi.h.biWidth = width;
    bmi.h.biHeight = -h;
    bmi.h.biPlanes = 1;
    bmi.h.biBitCount = 8;
    bmi.h.biCompression = BI_RGB;
    bmi.h.biClrUsed = 256;
    BuildColorTable(bmi.c);
    StretchDIBits(dc, dst.x, dst.y, w, h, area.left, 0, w, h, bits + (size_t)area.top * pitch,
                  (BITMAPINFO*)&bmi, DIB_RGB_COLORS, SRCCOPY);
}

// ---------------------------------------------------------------------------
// Batched screen updates (batch_updates=1, the default)
//
// The game sends thousands of tiny tile updates per second. Instead of one
// window copy each, mark 32x32 cells of the screen as changed; a helper
// thread sends the changed cells to the game window once per display refresh,
// merged into a few rectangles. It only ever draws into the game window and
// does nothing when nothing changed.
// ---------------------------------------------------------------------------
static const int kCell = 32;
static std::vector<BYTE> g_dirty;
static int  g_dirtyCols = 0, g_dirtyRows = 0;
static bool g_anyDirty = false;
static HANDLE g_flushThread = nullptr;
static void FlushDirty();

static DWORD WINAPI FlushThread(LPVOID)
{
    typedef HRESULT (WINAPI* DwmFlushFn)();
    HMODULE dwm = LoadLibraryA("dwmapi.dll");
    DwmFlushFn dwmFlush = dwm ? (DwmFlushFn)GetProcAddress(dwm, "DwmFlush") : nullptr;
    for (;;) {
        double t = NowMs();
        // Wait for the next desktop composition (display refresh); fall back
        // to a short sleep if that is unavailable or returns at once.
        if (!dwmFlush || FAILED(dwmFlush()) || NowMs() - t < 2) Sleep(5);
        FlushDirty();
    }
}

void Surface::Update(const RECT& r)
{
    if (!g_cfg.batch || (g_dd && g_dd->exclusive)) { Present(&r); return; }
    int cols = (width + kCell - 1) / kCell, rows = (height + kCell - 1) / kCell;
    if (cols != g_dirtyCols || rows != g_dirtyRows) {
        g_dirty.assign((size_t)cols * rows, 0);
        g_dirtyCols = cols; g_dirtyRows = rows;
    }
    RECT a = r, bounds = { 0, 0, width, height };
    if (!IntersectRect(&a, &a, &bounds)) return;
    for (int cy = a.top / kCell; cy <= (a.bottom - 1) / kCell; cy++)
        memset(&g_dirty[(size_t)cy * cols + a.left / kCell], 1, (a.right - 1) / kCell - a.left / kCell + 1);
    g_anyDirty = true;
    if (!g_flushThread) g_flushThread = CreateThread(nullptr, 0, FlushThread, nullptr, 0, nullptr);
}

static void FlushDirty()
{
    AutoLock l;
    Surface* p = g_primary;
    if (!g_anyDirty || !p || p->locked || p->dcOut) return;
    if (g_dirtyCols != (p->width + kCell - 1) / kCell || g_dirtyRows != (p->height + kCell - 1) / kCell) return;
    double perfStart = g_cfg.perf ? NowMs() : 0;
    HWND hwnd = (p->clipper && p->clipper->hwnd) ? p->clipper->hwnd : nullptr;
    RECT clip;
    if (hwnd && IsWindowVisible(hwnd)) {
        SyncWindowOrigin();
        if (p->GetClipRect(&clip)) {
            HDC dc = GetDCEx(hwnd, nullptr, DCX_CACHE | DCX_CLIPSIBLINGS | DCX_CLIPCHILDREN);
            if (dc) {
                // Merge each row's runs of changed cells, and extend a run
                // downwards while the next row has the same run.
                struct Run { int c0, c1, r0, r1; };
                std::vector<Run> open, done;
                for (int cy = 0; cy <= g_dirtyRows; cy++) {
                    std::vector<Run> next;
                    if (cy < g_dirtyRows) {
                        const BYTE* row = &g_dirty[(size_t)cy * g_dirtyCols];
                        for (int c = 0; c < g_dirtyCols;) {
                            if (!row[c]) { c++; continue; }
                            int c0 = c;
                            while (c < g_dirtyCols && row[c]) c++;
                            Run run = { c0, c, cy, cy + 1 };
                            for (auto it = open.begin(); it != open.end(); ++it)
                                if (it->c0 == c0 && it->c1 == c) { run.r0 = it->r0; open.erase(it); break; }
                            next.push_back(run);
                        }
                    }
                    done.insert(done.end(), open.begin(), open.end());
                    open.swap(next);
                }
                for (const Run& run : done) {
                    RECT a = { run.c0 * kCell, run.r0 * kCell, run.c1 * kCell, run.r1 * kCell };
                    if (IntersectRect(&a, &a, &clip)) p->BlitToWindow(dc, hwnd, a);
                    if (g_cfg.perf) g_perf.presents++;
                }
                ::ReleaseDC(hwnd, dc);
            }
        }
    }
    std::fill(g_dirty.begin(), g_dirty.end(), (BYTE)0);
    g_anyDirty = false;
    if (perfStart) g_perf.presentMs += NowMs() - perfStart;
}

// Redraw everything the game has drawn - but not other parts of the window
// (e.g. under the dialog bar), where the emulated screen holds nothing
// meaningful and would paint over the game's own controls.
void Surface::PresentAll()
{
    if (!isPrimary) return;
    if (g_dd && g_dd->exclusive) { Present(nullptr); return; }
    if (IsRectEmpty(&drawn)) return;
    RECT r = drawn;
    Present(&r);
}

// ---------------------------------------------------------------------------
// Palette implementation
// ---------------------------------------------------------------------------
ULONG Palette::Release()
{
    LONG r = InterlockedDecrement(&ref);
    if (r == 0) delete this;
    return r;
}

HRESULT Palette::SetEntries(DWORD, DWORD start, DWORD count, LPPALETTEENTRY e)
{
    if (!e || start + count > 256) return DDERR_INVALIDPARAMS;
    AutoLock l;
    memcpy(entries + start, e, count * sizeof(PALETTEENTRY));
    version++;
    DIAG("Palette::SetEntries(%p, %lu..%lu) primary=%d", this, start, start + count, g_primary && g_primary->palette == this);
    if (g_primary && g_primary->palette == this) g_primary->PresentAll();
    return DD_OK;
}

// ---------------------------------------------------------------------------
// Surface implementation
// ---------------------------------------------------------------------------
bool Surface::Create(int w, int h)
{
    width = w; height = h;
    pitch = (w + 3) & ~3;
    BMI256 bmi = {};
    bmi.h.biSize = sizeof(BITMAPINFOHEADER);
    bmi.h.biWidth = w;
    bmi.h.biHeight = -h;
    bmi.h.biPlanes = 1;
    bmi.h.biBitCount = 8;
    bmi.h.biCompression = BI_RGB;
    bmi.h.biClrUsed = 256;
    BuildColorTable(bmi.c);
    void* p = nullptr;
    dib = CreateDIBSection(nullptr, (BITMAPINFO*)&bmi, DIB_RGB_COLORS, &p, nullptr, 0);
    if (!dib) return false;
    bits = (BYTE*)p;
    memset(bits, 0, (size_t)pitch * h);
    return true;
}

Surface::~Surface()
{
    if (memDC) { SelectObject(memDC, oldBmp); DeleteDC(memDC); }
    if (dib) DeleteObject(dib);
    if (palette) palette->Release();
    if (clipper) clipper->Release();
    if (backBuffer) backBuffer->Release();
    if (g_primary == this) {
        g_primary = nullptr;
        for (Surface* o : g_allSurfaces)
            if (o != this && o->isPrimary && (!g_primary || (o->clipper && !g_primary->clipper))) g_primary = o;
    }
    if (g_largest == this) g_largest = nullptr;
    g_allSurfaces.erase(std::remove(g_allSurfaces.begin(), g_allSurfaces.end(), this), g_allSurfaces.end());
    magic = 0;
}

HRESULT Surface::QueryInterface(REFIID riid, LPVOID* ppv)
{
    if (riid == IID_IUnknown || riid == IID_IDirectDrawSurface || riid == IID_IDirectDrawSurface2 ||
        riid == IID_IDirectDrawSurface3) {
        *ppv = this; AddRef(); return S_OK;
    }
    LogF("Surface::QueryInterface: unsupported interface {%08lX-...}", riid.Data1);
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG Surface::Release()
{
    LONG r = InterlockedDecrement(&ref);
    if (r == 0) { AutoLock l; delete this; }
    return r;
}

HRESULT Surface::AddAttachedSurface(LPDIRECTDRAWSURFACE3 s)
{
    Surface* o = AsSurface(s);
    if (!o) return DDERR_INVALIDPARAMS;
    o->AddRef();
    if (backBuffer) backBuffer->Release();
    backBuffer = o;
    return DD_OK;
}

HRESULT Surface::DeleteAttachedSurface(DWORD, LPDIRECTDRAWSURFACE3 s)
{
    Surface* o = AsSurface(s);
    if (o && o == backBuffer) { backBuffer->Release(); backBuffer = nullptr; return DD_OK; }
    return DDERR_SURFACENOTATTACHED;
}

HRESULT Surface::EnumAttachedSurfaces(LPVOID ctx, LPDDENUMSURFACESCALLBACK cb)
{
    if (!cb) return DDERR_INVALIDPARAMS;
    if (backBuffer) {
        DDSURFACEDESC d = {}; d.dwSize = sizeof(d);
        backBuffer->GetSurfaceDesc(&d);
        backBuffer->AddRef();
        cb((LPDIRECTDRAWSURFACE)static_cast<IDirectDrawSurface3*>(backBuffer), &d, ctx);
    }
    return DD_OK;
}

HRESULT Surface::GetAttachedSurface(LPDDSCAPS c, LPDIRECTDRAWSURFACE3* out)
{
    if (!out) return DDERR_INVALIDPARAMS;
    if (!backBuffer) return DDERR_NOTFOUND;
    backBuffer->AddRef();
    *out = backBuffer;
    return DD_OK;
}

HRESULT Surface::Flip(LPDIRECTDRAWSURFACE3, DWORD)
{
    if (!isPrimary || !backBuffer) return DDERR_NOTFLIPPABLE;
    AutoLock l;
    // Swap the pixel storage so the back buffer keeps behaving like a page.
    std::swap(bits, backBuffer->bits);
    std::swap(dib, backBuffer->dib);
    std::swap(memDC, backBuffer->memDC);
    std::swap(oldBmp, backBuffer->oldBmp);
    std::swap(dcPalVersion, backBuffer->dcPalVersion);
    PresentAll();
    return DD_OK;
}

HRESULT Surface::GetPixelFormat(LPDDPIXELFORMAT pf)
{
    if (!pf) return DDERR_INVALIDPARAMS;
    memset(pf, 0, sizeof(*pf));
    pf->dwSize = sizeof(DDPIXELFORMAT);
    pf->dwFlags = DDPF_RGB | DDPF_PALETTEINDEXED8;
    pf->dwRGBBitCount = 8;
    return DD_OK;
}

HRESULT Surface::GetSurfaceDesc(LPDDSURFACEDESC d)
{
    if (!d) return DDERR_INVALIDPARAMS;
    DWORD size = d->dwSize ? d->dwSize : sizeof(DDSURFACEDESC);
    if (size > sizeof(DDSURFACEDESC)) size = sizeof(DDSURFACEDESC);
    memset(d, 0, size);
    d->dwSize = size;
    d->dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT;
    d->dwWidth = width;
    d->dwHeight = height;
    d->lPitch = pitch;
    d->ddsCaps.dwCaps = caps;
    GetPixelFormat(&d->ddpfPixelFormat);
    if (hasSrcKey) { d->dwFlags |= DDSD_CKSRCBLT; d->ddckCKSrcBlt = srcKey; }
    if (hasDestKey) { d->dwFlags |= DDSD_CKDESTBLT; d->ddckCKDestBlt = destKey; }
    if (backBuffer) { d->dwFlags |= DDSD_BACKBUFFERCOUNT; d->dwBackBufferCount = 1; }
    return DD_OK;
}

HRESULT Surface::Lock(LPRECT r, LPDDSURFACEDESC d, DWORD, HANDLE)
{
    if (!d) return DDERR_INVALIDPARAMS;
    EnterCriticalSection(&g_lock);
    if (isPrimary) SyncWindowOrigin();
    RECT full = { 0, 0, width, height };
    RECT lr = r ? *r : full;
    if (!IntersectRect(&lr, &lr, &full)) { LeaveCriticalSection(&g_lock); return DDERR_INVALIDRECT; }
    GetSurfaceDesc(d);
    d->dwFlags |= DDSD_LPSURFACE;
    d->lpSurface = bits + (size_t)lr.top * pitch + lr.left;
    lockRect = lr;
    locked = true;
    if (this == g_largest) { static LONG n = 0; if (n++ < 50) LogF("MapBuf Lock (%ld,%ld)-(%ld,%ld)", lr.left, lr.top, lr.right, lr.bottom); }
    if (isPrimary) DIAG("Primary %p Lock (%ld,%ld)-(%ld,%ld)", this, lr.left, lr.top, lr.right, lr.bottom);
    if (memDC) GdiFlush();
    LeaveCriticalSection(&g_lock);
    return DD_OK;
}

HRESULT Surface::Unlock(LPVOID)
{
    AutoLock l;
    if (locked && isPrimary) { UnionRect(&drawn, &drawn, &lockRect); Update(lockRect); }
    locked = false;
    return DD_OK;
}

void Surface::SyncDCPalette()
{
    DWORD v = PaletteVersion() + (g_dd && g_dd->exclusive ? 0x80000000u : 0);
    if (dcPalVersion == v) return;
    RGBQUAD table[256];
    BuildColorTable(table);
    if (palette && !isPrimary) {
        for (int i = 0; i < 256; i++)
            table[i] = RGBQUAD{ palette->entries[i].peBlue, palette->entries[i].peGreen, palette->entries[i].peRed, 0 };
    }
    SetDIBColorTable(memDC, 0, 256, table);
    dcPalVersion = v;
}

HRESULT Surface::GetDC(HDC* out)
{
    if (!out) return DDERR_INVALIDPARAMS;
    AutoLock l;
    if (dcOut) return DDERR_DCALREADYCREATED;
    if (isPrimary) { SyncWindowOrigin(); DIAG("Primary %p GetDC", this); }
    if (!memDC) {
        memDC = CreateCompatibleDC(nullptr);
        oldBmp = (HBITMAP)SelectObject(memDC, dib);
    }
    SyncDCPalette();
    dcOut = true;
    *out = memDC;
    return DD_OK;
}

HRESULT Surface::ReleaseDC(HDC)
{
    AutoLock l;
    if (!dcOut) return DDERR_NODC;
    GdiFlush();
    dcOut = false;
    if (isPrimary) PresentAll();
    return DD_OK;
}

HRESULT Surface::SetPalette(LPDIRECTDRAWPALETTE p)
{
    AutoLock l;
    Palette* np = static_cast<Palette*>(p);
    if (isPrimary) DIAG("Primary %p SetPalette(%p) [1]=%02X%02X%02X [100]=%02X%02X%02X", this, np,
        np ? np->entries[1].peRed : 0, np ? np->entries[1].peGreen : 0, np ? np->entries[1].peBlue : 0,
        np ? np->entries[100].peRed : 0, np ? np->entries[100].peGreen : 0, np ? np->entries[100].peBlue : 0);
    if (np) np->AddRef();
    if (palette) palette->Release();
    palette = np;
    if (isPrimary) {
        if (np) g_primary = this;
        PresentAll();
    }
    return DD_OK;
}

// --- Blitting ---------------------------------------------------------------

static inline bool KeyMatch(BYTE c, DWORD lo, DWORD hi) { return c >= lo && c <= hi; }

// Generic 8-bit blit with optional stretching, mirroring and source colour key.
// dst/src are full (unclipped) rectangles describing the mapping; clip is the
// part of dst that may actually be written.
static void BlitGeneric(Surface* d, const RECT& dst, const RECT& clip, Surface* s, const RECT& src,
                        bool useKey, DWORD keyLo, DWORD keyHi, bool mirrorX, bool mirrorY)
{
    int dw = dst.right - dst.left, dh = dst.bottom - dst.top;
    int sw = src.right - src.left, sh = src.bottom - src.top;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;

    // If source and destination share storage and overlap, copy the source first.
    BYTE* sbits = s->bits;
    int spitch = s->pitch;
    int sx0 = src.left, sy0 = src.top;
    BYTE* temp = nullptr;
    if (s->bits == d->bits) {
        RECT ov;
        if (IntersectRect(&ov, &clip, &src)) {
            temp = new (std::nothrow) BYTE[(size_t)sw * sh];
            if (!temp) return;
            for (int y = 0; y < sh; y++)
                memcpy(temp + (size_t)y * sw, s->bits + (size_t)(src.top + y) * s->pitch + src.left, sw);
            sbits = temp; spitch = sw; sx0 = 0; sy0 = 0;
        }
    }

    const bool scale = (dw != sw) || (dh != sh);
    for (int y = clip.top; y < clip.bottom; y++) {
        int ry = y - dst.top;
        int sy = scale ? (int)((long long)ry * sh / dh) : ry;
        if (mirrorY) sy = sh - 1 - sy;
        const BYTE* srow = sbits + (size_t)(sy0 + sy) * spitch + sx0;
        BYTE* drow = d->bits + (size_t)y * d->pitch;
        if (!scale && !mirrorX && !useKey) {
            memcpy(drow + clip.left, srow + (clip.left - dst.left), clip.right - clip.left);
            continue;
        }
        for (int x = clip.left; x < clip.right; x++) {
            int rx = x - dst.left;
            int sx = scale ? (int)((long long)rx * sw / dw) : rx;
            if (mirrorX) sx = sw - 1 - sx;
            BYTE c = srow[sx];
            if (useKey && KeyMatch(c, keyLo, keyHi)) continue;
            drow[x] = c;
        }
    }
    delete[] temp;
}

HRESULT Surface::Blt(LPRECT dstRect, LPDIRECTDRAWSURFACE3 srcIface, LPRECT srcRect, DWORD flags, LPDDBLTFX fx)
{
    AutoLock l;
    double perfStart = 0;
    if (g_cfg.perf) { PerfTick(); perfStart = NowMs(); g_perf.blts++; if (isPrimary) g_perf.primBlts++; }
    if (perfStart) g_inBlt++;
    struct PerfScope { double s; ~PerfScope() { if (s) { g_perf.bltMs += NowMs() - s; g_inBlt--; } } } perfScope{ perfStart };
    if (isPrimary && clipper && g_primary != this) { LogF("Primary %p: game draws here, tracking it as the game screen", this); g_primary = this; }
    if (isPrimary) SyncWindowOrigin();
    RECT full = { 0, 0, width, height };
    RECT dst = dstRect ? *dstRect : full;

    RECT clip;
    if (isPrimary) {
        if (!GetClipRect(&clip)) return DD_OK;
    } else {
        clip = full;
    }
    if (!IntersectRect(&clip, &clip, &dst)) return DD_OK;

    if (flags & DDBLT_COLORFILL) {
        if (!fx) return DDERR_INVALIDPARAMS;
        BYTE c = (BYTE)fx->dwFillColor;
        for (int y = clip.top; y < clip.bottom; y++)
            memset(bits + (size_t)y * pitch + clip.left, c, clip.right - clip.left);
        if (isPrimary) { UnionRect(&drawn, &drawn, &clip); Update(clip); }
        return DD_OK;
    }

    Surface* src = AsSurface(srcIface);
    if (!src) {
        if (flags & (DDBLT_DEPTHFILL | DDBLT_ROP)) {
            // ROP fills without a source (BLACKNESS/WHITENESS) - treat as fill with 0 / 255.
            BYTE c = (fx && fx->dwROP == WHITENESS) ? 255 : 0;
            for (int y = clip.top; y < clip.bottom; y++)
                memset(bits + (size_t)y * pitch + clip.left, c, clip.right - clip.left);
            if (isPrimary) { UnionRect(&drawn, &drawn, &clip); Update(clip); }
            return DD_OK;
        }
        LogF("Blt: no source, flags=%08lX", flags);
        return DDERR_INVALIDPARAMS;
    }

    RECT sfull = { 0, 0, src->width, src->height };
    RECT sr = srcRect ? *srcRect : sfull;
    // A view limited to a small map (LimitViewSize) leaves part of the map
    // window that the game never draws; paint it black on each full-view copy.
    if (isPrimary && src == g_largest && g_viewLimit.cx > 0 &&
        dst.right - dst.left == g_viewLimit.cx && dst.bottom - dst.top == g_viewLimit.cy && IsWindow(g_viewHwnd)) {
        RECT wr, pc;
        GetClientRect(g_viewHwnd, &wr);
        MapWindowPoints(g_viewHwnd, nullptr, (POINT*)&wr, 2);
        if (GetClipRect(&pc) && IntersectRect(&wr, &wr, &pc)) {
            LONG l = dst.left < wr.left ? wr.left : dst.left > wr.right ? wr.right : dst.left;
            LONG r = dst.right < wr.left ? wr.left : dst.right > wr.right ? wr.right : dst.right;
            for (LONG y = wr.top; y < wr.bottom; y++) {
                BYTE* row = bits + (size_t)y * pitch;
                if (y < dst.top || y >= dst.bottom) { memset(row + wr.left, 0, wr.right - wr.left); continue; }
                if (l > wr.left) memset(row + wr.left, 0, l - wr.left);
                if (wr.right > r) memset(row + r, 0, wr.right - r);
            }
            UnionRect(&drawn, &drawn, &wr);
            Update(wr);
        }
    }
    // The game sometimes places a large (maximized) map view partly beyond its
    // map buffer, e.g. at the bottom edge when a level starts. DirectDraw
    // refuses that copy, which leaves the previous level's picture on screen
    // with the game's later tile updates on top (strips of misplaced map).
    // Instead, show what the game expects: the part of the buffer that exists
    // in place, and black for the rest of the view.
    if (isPrimary && src == g_largest && !(flags & (DDBLT_COLORFILL | DDBLT_DDFX)) &&
        sr.right - sr.left == dst.right - dst.left && sr.bottom - sr.top == dst.bottom - dst.top &&
        (sr.left < 0 || sr.top < 0 || sr.right > src->width || sr.bottom > src->height)) {
        RECT valid;
        if (IntersectRect(&valid, &sr, &sfull)) {
            static LONG n = 0;
            if (n++ < 50) LogF("view beyond map buffer: src=(%ld,%ld)-(%ld,%ld) of %dx%d, showing (%ld,%ld)-(%ld,%ld), rest black",
                               sr.left, sr.top, sr.right, sr.bottom, src->width, src->height,
                               valid.left, valid.top, valid.right, valid.bottom);
            for (int y = clip.top; y < clip.bottom; y++)
                memset(bits + (size_t)y * pitch + clip.left, 0, clip.right - clip.left);
            UnionRect(&drawn, &drawn, &clip);
            Update(clip);
            LONG ox = dst.left - sr.left, oy = dst.top - sr.top;
            sr = valid;
            dst = { valid.left + ox, valid.top + oy, valid.right + ox, valid.bottom + oy };
            if (!IntersectRect(&clip, &clip, &dst)) return DD_OK;
        }
    }

    // Like DirectDraw: a source rectangle outside the source surface, or a
    // destination outside a surface without a clipper, makes the whole Blt
    // fail with DDERR_INVALIDRECT (nothing is drawn).
    if (sr.left < 0 || sr.top < 0 || sr.right > src->width || sr.bottom > src->height ||
        sr.right <= sr.left || sr.bottom <= sr.top ||
        (!isPrimary && (dst.left < 0 || dst.top < 0 || dst.right > width || dst.bottom > height))) {
        static LONG n = 0;
        if (n++ < 100) LogF("Blt rejected (DDERR_INVALIDRECT): dst=(%ld,%ld)-(%ld,%ld) on %dx%d%s, src=(%ld,%ld)-(%ld,%ld) of %dx%d",
                            dst.left, dst.top, dst.right, dst.bottom, width, height, isPrimary ? " (screen)" : "",
                            sr.left, sr.top, sr.right, sr.bottom, src->width, src->height);
        return DDERR_INVALIDRECT;
    }

    // Diagnostics: screen updates copied from the map buffer at a different
    // offset than the last full-view copy (strips of map in the wrong place).
    if (isPrimary && src == g_largest && g_cfg.log) {
        static LONG fdx = 0, fdy = 0, n = 0;
        LONG dx = dst.left - sr.left, dy = dst.top - sr.top;
        if ((dst.right - dst.left) * (dst.bottom - dst.top) > 200000) { fdx = dx; fdy = dy; }
        else if ((dx != fdx || dy != fdy) && n++ < 300)
            LogF("offset mismatch: update dst=(%ld,%ld)-(%ld,%ld) src=(%ld,%ld) offset (%ld,%ld), last full view (%ld,%ld)",
                 dst.left, dst.top, dst.right, dst.bottom, sr.left, sr.top, dx, dy, fdx, fdy);
    }

    bool useKey = false;
    DWORD lo = 0, hi = 0;
    if (flags & DDBLT_KEYSRCOVERRIDE) {
        if (fx) { useKey = true; lo = fx->ddckSrcColorkey.dwColorSpaceLowValue; hi = fx->ddckSrcColorkey.dwColorSpaceHighValue; }
    } else if ((flags & DDBLT_KEYSRC) && src->hasSrcKey) {
        useKey = true; lo = src->srcKey.dwColorSpaceLowValue; hi = src->srcKey.dwColorSpaceHighValue;
    }
    if (hi < lo || hi > 255) hi = lo;
    if (flags & (DDBLT_KEYDEST | DDBLT_KEYDESTOVERRIDE)) LogF("Blt: destination colour key not supported");

    bool mx = false, my = false;
    if ((flags & DDBLT_DDFX) && fx) {
        mx = (fx->dwDDFX & DDBLTFX_MIRRORLEFTRIGHT) != 0;
        my = (fx->dwDDFX & DDBLTFX_MIRRORUPDOWN) != 0;
    }

    if (isPrimary) {
        bool big = (dst.right - dst.left) * (dst.bottom - dst.top) > 200000;
        static LONG nFull = 0;
        if (big && nFull++ < 300) LogF("Primary %p FULL Blt dst=(%ld,%ld)-(%ld,%ld) src=(%ld,%ld)-(%ld,%ld) of %p %dx%d flags=%08lX",
                      this, dst.left, dst.top, dst.right, dst.bottom, sr.left, sr.top, sr.right, sr.bottom, src, src->width, src->height, flags);
        else DIAGB("Primary Blt dst=(%ld,%ld)-(%ld,%ld) src=(%ld,%ld)-(%ld,%ld) of %p flags=%08lX",
                   dst.left, dst.top, dst.right, dst.bottom, sr.left, sr.top, sr.right, sr.bottom, src, flags);
    } else if (this == g_largest) {
        static LONG n = 0;
        if (n++ < 200) LogF("MapBuf Blt dst=(%ld,%ld)-(%ld,%ld) src=(%ld,%ld)-(%ld,%ld) of %p %dx%d flags=%08lX",
                            dst.left, dst.top, dst.right, dst.bottom, sr.left, sr.top, sr.right, sr.bottom, src, src->width, src->height, flags);
    }
    BlitGeneric(this, dst, clip, src, sr, useKey, lo, hi, mx, my);
    if (isPrimary) {
        // A full map-view copy defines the map area anew (drops areas from an
        // older window layout); smaller updates extend it.
        if ((dst.right - dst.left) * (dst.bottom - dst.top) > 200000) drawn = clip;
        else UnionRect(&drawn, &drawn, &clip);
        Update(clip);
    }
    return DD_OK;
}

HRESULT Surface::BltFast(DWORD x, DWORD y, LPDIRECTDRAWSURFACE3 srcIface, LPRECT srcRect, DWORD flags)
{
    Surface* src = AsSurface(srcIface);
    if (!src) return DDERR_INVALIDPARAMS;
    RECT sfull = { 0, 0, src->width, src->height };
    RECT sr = srcRect ? *srcRect : sfull;
    RECT dst = { (LONG)x, (LONG)y, (LONG)x + (sr.right - sr.left), (LONG)y + (sr.bottom - sr.top) };
    DWORD bflags = 0;
    if (flags & DDBLTFAST_SRCCOLORKEY) bflags |= DDBLT_KEYSRC;
    if (flags & DDBLTFAST_DESTCOLORKEY) bflags |= DDBLT_KEYDEST;
    return Blt(&dst, srcIface, &sr, bflags, nullptr);
}

// ---------------------------------------------------------------------------
// DirectDraw implementation
// ---------------------------------------------------------------------------
HRESULT DDraw::QueryInterface(REFIID riid, LPVOID* ppv)
{
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDirectDraw) { *ppv = this; AddRef(); return S_OK; }
    if (riid == IID_IDirectDraw2) {
        if (!dd2) dd2 = new DDraw2(this);
        *ppv = dd2; AddRef(); return S_OK;
    }
    LogF("DDraw::QueryInterface: unsupported interface {%08lX-...}", riid.Data1);
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG DDraw::Release()
{
    LONG r = InterlockedDecrement(&ref);
    if (r == 0) {
        RestoreDisplayMode();
        delete dd2;
        if (g_dd == this) g_dd = nullptr;
        delete this;
    }
    return r;
}

HRESULT DDraw::CreatePalette(DWORD flags, LPPALETTEENTRY e, LPDIRECTDRAWPALETTE* out, IUnknown*)
{
    if (!out) return DDERR_INVALIDPARAMS;
    Palette* p = new Palette();
    p->caps = flags;
    if (e) memcpy(p->entries, e, sizeof(p->entries));
    *out = p;
    LogF("CreatePalette(flags=%08lX)", flags);
    return DD_OK;
}

HRESULT DDraw::CreateSurface(LPDDSURFACEDESC desc, LPDIRECTDRAWSURFACE* out, IUnknown*)
{
    if (!desc || !out) return DDERR_INVALIDPARAMS;
    AutoLock l;
    DWORD caps = (desc->dwFlags & DDSD_CAPS) ? desc->ddsCaps.dwCaps : 0;

    if ((desc->dwFlags & DDSD_PIXELFORMAT) && desc->ddpfPixelFormat.dwRGBBitCount &&
        desc->ddpfPixelFormat.dwRGBBitCount != 8) {
        LogF("CreateSurface: unsupported pixel format %lu bpp", desc->ddpfPixelFormat.dwRGBBitCount);
        return DDERR_INVALIDPIXELFORMAT;
    }

    Surface* s = new Surface();
    int w, h;
    if (caps & DDSCAPS_PRIMARYSURFACE) {
        if (exclusive) {
            w = ScreenW(); h = ScreenH();
        } else {
            // Cover the whole (non-negative part of the) virtual desktop so
            // primary coordinates equal screen coordinates.
            w = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN);
            h = GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN);
            if (w < (int)ScreenW()) w = ScreenW();
            if (h < (int)ScreenH()) h = ScreenH();
        }
        s->isPrimary = true;
        s->caps = caps | DDSCAPS_VISIBLE | DDSCAPS_VIDEOMEMORY;
    } else {
        if (!(desc->dwFlags & DDSD_WIDTH) || !(desc->dwFlags & DDSD_HEIGHT) || !desc->dwWidth || !desc->dwHeight) {
            delete s;
            return DDERR_INVALIDPARAMS;
        }
        w = desc->dwWidth; h = desc->dwHeight;
        s->caps = caps ? caps : DDSCAPS_OFFSCREENPLAIN;
        if (!g_largest || (int)(w * h) > g_largest->width * g_largest->height) g_largest = s;
        if (!(s->caps & (DDSCAPS_SYSTEMMEMORY | DDSCAPS_VIDEOMEMORY))) s->caps |= DDSCAPS_VIDEOMEMORY;
    }

    if (!s->Create(w, h)) {
        LogF("CreateSurface: CreateDIBSection(%d x %d) failed", w, h);
        delete s;
        return DDERR_OUTOFMEMORY;
    }
    if (desc->dwFlags & DDSD_CKSRCBLT) {
        s->hasSrcKey = true; s->srcKey = desc->ddckCKSrcBlt;
        static LONG n = 0;
        if (n++ < 60) LogF("CreateSurface key %dx%d lo=%08lX hi=%08lX", w, h, s->srcKey.dwColorSpaceLowValue, s->srcKey.dwColorSpaceHighValue);
        s->srcKey.dwColorSpaceHighValue = s->srcKey.dwColorSpaceLowValue;
    }
    if (desc->dwFlags & DDSD_CKDESTBLT) { s->hasDestKey = true; s->destKey = desc->ddckCKDestBlt; }

    { AutoLock l; g_allSurfaces.push_back(s); }
    if (s->isPrimary) {
        StartRefresh();
        static bool dumpThread = false;
        if (!dumpThread) { dumpThread = true; CreateThread(nullptr, 0, DumpKeyThread, nullptr, 0, nullptr); }
        // Other components (e.g. DirectShow's movie renderer) also create
        // primaries. The game's primary is the one that owns the palette, so
        // only take over when there is none yet; SetPalette claims it too.
        if (!g_primary || (!g_primary->palette && !g_primary->clipper)) g_primary = s;
        if ((desc->dwFlags & DDSD_BACKBUFFERCOUNT) && desc->dwBackBufferCount) {
            Surface* bb = new Surface();
            bb->caps = DDSCAPS_BACKBUFFER | DDSCAPS_VIDEOMEMORY;
            if (bb->Create(w, h)) s->backBuffer = bb; else delete bb;
        }
    }
    LogF("CreateSurface(flags=%08lX caps=%08lX) -> %p %dx%d%s", desc->dwFlags, caps, s, w, h, s->isPrimary ? " PRIMARY" : "");
    *out = (LPDIRECTDRAWSURFACE)static_cast<IDirectDrawSurface3*>(s);
    return DD_OK;
}

HRESULT DDraw::EnumDisplayModes(DWORD, LPDDSURFACEDESC, LPVOID ctx, LPDDENUMMODESCALLBACK cb)
{
    if (!cb) return DDERR_INVALIDPARAMS;
    const DWORD modes[][2] = { {640, 480}, {800, 600}, {1024, 768}, {1280, 1024},
                               {(DWORD)GetSystemMetrics(SM_CXSCREEN), (DWORD)GetSystemMetrics(SM_CYSCREEN)} };
    for (auto& m : modes) {
        DDSURFACEDESC d = {};
        d.dwSize = sizeof(d);
        d.dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
        d.dwWidth = m[0]; d.dwHeight = m[1]; d.lPitch = m[0]; d.dwRefreshRate = 60;
        d.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
        d.ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_PALETTEINDEXED8;
        d.ddpfPixelFormat.dwRGBBitCount = 8;
        if (cb(&d, ctx) == DDENUMRET_CANCEL) break;
    }
    return DD_OK;
}

HRESULT DDraw::GetCaps(LPDDCAPS hw, LPDDCAPS hel)
{
    LPDDCAPS list[2] = { hw, hel };
    for (LPDDCAPS c : list) {
        if (!c) continue;
        DWORD size = c->dwSize ? c->dwSize : sizeof(DDCAPS);
        if (size > sizeof(DDCAPS)) size = sizeof(DDCAPS);
        memset(c, 0, size);
        c->dwSize = size;
        c->dwCaps = DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_BLTSTRETCH | DDCAPS_COLORKEY | DDCAPS_PALETTE | DDCAPS_CANBLTSYSMEM;
        c->dwCKeyCaps = DDCKEYCAPS_SRCBLT;
        c->dwFXCaps = DDFXCAPS_BLTMIRRORLEFTRIGHT | DDFXCAPS_BLTMIRRORUPDOWN | DDFXCAPS_BLTSTRETCHX | DDFXCAPS_BLTSTRETCHY;
        c->dwPalCaps = DDPCAPS_8BIT | DDPCAPS_PRIMARYSURFACE;
        c->dwVidMemTotal = 256u << 20;
        c->dwVidMemFree = 256u << 20;
        c->ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY |
                            DDSCAPS_VIDEOMEMORY | DDSCAPS_PALETTE | DDSCAPS_FLIP | DDSCAPS_BACKBUFFER;
    }
    return DD_OK;
}

HRESULT DDraw::GetDisplayMode(LPDDSURFACEDESC d)
{
    if (!d) return DDERR_INVALIDPARAMS;
    DWORD size = d->dwSize ? d->dwSize : sizeof(DDSURFACEDESC);
    if (size > sizeof(DDSURFACEDESC)) size = sizeof(DDSURFACEDESC);
    memset(d, 0, size);
    d->dwSize = size;
    d->dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
    d->dwWidth = ScreenW(); d->dwHeight = ScreenH();
    d->lPitch = d->dwWidth;
    d->dwRefreshRate = 60;
    d->ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    d->ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_PALETTEINDEXED8;
    d->ddpfPixelFormat.dwRGBBitCount = 8;
    return DD_OK;
}

HRESULT DDraw::GetGDISurface(LPDIRECTDRAWSURFACE* s)
{
    if (!s) return DDERR_INVALIDPARAMS;
    if (!g_primary) return DDERR_NOTFOUND;
    g_primary->AddRef();
    *s = (LPDIRECTDRAWSURFACE)static_cast<IDirectDrawSurface3*>(g_primary);
    return DD_OK;
}

HRESULT DDraw::SetCooperativeLevel(HWND h, DWORD flags)
{
    LogF("SetCooperativeLevel(%p, %08lX)", h, flags);
    coopHwnd = h;
    coopFlags = flags;
    exclusive = (flags & DDSCL_EXCLUSIVE) != 0;
    return DD_OK;
}

HRESULT DDraw::SetDisplayMode(DWORD w, DWORD h, DWORD bpp)
{
    LogF("SetDisplayMode(%lu, %lu, %lu)", w, h, bpp);
    if (bpp != 8) return DDERR_INVALIDMODE;
    modeW = w; modeH = h;
    if (exclusive && g_cfg.fullscreenMode == 1) {
        DEVMODEA dm = {};
        dm.dmSize = sizeof(dm);
        dm.dmPelsWidth = w; dm.dmPelsHeight = h; dm.dmBitsPerPel = 32;
        dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
        if (ChangeDisplaySettingsA(&dm, CDS_FULLSCREEN) == DISP_CHANGE_SUCCESSFUL) realModeChanged = true;
    }
    if (exclusive && coopHwnd) {
        // Cover the monitor the window is on; the emulated mode is scaled onto it.
        HMONITOR mon = MonitorFromWindow(coopHwnd, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi = { sizeof(mi) };
        GetMonitorInfoA(mon, &mi);
        SetWindowPos(coopHwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
    }
    return DD_OK;
}

HRESULT DDraw::RestoreDisplayMode()
{
    if (realModeChanged) {
        ChangeDisplaySettingsA(nullptr, 0);
        realModeChanged = false;
    }
    modeW = modeH = 0;
    return DD_OK;
}

// ---------------------------------------------------------------------------
// Repaint handling
//
// The game draws the whole map once and afterwards only blits the tiles that
// change, because on a real 8-bit desktop the screen *was* the primary
// surface and kept its contents. Here, when Windows repaints the game window
// (e.g. its frame paints its background over the map view, or another window
// was on top), restore the map view from the emulated primary - right after
// the game has handled the repaint, and only inside the clipper window.
// ---------------------------------------------------------------------------
struct WatchedWindow { HWND hwnd; WNDPROC orig; };
static WatchedWindow g_watched[4];

static LRESULT CALLBACK WatchProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    WNDPROC orig = nullptr;
    for (auto& w : g_watched) if (w.hwnd == h) orig = w.orig;
    if (!orig) return DefWindowProcA(h, msg, wp, lp);
    LRESULT r = CallWindowProcA(orig, h, msg, wp, lp);
    if (msg == WM_PAINT || msg == WM_ERASEBKGND || msg == WM_SIZE || msg == WM_MOVE || msg == WM_WINDOWPOSCHANGED) {
        AutoLock l;
        if (g_primary && g_primary->clipper && g_primary->clipper->hwnd && !g_primary->locked && !g_primary->dcOut) {
            static LONG n = 0;
            if (n++ < 200) LogF("repaint restore after msg %04X on %c", msg, h == g_primary->clipper->hwnd ? 'V' : 'F');
            g_primary->PresentAll();
        } else {
            static LONG n = 0;
            if (n++ < 50) LogF("repaint restore skipped after msg %04X (primary=%p)", msg, g_primary);
        }
    }
    if (msg == WM_NCDESTROY) {
        for (auto& w : g_watched) if (w.hwnd == h) { SetWindowLongPtrA(h, GWLP_WNDPROC, (LONG_PTR)w.orig); w.hwnd = nullptr; }
    }
    return r;
}

static void WatchWindow(HWND h)
{
    if (!h || !IsWindow(h)) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) return;
    for (auto& w : g_watched) if (w.hwnd == h) return;
    for (auto& w : g_watched) {
        if (w.hwnd) continue;
        w.orig = (WNDPROC)GetWindowLongPtrA(h, GWLP_WNDPROC);
        w.hwnd = h;
        SetWindowLongPtrA(h, GWLP_WNDPROC, (LONG_PTR)WatchProc);
        LogF("watching window %p for repaints", h);
        return;
    }
}

// ---------------------------------------------------------------------------
// Diagnostic dump: Ctrl+F11 while the game draws writes the emulated screen
// (map view area) and the game's largest off-screen surface as BMP files.
// ---------------------------------------------------------------------------
static void WriteBmp(const char* name, Surface* s, const RECT& r)
{
    char path[MAX_PATH];
    lstrcpyA(path, g_gameDir);
    lstrcatA(path, name);
    int w = r.right - r.left, h = r.bottom - r.top, stride = (w + 3) & ~3;
    if (w <= 0 || h <= 0) return;
    BMI256 bmi = {};
    bmi.h.biSize = sizeof(BITMAPINFOHEADER);
    bmi.h.biWidth = w; bmi.h.biHeight = h; bmi.h.biPlanes = 1; bmi.h.biBitCount = 8;
    bmi.h.biClrUsed = 256; bmi.h.biSizeImage = stride * h;
    BuildColorTable(bmi.c);
    BITMAPFILEHEADER fh = {};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(bmi);
    fh.bfSize = fh.bfOffBits + bmi.h.biSizeImage;
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD n;
    WriteFile(f, &fh, sizeof(fh), &n, nullptr);
    WriteFile(f, &bmi, sizeof(bmi), &n, nullptr);
    BYTE pad[4] = {};
    for (int y = r.bottom - 1; y >= r.top; y--) {
        WriteFile(f, s->bits + (size_t)y * s->pitch + r.left, w, &n, nullptr);
        if (stride > w) WriteFile(f, pad, stride - w, &n, nullptr);
    }
    CloseHandle(f);
    LogF("dump: wrote %s (%dx%d)", name, w, h);
}

static void DumpAll()
{
    AutoLock l;
    char dir[MAX_PATH];
    lstrcpyA(dir, g_gameDir);
    lstrcatA(dir, "ddraw_dump");
    CreateDirectoryA(dir, nullptr);
    RECT clip;
    if (g_primary && g_primary->GetClipRect(&clip)) WriteBmp("ddraw_dump\\screen.bmp", g_primary, clip);
    int i = 0;
    for (Surface* s : g_allSurfaces) {
        if (s->isPrimary || !s->bits) continue;
        char name[64];
        wsprintfA(name, "ddraw_dump\\surf%02d_%dx%d%s.bmp", i++, s->width, s->height, s == g_largest ? "_map" : "");
        WriteBmp(name, s, RECT{ 0, 0, s->width, s->height });
    }
}

// Ctrl+F11, or creating the file "ddraw_dump.req" in the game folder,
// writes all surfaces to the ddraw_dump folder (diagnostics only).
static DWORD WINAPI DumpKeyThread(LPVOID)
{
    char req[MAX_PATH];
    lstrcpyA(req, g_gameDir);
    lstrcatA(req, "ddraw_dump.req");
    for (int t = 0;; t++) {
        Sleep(50);
        CheckDumpKey();
        if (t % 10 == 0 && GetFileAttributesA(req) != INVALID_FILE_ATTRIBUTES) {
            DeleteFileA(req);
            DumpAll();
        }
    }
}

static void CheckDumpKey()
{
    static bool wasDown = false;
    bool down = (GetAsyncKeyState(VK_F11) & 0x8000) && (GetAsyncKeyState(VK_CONTROL) & 0x8000);
    if (down && !wasDown && g_primary) {
        DumpAll();
    }
    wasDown = down;
}

// ---------------------------------------------------------------------------
// Screen refresh
//
// The game draws the whole map once and afterwards only blits the tiles that
// change, relying on the screen to keep what was drawn. On a composited
// desktop Windows repaints parts of the game window (its frame lacks
// WS_CLIPCHILDREN, so its background paint covers the map view) without the
// game knowing, which left black holes in the map. Since the primary surface
// holds exactly what the screen should show, re-present it periodically.
// ---------------------------------------------------------------------------
static HANDLE g_refreshThread = nullptr;

static DWORD WINAPI RefreshThread(LPVOID)
{
    for (;;) {
        Sleep(g_cfg.refreshMs);
        AutoLock l;
        if (g_primary && g_primary->clipper && g_primary->clipper->hwnd && !g_primary->locked && !g_primary->dcOut)
            g_primary->PresentAll();
    }
}

static void StartRefresh()
{
    if (g_refreshThread || g_cfg.refreshMs <= 0) return;
    g_refreshThread = CreateThread(nullptr, 0, RefreshThread, nullptr, 0, nullptr);
    LogF("screen refresh every %d ms", g_cfg.refreshMs);
}

// ---------------------------------------------------------------------------
// GDI palette hooks (IAT patching of the game's own modules)
// ---------------------------------------------------------------------------
typedef UINT(WINAPI* RealizePaletteFn)(HDC);
typedef UINT(WINAPI* SetPaletteEntriesFn)(HPALETTE, UINT, UINT, const PALETTEENTRY*);
typedef BOOL(WINAPI* AnimatePaletteFn)(HPALETTE, UINT, UINT, const PALETTEENTRY*);
typedef HPALETTE(WINAPI* CreatePaletteFn)(const LOGPALETTE*);
static CreatePaletteFn     Real_CreatePalette;
static RealizePaletteFn    Real_RealizePalette;
static SetPaletteEntriesFn Real_SetPaletteEntries;
static AnimatePaletteFn    Real_AnimatePalette;

static void CaptureGdiPalette(HPALETTE hp)
{
    PALETTEENTRY tmp[256] = {};
    UINT n = GetPaletteEntries(hp, 0, 256, tmp);
    if (n < 16) return; // ignore tiny/stock palettes
    AutoLock l;
    // The game creates many palettes with identical colours; only a change
    // of colours needs a new colour table and a redraw.
    bool changed = !g_haveGdiPal || memcmp(tmp, g_gdiPal, n * sizeof(PALETTEENTRY)) != 0;
    g_gdiPalHandle = hp;
    if (!changed) return;
    memcpy(g_gdiPal, tmp, sizeof(tmp));
    g_haveGdiPal = true;
    g_gdiPalHandle = hp;
    g_gdiPalVersion++;
    DIAG("GDI palette %p realized (%u entries) [100]=%02X%02X%02X", hp, n, tmp[100].peRed, tmp[100].peGreen, tmp[100].peBlue);
    if (g_primary && !g_primary->palette) g_primary->PresentAll();
}

// The engine's ApplyPalette() builds a 256-entry logical palette with the
// game's 236 colours in slots 10..245 flagged PC_NOCOLLAPSE (an "identity
// palette"). On a palette device that became the hardware palette; take it
// as the screen palette as soon as it is created.
static HPALETTE WINAPI Hook_CreatePalette(const LOGPALETTE* lp)
{
    HPALETTE hp = Real_CreatePalette(lp);
    if (hp && lp && lp->palNumEntries == 256) {
        int nocollapse = 0;
        for (int i = 10; i < 246; i++) if (lp->palPalEntry[i].peFlags & PC_NOCOLLAPSE) nocollapse++;
        DIAG("GDI CreatePalette(256) -> %p nocollapse=%d [100]=%02X%02X%02X", hp, nocollapse,
             lp->palPalEntry[100].peRed, lp->palPalEntry[100].peGreen, lp->palPalEntry[100].peBlue);
        if (nocollapse > 200) CaptureGdiPalette(hp);
    }
    return hp;
}

static UINT WINAPI Hook_RealizePalette(HDC dc)
{
    UINT r = Real_RealizePalette(dc);
    HPALETTE hp = (HPALETTE)GetCurrentObject(dc, OBJ_PAL);
    DIAG("GDI RealizePalette(%p) pal=%p", dc, hp);
    if (hp && hp != (HPALETTE)GetStockObject(DEFAULT_PALETTE)) CaptureGdiPalette(hp);
    return r;
}

static UINT WINAPI Hook_SetPaletteEntries(HPALETTE hp, UINT start, UINT n, const PALETTEENTRY* e)
{
    UINT r = Real_SetPaletteEntries(hp, start, n, e);
    if (hp == g_gdiPalHandle) CaptureGdiPalette(hp);
    return r;
}

static BOOL WINAPI Hook_AnimatePalette(HPALETTE hp, UINT start, UINT n, const PALETTEENTRY* e)
{
    BOOL r = Real_AnimatePalette(hp, start, n, e);
    if (hp == g_gdiPalHandle) CaptureGdiPalette(hp);
    return r;
}

static void PatchModuleImportsFrom(HMODULE mod, const char* dll, const void* const* reals, const void* const* hooks, int count);
static void PatchModuleImports(HMODULE mod, const void* const* reals, const void* const* hooks, int count)
{
    PatchModuleImportsFrom(mod, "gdi32.dll", reals, hooks, count);
}
static void PatchModuleImportsFrom(HMODULE mod, const char* dll, const void* const* reals, const void* const* hooks, int count)
{
    BYTE* base = (BYTE*)mod;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return;
    for (IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); d->Name; d++) {
        if (lstrcmpiA((char*)(base + d->Name), dll) != 0) continue;
        for (IMAGE_THUNK_DATA* t = (IMAGE_THUNK_DATA*)(base + d->FirstThunk); t->u1.Function; t++) {
            for (int i = 0; i < count; i++) {
                if ((const void*)t->u1.Function != reals[i]) continue;
                DWORD old;
                if (VirtualProtect(&t->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) {
                    t->u1.Function = (ULONG_PTR)hooks[i];
                    VirtualProtect(&t->u1.Function, sizeof(void*), old, &old);
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// GDI drawing trace (diagnostics only; every hook just passes the call on).
// Records when the game draws on its windows with GDI instead of DirectDraw.
// ---------------------------------------------------------------------------
typedef BOOL (WINAPI* BitBltFn)(HDC, int, int, int, int, HDC, int, int, DWORD);
typedef BOOL (WINAPI* StretchBltFn)(HDC, int, int, int, int, HDC, int, int, int, int, DWORD);
typedef BOOL (WINAPI* PatBltFn)(HDC, int, int, int, int, DWORD);
typedef int  (WINAPI* SetDIBitsToDeviceFn)(HDC, int, int, DWORD, DWORD, int, int, UINT, UINT, const void*, const BITMAPINFO*, UINT);
typedef int  (WINAPI* StretchDIBitsFn)(HDC, int, int, int, int, int, int, int, int, const void*, const BITMAPINFO*, UINT, DWORD);
typedef int  (WINAPI* FillRectFn)(HDC, const RECT*, HBRUSH);
typedef BOOL (WINAPI* InvalidateRectFn)(HWND, const RECT*, BOOL);
typedef BOOL (WINAPI* RedrawWindowFn)(HWND, const RECT*, HRGN, UINT);
static BitBltFn Real_BitBlt; static StretchBltFn Real_StretchBlt; static PatBltFn Real_PatBlt;
static SetDIBitsToDeviceFn Real_SetDIBitsToDevice; static StretchDIBitsFn Real_StretchDIBits;
static FillRectFn Real_FillRect; static InvalidateRectFn Real_InvalidateRect; static RedrawWindowFn Real_RedrawWindow;

// 'V' = the map view (clipper window), 'F' = its frame, 'w' = another window, '-' = memory DC
static char DcKind(HDC dc)
{
    if (!dc) return '0';
    HWND w = WindowFromDC(dc);
    if (!w) return '-';
    HWND view = (g_primary && g_primary->clipper) ? g_primary->clipper->hwnd : nullptr;
    if (w == view) return 'V';
    if (view && w == GetAncestor(view, GA_ROOT)) return 'F';
    if (view && IsChild(w, view)) return 'c';
    return 'w';
}
static void TraceGdi(const char* fn, HDC dst, HDC src, int x, int y, int cx, int cy, DWORD extra)
{
    char kd = DcKind(dst);
    if (kd == '-') return; // drawing into memory bitmaps is not interesting
    static LONG n = 0;
    if (n++ < 400) LogF("GDI %s dst=%c src=%c (%d,%d) %dx%d %08lX", fn, kd, src ? DcKind(src) : ' ', x, y, cx, cy, extra);
}
static BOOL WINAPI Hook_BitBlt(HDC d, int x, int y, int cx, int cy, HDC s, int sx, int sy, DWORD rop)
{ TraceGdi("BitBlt", d, s, x, y, cx, cy, rop); return Real_BitBlt(d, x, y, cx, cy, s, sx, sy, rop); }
static BOOL WINAPI Hook_StretchBlt(HDC d, int x, int y, int cx, int cy, HDC s, int sx, int sy, int sw, int sh, DWORD rop)
{ TraceGdi("StretchBlt", d, s, x, y, cx, cy, rop); return Real_StretchBlt(d, x, y, cx, cy, s, sx, sy, sw, sh, rop); }
static BOOL WINAPI Hook_PatBlt(HDC d, int x, int y, int cx, int cy, DWORD rop)
{ TraceGdi("PatBlt", d, nullptr, x, y, cx, cy, rop); return Real_PatBlt(d, x, y, cx, cy, rop); }
static int WINAPI Hook_SetDIBitsToDevice(HDC d, int x, int y, DWORD cx, DWORD cy, int sx, int sy, UINT a, UINT b, const void* bits, const BITMAPINFO* bi, UINT u)
{ TraceGdi("SetDIBitsToDevice", d, nullptr, x, y, (int)cx, (int)cy, 0); return Real_SetDIBitsToDevice(d, x, y, cx, cy, sx, sy, a, b, bits, bi, u); }
static int WINAPI Hook_StretchDIBits(HDC d, int x, int y, int cx, int cy, int sx, int sy, int sw, int sh, const void* bits, const BITMAPINFO* bi, UINT u, DWORD rop)
{ TraceGdi("StretchDIBits", d, nullptr, x, y, cx, cy, rop); return Real_StretchDIBits(d, x, y, cx, cy, sx, sy, sw, sh, bits, bi, u, rop); }
static int WINAPI Hook_FillRect(HDC d, const RECT* r, HBRUSH b)
{ if (r) TraceGdi("FillRect", d, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, 0); return Real_FillRect(d, r, b); }
static char WndKind(HWND w)
{
    HWND view = (g_primary && g_primary->clipper) ? g_primary->clipper->hwnd : nullptr;
    if (!w) return '0';
    if (w == view) return 'V';
    if (view && w == GetAncestor(view, GA_ROOT)) return 'F';
    return 'w';
}
static BOOL WINAPI Hook_InvalidateRect(HWND w, const RECT* r, BOOL erase)
{
    static LONG n = 0;
    if (n++ < 200) LogF("InvalidateRect %c %s erase=%d", WndKind(w), r ? "rect" : "all", erase);
    return Real_InvalidateRect(w, r, erase);
}
static BOOL WINAPI Hook_RedrawWindow(HWND w, const RECT* r, HRGN g, UINT f)
{
    static LONG n = 0;
    if (n++ < 200) LogF("RedrawWindow %c flags=%04X", WndKind(w), f);
    return Real_RedrawWindow(w, r, g, f);
}

// ---------------------------------------------------------------------------
// Exact game timers (exact_timers=1, the default)
//
// The game paces itself with window timers (SetTimer, 50-80 ms). Windows
// 10/11 deliver those in ~15.6 ms steps (50 ms -> 62.5 ms), so the game runs
// at about 80% speed, and timeBeginPeriod no longer changes that. For timers
// of 20 ms or more on a window without a callback, a fast real Windows timer
// is set instead, and each of its ticks is passed on to the window only when
// the game's interval has elapsed. Ticks stay genuine, low-priority WM_TIMER
// messages (whatever message loop handles them), and the average rate is
// exact; single ticks may be up to ~8 ms early or late.
// ---------------------------------------------------------------------------
typedef UINT_PTR (WINAPI* SetTimerFn)(HWND, UINT_PTR, UINT, TIMERPROC);
typedef BOOL (WINAPI* KillTimerFn)(HWND, UINT_PTR);
typedef LRESULT (WINAPI* DispatchMessageAFn)(const MSG*);
static SetTimerFn Real_SetTimer; static KillTimerFn Real_KillTimer; static DispatchMessageAFn Real_DispatchMessageA;

struct GameTimer { HWND hwnd; UINT_PTR id; UINT ms; double next; bool used; };
static GameTimer g_gameTimers[32];
static CRITICAL_SECTION g_timerLock;

static void CALLBACK ExactTimerProc(HWND h, UINT, UINT_PTR id, DWORD)
{
    bool fire = false;
    double t = NowMs();
    EnterCriticalSection(&g_timerLock);
    for (auto& g : g_gameTimers) {
        if (!g.used || g.hwnd != h || g.id != id) continue;
        // Deliver at the tick closest to the due time (ticks are ~15.6 ms apart).
        if (t >= g.next - 7.8) {
            fire = true;
            g.next += g.ms;
            if (g.next < t - g.ms) g.next = t + g.ms; // fell far behind: do not catch up
        }
        break;
    }
    LeaveCriticalSection(&g_timerLock);
    if (fire) {
        NoteTimerFired(id);
        SendMessageA(h, WM_TIMER, id, 0); // same thread: calls the window procedure directly
    }
}

static UINT_PTR WINAPI Hook_SetTimer(HWND h, UINT_PTR id, UINT ms, TIMERPROC fn)
{
    if (g_cfg.exactTimers && h && !fn && ms >= 20 && IsWindow(h)) {
        EnterCriticalSection(&g_timerLock);
        GameTimer* slot = nullptr;
        for (auto& g : g_gameTimers) if (g.used && g.hwnd == h && g.id == id) slot = &g;
        if (!slot) for (auto& g : g_gameTimers) if (!g.used) { slot = &g; break; }
        if (slot) *slot = GameTimer{ h, id, ms, NowMs() + ms, true };
        LeaveCriticalSection(&g_timerLock);
        if (slot && Real_SetTimer(h, id, USER_TIMER_MINIMUM, ExactTimerProc)) {
            NoteTimerSet(id, ms);
            return id ? id : 1;
        }
        if (slot) { EnterCriticalSection(&g_timerLock); slot->used = false; LeaveCriticalSection(&g_timerLock); }
    }
    UINT_PTR r = Real_SetTimer(h, id, ms, fn);
    NoteTimerSet(h ? id : r, ms);
    return r;
}
static BOOL WINAPI Hook_KillTimer(HWND h, UINT_PTR id)
{
    EnterCriticalSection(&g_timerLock);
    for (auto& g : g_gameTimers) if (g.used && g.hwnd == h && g.id == id) g.used = false;
    LeaveCriticalSection(&g_timerLock);
    return Real_KillTimer(h, id);
}
static LRESULT WINAPI Hook_DispatchMessageA(const MSG* m)
{
    // Count Windows' own timer deliveries (exact timers count in ExactTimerProc).
    if (m && m->message == WM_TIMER && !m->lParam) NoteTimerFired(m->wParam);
    return Real_DispatchMessageA(m);
}
// ---------------------------------------------------------------------------
// Keep the map view inside the map buffer (clamp_view=1, the default)
//
// TileEngine's CViewPort copies the visible map from an offscreen map buffer
// slightly larger than the view. With a large (maximized) window, a level can
// start with the view placed partly past the end of that buffer; DirectDraw
// refuses that copy and the screen keeps an old picture with new tiles drawn
// over it. Before CViewPort::Refresh and CViewPort::Update(RECT*) run, move
// the view position back inside the buffer, so the picture, the game's tile
// updates and its mouse handling all agree. Scrolling later works as before.
//   CViewPort: +0x04 CMapSurface*, +0x28/+0x2c view size, +0x30/+0x34 position
//   CMapSurface: +0x70/+0x74 buffer origin, +0x88/+0x8c buffer size - 1
// ---------------------------------------------------------------------------
static void __stdcall ClampViewPort(BYTE* vp)
{
    __try {
        BYTE* surf = *(BYTE**)(vp + 4);
        if (!surf) return;
        LONG vw = *(LONG*)(vp + 0x28), vh = *(LONG*)(vp + 0x2c);
        LONG* pos = (LONG*)(vp + 0x30);
        LONG ox = *(LONG*)(surf + 0x70), oy = *(LONG*)(surf + 0x74);
        LONG bw = *(LONG*)(surf + 0x88) + 1, bh = *(LONG*)(surf + 0x8c) + 1;
        LONG lim[2] = { bw - vw, bh - vh }, org[2] = { ox, oy };
        for (int i = 0; i < 2; i++) {
            if (lim[i] < 0) continue;
            LONG rel = pos[i] - org[i];
            LONG fixed = rel < 0 ? 0 : rel > lim[i] ? lim[i] : rel;
            if (fixed != rel) {
                static LONG n = 0;
                if (n++ < 50) LogF("map view %c=%ld is outside the map buffer (0..%ld): moved to %ld",
                                   i ? 'y' : 'x', rel, lim[i], fixed);
                pos[i] = org[i] + fixed;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static BYTE* g_refreshTramp; static BYTE* g_updateTramp; static BYTE* g_setPosTramp;

// Diagnostics (log=1): CViewPort::SetPosition calls with the view and map
// buffer state before and after.
static void LogViewState(const char* when, BYTE* vp)
{
    __try {
        BYTE* surf = *(BYTE**)(vp + 4);
        LONG* v = (LONG*)vp; LONG* sf = (LONG*)surf;
        BYTE* map = *(BYTE**)(surf + 0x2c);
        LogF("  %s: pos=(%ld,%ld) view=%ldx%ld margin=(%ld,%ld) max origin tiles=(%ld,%ld) max pos=(%ld,%ld) | "
             "buffer tiles=(%ld,%ld)-(%ld,%ld) of %ldx%ld, px=(%ld,%ld)-(%ld,%ld), tile=%ldx%ld | map tiles=%ldx%ld",
             when, v[0x30/4], v[0x34/4], v[0x28/4], v[0x2c/4], v[0x40/4], v[0x44/4], v[0x50/4], v[0x54/4], v[0x58/4], v[0x5c/4],
             sf[0x50/4], sf[0x54/4], sf[0x58/4], sf[0x5c/4], sf[0x3c/4], sf[0x40/4],
             sf[0x70/4], sf[0x74/4], sf[0x78/4], sf[0x7c/4], sf[0x44/4], sf[0x48/4],
             map ? *(LONG*)(map + 4) : -1, map ? *(LONG*)(map + 8) : -1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
typedef int (__fastcall* SetPosFn)(BYTE*, void*, LONG, LONG, int);
static int __fastcall Hook_ViewSetPosition(BYTE* vp, void* edx, LONG x, LONG y, int force)
{
    static LONG n = 0;
    bool log = g_cfg.log && n++ < 400;
    if (log) { LogF("CViewPort::SetPosition(%ld, %ld, %d)", x, y, force); LogViewState("before", vp); }
    int r = ((SetPosFn)g_setPosTramp)(vp, edx, x, y, force);
    if (log) { LogF("  -> %d", r); LogViewState("after", vp); }
    return r;
}
static __declspec(naked) void Hook_ViewRefresh()
{
    __asm { push ecx
            push ecx
            call ClampViewPort
            pop ecx
            jmp g_refreshTramp }
}
static __declspec(naked) void Hook_ViewUpdateRect()
{
    __asm { push ecx
            push ecx
            call ClampViewPort
            pop ecx
            jmp g_updateTramp }
}

// Replace the first 5 bytes (sub esp,N / push ebx / push esi) of a function
// with a jump to hook; returns a trampoline running those bytes and jumping back.
static BYTE* DetourPrologue(BYTE* fn, const BYTE* expect, void* hook)
{
    if (memcmp(fn, expect, 5) != 0) return nullptr;
    BYTE* t = (BYTE*)VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return nullptr;
    memcpy(t, fn, 5);
    t[5] = 0xE9; *(LONG*)(t + 6) = (LONG)((fn + 5) - (t + 10));
    DWORD old;
    if (!VirtualProtect(fn, 5, PAGE_EXECUTE_READWRITE, &old)) return nullptr;
    fn[0] = 0xE9; *(LONG*)(fn + 1) = (LONG)((BYTE*)hook - (fn + 5));
    VirtualProtect(fn, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn, 5);
    return t;
}

// ---------------------------------------------------------------------------
// Scrolling on maps narrower (or shorter) than the window (fix_narrow_maps=1)
//
// CMapSurface::ScrollRelative refuses to move the map buffer when its new
// origin would be negative. When a map is narrower than the window's map
// buffer (a large window on a small level), the game itself places the
// buffer at a negative origin (map width - buffer width), so every later
// scroll in the other direction is refused too: the view moves past the
// buffer, the screen shows strips of wrong map and scrolling stops. Its only
// caller, CViewPort::SetPosition, never asks for an origin below the one the
// game set itself, so the two sign checks are removed (jumps replaced by NOPs).
// ---------------------------------------------------------------------------
static void InstallNarrowMapFix(HMODULE te)
{
    BYTE* fn = (BYTE*)GetProcAddress(te, "?ScrollRelative@CMapSurface@@QAEHHH@Z");
    static const BYTE x[4] = { 0x03, 0xCA, 0x78, 0x3B }, y[4] = { 0x03, 0xD3, 0x78, 0x34 };
    if (!fn || memcmp(fn + 0x40, x, 4) != 0 || memcmp(fn + 0x47, y, 4) != 0) {
        LogF("narrow map fix: not applied (unknown TileEngine.dll)");
        return;
    }
    DWORD old;
    if (!VirtualProtect(fn + 0x42, 9, PAGE_EXECUTE_READWRITE, &old)) return;
    fn[0x42] = fn[0x43] = 0x90;
    fn[0x49] = fn[0x4a] = 0x90;
    VirtualProtect(fn + 0x42, 9, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn + 0x42, 9);
    LogF("narrow map fix: applied");
}

// ---------------------------------------------------------------------------
// Maps smaller than the window (fix_narrow_maps=1)
//
// CViewPort::Resize sizes the map buffer from the view: view size / tile size
// plus a margin. In 1998 the largest screens gave a buffer smaller than every
// map. A large modern window gives a buffer larger than a small map (the first
// terrorist mission is 58 tiles wide, the buffer 68), and the buffer drawing
// (CMapSurface::DrawTileRow) reads tiles past the ends of the map rows and
// past the end of the map itself: wrong tiles at the edge, then a crash.
// Limit the view to the map, so the buffer is never larger than the map, and
// paint the part of the map window beyond the view black (see Blt).
//   CViewPort: +0x04 CMapSurface*, +0x0c HWND, +0x48/+0x4c margin in tiles
//   CMapSurface: +0x2c CMap* (+4 width, +8 height in tiles), +0x44/+0x48 tile size
// ---------------------------------------------------------------------------
static BYTE* g_resizeTramp;
HWND g_viewHwnd = nullptr;          // map window whose view is limited, if any
SIZE g_viewLimit = {};              // the limited view size (0 = not limited)

static void __stdcall LimitViewSize(BYTE* vp, LONG* size)
{
    __try {
        BYTE* surf = *(BYTE**)(vp + 4);
        BYTE* map = surf ? *(BYTE**)(surf + 0x2c) : nullptr;
        if (!map) return;
        LONG mw = *(LONG*)(map + 4), mh = *(LONG*)(map + 8);
        LONG tw = *(LONG*)(surf + 0x44), th = *(LONG*)(surf + 0x48);
        LONG mx = *(LONG*)(vp + 0x48), my = *(LONG*)(vp + 0x4c);
        if (mw <= 0 || mh <= 0 || mw > 10000 || mh > 10000 || tw <= 0 || th <= 0 || tw > 256 || th > 256 ||
            mx < 0 || my < 0 || mx > 16 || my > 16)
            return;
        // Buffer tiles = ceil(view / tile) + margin <= map tiles.
        LONG maxW = (mw - mx) * tw, maxH = (mh - my) * th;
        if (maxW < tw || maxH < th) return;
        LONG w = size[0] < maxW ? size[0] : maxW, h = size[1] < maxH ? size[1] : maxH;
        static LONG n = 0;
        if (w != size[0] || h != size[1]) {
            if (n++ < 50) LogF("map view %ldx%ld is larger than the %ldx%ld-tile map: limited to %ldx%ld",
                               size[0], size[1], mw, mh, w, h);
            size[0] = w; size[1] = h;
            g_viewHwnd = *(HWND*)(vp + 0xc);
            g_viewLimit = { w, h };
        } else {
            g_viewLimit = {};
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static __declspec(naked) void Hook_ViewResize()
{
    // thiscall Resize(SIZE): ecx = viewport, [esp+4] = cx, [esp+8] = cy
    __asm { push ecx
            lea eax, [esp + 8]
            push eax
            push ecx
            call LimitViewSize
            pop ecx
            jmp g_resizeTramp }
}

static void InstallSmallMapFix(HMODULE te)
{
    BYTE* fn = (BYTE*)GetProcAddress(te, "?Resize@CViewPort@@QAEXUtagSIZE@@@Z");
    static const BYTE start[5] = { 0x51, 0x8B, 0x44, 0x24, 0x08 };   // push ecx / mov eax,[esp+8]
    if (fn) g_resizeTramp = DetourPrologue(fn, start, (void*)Hook_ViewResize);
    LogF("small map fix: %s", g_resizeTramp ? "installed" : "not installed (unknown TileEngine.dll)");
}

static void InstallViewClamp()
{
    static bool done = false;
    if (done) return;
    HMODULE te = GetModuleHandleA("TileEngine.dll");
    if (!te) return;
    done = true;
    if (g_cfg.fixNarrowMaps) { InstallNarrowMapFix(te); InstallSmallMapFix(te); }
    if (!g_cfg.clampView && !g_cfg.log) return;
    BYTE* refresh = (BYTE*)GetProcAddress(te, "?Refresh@CViewPort@@QAEXXZ");
    BYTE* update = (BYTE*)GetProcAddress(te, "?Update@CViewPort@@QAEXPAUtagRECT@@@Z");
    static const BYTE refreshStart[5] = { 0x83, 0xEC, 0x20, 0x53, 0x56 };
    static const BYTE updateStart[5] = { 0x83, 0xEC, 0x30, 0x53, 0x56 };
    BYTE* setPos = (BYTE*)GetProcAddress(te, "?SetPosition@CViewPort@@QAEHUtagPOINT@@H@Z");
    static const BYTE setPosStart[5] = { 0x83, 0xEC, 0x10, 0x53, 0x55 };
    if (setPos && g_cfg.log) g_setPosTramp = DetourPrologue(setPos, setPosStart, (void*)Hook_ViewSetPosition);
    if (!g_cfg.clampView) { LogF("map view logging: %s", g_setPosTramp ? "on" : "off"); return; }
    if (refresh && update) {
        g_refreshTramp = DetourPrologue(refresh, refreshStart, (void*)Hook_ViewRefresh);
        g_updateTramp = DetourPrologue(update, updateStart, (void*)Hook_ViewUpdateRect);
    }
    LogF("map view clamp: %s", g_refreshTramp && g_updateTramp ? "installed" :
         (g_refreshTramp || g_updateTramp) ? "partly installed" : "not installed (unknown TileEngine.dll)");
}

static void InstallTimerHooks()
{
    HMODULE usr = GetModuleHandleA("user32.dll");
    if (!usr || Real_SetTimer) return;
    InitializeCriticalSection(&g_timerLock);
    Real_SetTimer = (SetTimerFn)GetProcAddress(usr, "SetTimer");
    Real_KillTimer = (KillTimerFn)GetProcAddress(usr, "KillTimer");
    Real_DispatchMessageA = (DispatchMessageAFn)GetProcAddress(usr, "DispatchMessageA");
    const void* reals[] = { (void*)Real_SetTimer, (void*)Real_KillTimer, (void*)Real_DispatchMessageA };
    const void* hooks[] = { (void*)Hook_SetTimer, (void*)Hook_KillTimer, (void*)Hook_DispatchMessageA };
    const char* mods[] = { nullptr, "TileEngine.dll", "MFC42.DLL" };
    for (const char* m : mods) {
        HMODULE h = GetModuleHandleA(m);
        if (h) PatchModuleImportsFrom(h, "user32.dll", reals, hooks, 3);
    }
    LogF("timer hooks installed (exact timers %s)", g_cfg.exactTimers ? "on" : "off");
}

static void InstallGdiTrace()
{
    HMODULE gdi = GetModuleHandleA("gdi32.dll"), usr = GetModuleHandleA("user32.dll");
    if (!gdi || !usr || Real_BitBlt) return;
    Real_BitBlt = (BitBltFn)GetProcAddress(gdi, "BitBlt");
    Real_StretchBlt = (StretchBltFn)GetProcAddress(gdi, "StretchBlt");
    Real_PatBlt = (PatBltFn)GetProcAddress(gdi, "PatBlt");
    Real_SetDIBitsToDevice = (SetDIBitsToDeviceFn)GetProcAddress(gdi, "SetDIBitsToDevice");
    Real_StretchDIBits = (StretchDIBitsFn)GetProcAddress(gdi, "StretchDIBits");
    Real_FillRect = (FillRectFn)GetProcAddress(usr, "FillRect");
    Real_InvalidateRect = (InvalidateRectFn)GetProcAddress(usr, "InvalidateRect");
    Real_RedrawWindow = (RedrawWindowFn)GetProcAddress(usr, "RedrawWindow");
    const void* greals[] = { (void*)Real_BitBlt, (void*)Real_StretchBlt, (void*)Real_PatBlt, (void*)Real_SetDIBitsToDevice, (void*)Real_StretchDIBits };
    const void* ghooks[] = { (void*)Hook_BitBlt, (void*)Hook_StretchBlt, (void*)Hook_PatBlt, (void*)Hook_SetDIBitsToDevice, (void*)Hook_StretchDIBits };
    const void* ureals[] = { (void*)Real_FillRect, (void*)Real_InvalidateRect, (void*)Real_RedrawWindow };
    const void* uhooks[] = { (void*)Hook_FillRect, (void*)Hook_InvalidateRect, (void*)Hook_RedrawWindow };
    const char* mods[] = { nullptr, "TileEngine.dll", "MFC42.DLL" };
    for (const char* m : mods) {
        HMODULE h = GetModuleHandleA(m);
        if (!h) continue;
        PatchModuleImportsFrom(h, "gdi32.dll", greals, ghooks, 5);
        PatchModuleImportsFrom(h, "user32.dll", ureals, uhooks, 3);
    }
    LogF("GDI trace hooks installed");
}

static void InstallPaletteHooks()
{
    if (g_cfg.log) InstallGdiTrace();
    if (g_cfg.perf || g_cfg.exactTimers) InstallTimerHooks();
    InstallViewClamp();
    HMODULE gdi = GetModuleHandleA("gdi32.dll");
    if (!gdi) return;
    if (!Real_RealizePalette) {
        Real_CreatePalette = (CreatePaletteFn)GetProcAddress(gdi, "CreatePalette");
        Real_RealizePalette = (RealizePaletteFn)GetProcAddress(gdi, "RealizePalette");
        Real_SetPaletteEntries = (SetPaletteEntriesFn)GetProcAddress(gdi, "SetPaletteEntries");
        Real_AnimatePalette = (AnimatePaletteFn)GetProcAddress(gdi, "AnimatePalette");
    }
    const void* reals[] = { (void*)Real_RealizePalette, (void*)Real_SetPaletteEntries, (void*)Real_AnimatePalette, (void*)Real_CreatePalette };
    const void* hooks[] = { (void*)Hook_RealizePalette, (void*)Hook_SetPaletteEntries, (void*)Hook_AnimatePalette, (void*)Hook_CreatePalette };
    // The game, its engine and MFC (which wraps CDC::RealizePalette).
    const char* mods[] = { nullptr, "TileEngine.dll", "MFC42.DLL", "SHW32.DLL", "Dino2d.dll", "Rdxcom.dll" };
    for (const char* m : mods) {
        HMODULE h = GetModuleHandleA(m);
        LogF("palette hooks: %s %s", m ? m : "SWAT.exe", h ? "patched" : "not loaded");
        if (h) PatchModuleImports(h, reals, hooks, 4);
    }
}

// ---------------------------------------------------------------------------
// Exports
// ---------------------------------------------------------------------------
static bool g_codecsInstalled = false;

extern "C" HRESULT WINAPI DirectDrawCreate(GUID* guid, LPDIRECTDRAW* out, IUnknown* outer)
{
    LogF("DirectDrawCreate(guid=%p)", guid);
    if (!out) return DDERR_INVALIDPARAMS;
    if (outer) return CLASS_E_NOAGGREGATION;
    InstallPaletteHooks();
    AutoLock l;
    DDraw* dd = new DDraw();
    if (!g_dd) g_dd = dd;
    *out = dd;
    return DD_OK;
}

extern "C" HRESULT WINAPI DirectDrawCreateEx(GUID*, LPVOID* out, REFIID, IUnknown*)
{
    LogF("DirectDrawCreateEx: not supported");
    if (out) *out = nullptr;
    return DDERR_UNSUPPORTED;
}

extern "C" HRESULT WINAPI DirectDrawCreateClipper(DWORD, LPDIRECTDRAWCLIPPER* out, IUnknown*)
{
    if (!out) return DDERR_INVALIDPARAMS;
    *out = new Clipper();
    return DD_OK;
}

extern "C" HRESULT WINAPI DirectDrawEnumerateA(LPDDENUMCALLBACKA cb, LPVOID ctx)
{
    if (cb) cb(nullptr, (LPSTR)"Primary Display Driver", (LPSTR)"display", ctx);
    return DD_OK;
}

extern "C" HRESULT WINAPI DirectDrawEnumerateW(LPDDENUMCALLBACKW cb, LPVOID ctx)
{
    if (cb) cb(nullptr, (LPWSTR)L"Primary Display Driver", (LPWSTR)L"display", ctx);
    return DD_OK;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_lock);
        LoadConfig();
        LogF("SWAT 2 ddraw compatibility layer loaded");
        // Windows 10/11 round timers and Sleep up to ~15.6 ms steps unless a
        // program asks for finer timing; the game paces itself with 50-80 ms
        // timers that then fire late (e.g. 50 -> 62.5 ms, 80% speed).
        if (g_cfg.timerRes > 0) {
            MMRESULT tr = timeBeginPeriod((UINT)g_cfg.timerRes);
            LogF("timer resolution %d ms: %s", g_cfg.timerRes, tr == TIMERR_NOERROR ? "ok" : "refused");
        }
        if (g_cfg.singleCpu) {
            DWORD_PTR procMask, sysMask;
            if (GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask) && procMask) {
                DWORD_PTR one = procMask & (~procMask + 1); // lowest set bit
                SetProcessAffinityMask(GetCurrentProcess(), one);
            }
        }
        if (!g_codecsInstalled) {
            g_codecsInstalled = true;
            InstallLocalCodecs();
        }
    }
    return TRUE;
}
