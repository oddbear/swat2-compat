# SWAT 2 – modern Windows compatibility fixes

These changes make the Steam release of *Police Quest: SWAT 2* (1998) run on a
32-bit-colour Windows 10/11 desktop. You no longer need compatibility modes.

## Why the game ran badly

1. **It requires an 8-bit (256 colour) desktop.** `TileEngine.dll`
   (`VerifyCapabilities`) refuses to run on anything else. The map is drawn
   through DirectDraw in windowed mode straight onto that 8-bit primary surface.
   Modern Windows has no real 8-bit modes and emulates them with the slow
   `DWM8And16BitMitigation` / `16BITCOLOR` shims, which also break colours.
2. **Steam's bundled fix was never used.** The release ships `ddfix.dll` and
   `swat2.dll`, a copy of `TileEngine.dll` patched to import `DDFIX.dll`.
   `SWAT.exe` still imports `TileEngine.dll`, so neither file is ever loaded.
3. **The movies cannot be decoded.** Every movie is Indeo Video 5 (`IV50`)
   with Indeo Audio (`0x0402`). `RegisterGame.bat` copies the codecs into
   `%WINDIR%\system32`. On 64-bit Windows that is the *64-bit* system folder,
   which a 32-bit game cannot load from.

## What was changed

| Change | Where |
| --- | --- |
| New `ddraw.dll`, built from source. It is a software DirectDraw: every surface is an 8-bit DIB, blits and colour keys run on the CPU, and writes to the primary surface are converted with the current palette and drawn into the game window with GDI. The desktop stays at 32-bit colour. | `src/ddraw/` → `ddraw.dll` |
| The same DLL registers the bundled Indeo codecs (`__support/add`) for the game process only. Nothing is installed into Windows and the registry is untouched. | `src/ddraw/util.cpp` |
| `TileEngine.dll`: two `je`→`jmp` patches. One skips the "requires an 8 bit display mode" check, the other skips the "performs best in 640x480" box that pops up on every start. | `tools/patch_binaries.py` |
| Settings for the layer (logging, codecs, static colours, single-CPU, fullscreen behaviour). | `ddraw.ini` |

### Rendering problems found and fixed in the layer

* **Colours.** The game never gives DirectDraw a palette; it builds GDI
  palettes (`CreatePalette`/`RealizePalette`). The layer hooks those calls in
  the game's modules and uses the game's palette for its 8-bit surfaces.
* **Movie surfaces.** DirectShow (intro movies) creates its own primary
  surfaces. The layer tracks the primary the game attaches its clipper to.
* **Strips and holes in the map.** Small screen updates were copied to the
  window from the wrong rows (`StretchDIBits` counts the source Y from the
  bottom when a top-down bitmap is only partly copied). Each update is now sent
  as an exactly sized bitmap.
* **Missing vehicles and walls.** The game sets colour keys with low=0 and an
  uninitialised high value (254) without `DDCKEY_COLORSPACE`. Real DirectDraw
  ignores the high value then; the layer used it as a range, so almost every
  colour was transparent. It now follows DirectDraw's rule.
* **Repaints and window moves.** After Windows repaints the game window, or the
  window moves, the map view is restored from the emulated screen, only inside
  the game window. Nothing is ever drawn onto the desktop.

### Performance

* The 8-bit screen is converted to 32-bit pixels with a lookup table and copied
  to the window with `BitBlt`.
* The game sends thousands of tiny tile updates per second. With
  `batch_updates=1` (default) they are collected as changed 32x32 cells and sent
  to the game window once per display refresh from a helper thread, merged into
  a few rectangles. The game's own thread then only draws into memory.
* **Small levels in a large window.** When a level's map is narrower than the
  window's map buffer, the game places the buffer at a negative origin, and
  TileEngine's `CMapSurface::ScrollRelative` then refuses every later scroll
  (it rejects negative origins). The view moved past the buffer: strips of
  wrong map at the start of the level and no scrolling down. With
  `fix_narrow_maps=1` (default) ddraw.dll removes those two sign checks in
  memory, only if the code bytes match.
* **Maps smaller than the window (crash).** The map buffer is sized from the
  view (view / 32 px + a 2-tile margin). In 1998 no screen gave a buffer larger
  than a map; a 2100x1260 view gives 68x42 tiles, more than the first
  terrorist mission (58x56) or the last SWAT mission (60x40). TileEngine's
  `CMapSurface::DrawTileRow` then reads tiles past the map rows and past the
  end of the map, and the game crashed when such a level started. With
  `fix_narrow_maps=1` ddraw.dll hooks `CViewPort::Resize` and limits the view
  to the map, so the buffer is never larger than it; the rest of the map
  window is painted black.
* **Game speed.** The game paces itself with 50-80 ms window timers. Windows
  10/11 deliver them in ~15.6 ms steps (50 ms becomes 62.5 ms), so the game ran
  at about 80% speed; `timeBeginPeriod` no longer helps with window timers. With
  `exact_timers=1` (default), timers of 20 ms or more get a fast real Windows
  timer whose ticks are passed on only when the game's interval has elapsed:
  the average rate is exact and every tick is still a normal `WM_TIMER`.
* Re-created palettes with unchanged colours no longer force a full redraw.
* `perf=1` (with `log=1`) writes a timing line per second to `ddraw.log`.

### Diagnostics

With `log=1`, `ddraw.log` records surfaces, palettes, colour keys and GDI
drawing on the game windows. Pressing Ctrl+F11, or creating an empty file
`ddraw_dump.req` in the game folder, writes every surface as a BMP into
`ddraw_dump\`.

Full decompilation and recompilation of `SWAT.exe` (4 MB of 1998 MFC code) is
not practical. Instead, the replaced pieces are built from source here, and
the binary changes are small, documented and verified byte patches.

## One-time step: remove the old compatibility flags

`swat2-install.exe` does this for you. By hand:

`SWAT.exe` has the compatibility flags **"Reduced color mode (16-bit)"** and
**"Windows XP SP3"** set. They turn the slow emulation back on, so remove them:

Right-click `SWAT.exe` → Properties → Compatibility → untick everything → OK.

Or run in PowerShell:

```powershell
Remove-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows NT\CurrentVersion\AppCompatFlags\Layers' -Name '<game folder>\SWAT.exe'
```

## Rebuilding / re-applying

```bat
src\ddraw\build.bat "<game folder>"                 :: builds ddraw.dll and copies it there (needs VS 2019+ C++)
src\installer\build.bat                             :: builds tools\swat2-install.exe with that ddraw.dll inside
tools\swat2-install.exe "<game folder>"             :: installs everything (safe to re-run)
tools\swat2-install.exe "<game folder>" --uninstall
```

`python tools\patch_binaries.py "<game folder>" [--revert]` does only the
byte patches. You can also `git checkout` the baseline commit.

## Troubleshooting

Set `log=1` in `ddraw.ini` and check `ddraw.log`. If Steam's "verify files"
restores `TileEngine.dll`, run `swat2-install.exe` again.
