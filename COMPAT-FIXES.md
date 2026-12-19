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

Full decompilation and recompilation of `SWAT.exe` (4 MB of 1998 MFC code) is
not practical. Instead, the replaced pieces are built from source here, and
the binary changes are small, documented and verified byte patches.

## Required one-time step: remove the old compatibility flags

`SWAT.exe` has the compatibility flags **"Reduced color mode (16-bit)"** and
**"Windows XP SP3"** set. They turn the slow emulation back on, so remove them:

Right-click `SWAT.exe` → Properties → Compatibility → untick everything → OK.

Or run in PowerShell:

```powershell
Remove-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows NT\CurrentVersion\AppCompatFlags\Layers' -Name 'D:\SteamLibrary\steamapps\common\Police Quest - SWAT 2\SWAT.exe'
```

## Rebuilding / re-applying

```bat
src\ddraw\build.bat                 :: builds and installs ddraw.dll (needs VS 2019+ C++)
python tools\patch_binaries.py      :: applies the byte patches (safe to re-run)
python tools\patch_binaries.py --revert
```

To uninstall everything, delete `ddraw.dll` and run the revert command. You
can also `git checkout` the baseline commit.

## Troubleshooting

Set `log=1` in `ddraw.ini` and check `ddraw.log`. If Steam's "verify files"
restores `TileEngine.dll`, run `tools\patch_binaries.py` again.
