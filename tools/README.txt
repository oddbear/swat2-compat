SWAT 2 compatibility layer for modern Windows
https://github.com/oddbear/swat2-compat

INSTALL
  1. Close the game.
  2. Double-click swat2-install.exe.
  3. Start the game as usual (from Steam is fine).

  The installer finds the game by itself (or asks for the folder), applies
  the fixes and removes the old compatibility settings on SWAT.exe. It is
  safe to run again, for example after Steam's "verify files".

UNINSTALL
  Run from a command prompt:  swat2-install.exe --uninstall

ALSO INCLUDED (optional)
  The installer also copies these into the game's tools folder.

  Swat2SaveEditor.exe  Edit saved games: funds, officer/terrorist status,
                       health and gear. Close the game first. A .bak copy
                       of the save is kept.
  missions.ps1         Make any mission playable, for testing. Close the
                       game, then in PowerShell, in the game folder:
                         powershell -ExecutionPolicy Bypass -File tools\missions.ps1 -UnlockAll
                       -Restore undoes it. See the website for more.

No game files are included. Not affiliated with the owners of Police Quest
or SWAT 2. MIT licence.
