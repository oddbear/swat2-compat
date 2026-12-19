# SWAT 2 compatibility layer for modern Windows

Makes *Police Quest: SWAT 2* (1998) run properly on a normal 32-bit-colour
Windows 10/11 desktop, with correct colours, a correctly drawn map and working
intro movies, without compatibility modes or 256-colour emulation.

It consists of:

* **`ddraw.dll`** – a small software DirectDraw built from the source in
  `src/ddraw/`. It gives the game the 8-bit palettized surfaces it expects,
  converts them with the game's palette and draws them into the game window.
  It also registers the Indeo video/audio codecs that ship with the game, for
  the game process only.
* **`tools/patch_binaries.py`** – two verified byte patches to the game's
  `TileEngine.dll` that skip its "8-bit display required" check and the
  "performs best in 640x480" message box. The script only changes files whose
  bytes match exactly and can undo its changes with `--revert`.
* **`ddraw.ini`** – settings (logging, codecs, colours, fullscreen).

**No game files are included.** You need your own copy of the game (tested
with the Steam release). This project is not affiliated with or endorsed by
the owners of *Police Quest* or *SWAT 2*.

## Install

1. Copy `ddraw.dll` and `ddraw.ini` into the game folder (next to `SWAT.exe`).
2. Apply the patches (needs Python 3):

   ```bat
   python tools\patch_binaries.py "<game folder>"
   ```

3. Remove any compatibility mode from `SWAT.exe` (Properties → Compatibility →
   untick everything). The Steam release sets "Reduced color mode" and
   "Windows XP SP3", which turn the slow emulation back on.
4. Start the game.

To uninstall, delete `ddraw.dll` and `ddraw.ini` and run
`python tools\patch_binaries.py "<game folder>" --revert`.

## Build

Requires Visual Studio 2019 or later with the "Desktop development with C++"
workload:

```bat
src\ddraw\build.bat "<game folder>"
```

This builds `ddraw.dll` into the repository root and, if a folder is given,
copies it there.

See [COMPAT-FIXES.md](COMPAT-FIXES.md) for what was wrong, how each problem
was fixed, settings and troubleshooting.

## License

[MIT](LICENSE)
