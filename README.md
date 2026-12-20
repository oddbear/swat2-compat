# SWAT 2 compatibility layer for modern Windows

Makes *Police Quest: SWAT 2* (1998) run properly on a normal 32-bit-colour
Windows 10/11 desktop, with correct colours, a correctly drawn map and working
intro movies, without compatibility modes or 256-colour emulation.

## Install

1. Download **`SWAT2-compat-<version>.zip`** from the
   [latest release](https://github.com/oddbear/swat2-compat/releases/latest)
   and unzip it anywhere.
2. Close the game, then double-click **`swat2-install.exe`**.
3. Start the game as usual (from Steam is fine).

The installer finds the game by itself: in its own folder, the folder above
it, or your Steam libraries. If it can't, it asks you for the folder. It
needs no admin rights and nothing else installed. It:

1. applies two verified byte patches to the game's `TileEngine.dll`, which
   skip its "8-bit display required" check and the "performs best in 640x480"
   message box. It only changes bytes that match exactly, so an unknown game
   version is left alone;
2. copies `ddraw.dll` into the game folder (a `ddraw.dll` that isn't this
   one is kept as `ddraw.dll.bak`) and `ddraw.ini` (an existing one is kept);
3. removes the compatibility settings the Steam release puts on `SWAT.exe`
   ("Reduced color mode", "Windows XP SP3"), which turn the slow emulation
   back on.

It is safe to run again, for example after Steam's "verify files" restores
`TileEngine.dll`. To uninstall, run `swat2-install.exe --uninstall` (the
compatibility settings are not put back).

The zip also has the save editor and `missions.ps1` (see below); the
installer copies them into the game's `tools` folder.

**No game files are included.** You need your own copy of the game (tested
with the Steam release). This project is not affiliated with or endorsed by
the owners of *Police Quest* or *SWAT 2*.

## What's in the repository

* **`ddraw.dll`** – a small software DirectDraw built from the source in
  `src/ddraw/`. It gives the game the 8-bit palettized surfaces it expects,
  converts them with the game's palette and draws them into the game window.
  It also registers the Indeo video/audio codecs that ship with the game, for
  the game process only.
* **`ddraw.ini`** – settings (logging, codecs, colours, fullscreen).
* **`src/installer/`** – the installer, with `ddraw.dll` and `ddraw.ini`
  built into it. `tools/patch_binaries.py` does the byte patches alone, with
  Python.
* **`tools/missions.ps1`** – shows or changes which missions the game lists as
  playable, to start any level for testing.
* **`tools/SaveEditor/`** – the save editor.

## Play any mission (for testing)

The game lists every mission you have finished in its mission list; it keeps
that record in `swat.ini`. `tools\missions.ps1` changes the record, so you can
start any level. Close the game first, then in PowerShell, in the game folder:

```powershell
powershell -ExecutionPolicy Bypass -File tools\missions.ps1              # show
powershell -ExecutionPolicy Bypass -File tools\missions.ps1 -UnlockAll   # all 30 missions
powershell -ExecutionPolicy Bypass -File tools\missions.ps1 -Unlock S5,T1-T3
powershell -ExecutionPolicy Bypass -File tools\missions.ps1 -Restore     # undo
```

`S1`–`S15` are the SWAT campaign, `T1`–`T15` the terrorist campaign. The
first change saves `swat.ini.missions-backup`; `-Restore` puts the mission
record back and leaves your other settings alone. Saved games are not touched.

## Save editor

`Swat2SaveEditor.exe` (on the releases page; source in `tools/SaveEditor`)
edits a saved game (`save\*.ssg`) from either campaign:

- campaign funds
- SWAT campaign, the officers: suspended, recuperating, terminated, arrested,
  deceased, health; pay, age, years of service; marksmanship, cross-training
  and certifications
- terrorist campaign, the Five Eyes members: isolated, recuperating,
  incarcerated, maimed, deceased, health (30 or less is "disabled"); pay,
  age; hand gun, automatic rifle, sniper rifle, grenade, explosives, booby
  trap and hand-to-hand skills
- gear, for one unit or many at once: select units in the list (Ctrl or
  Shift for several, or "Select all shown" after a search such as
  `Available`), pick a kind of item and press Give or Take away. The kinds
  are the items found in your saves (weapons, body armor, gas masks,
  grenades, tools). Single items can be taken away in the unit's gear list.

"Reinstate" clears every status that keeps a unit from missions and restores
full health; "Reinstate all" does it for everyone. Open a save, change it,
press Save. The first save keeps the original as `<name>.ssg.bak`. Load the
save in the game afterwards.

Values are changed in place. Gear changes rewrite the file: new items are
added to the save's item list with their own ids, and the references after
it are renumbered. The editor reads the whole file first; if any part of it
is not understood, gear can't be edited in that save.

To build it: `dotnet publish tools\SaveEditor -c Release -r win-x64
--self-contained -p:PublishSingleFile=true` (.NET 10 SDK).

## Build

Requires Visual Studio 2019 or later with the "Desktop development with C++"
workload (the second line builds `tools\swat2-install.exe`, which
contains the `ddraw.dll` built by the first):

```bat
src\ddraw\build.bat "<game folder>"
src\installer\build.bat
```

This builds `ddraw.dll` into the repository root and, if a folder is given,
copies it there.

See [COMPAT-FIXES.md](COMPAT-FIXES.md) for what was wrong, how each problem
was fixed, settings and troubleshooting.

## License

[MIT](LICENSE)
