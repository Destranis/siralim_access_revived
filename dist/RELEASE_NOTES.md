## Installing

1. Download **SiralimAccessMod-Setup.exe** below.
2. Close the game and run the installer. It finds your Siralim Ultimate folder through Steam.
3. Start your screen reader, then launch the game. You will hear "Siralim accessibility mod version ... loaded".

Already have the mod? Just run your existing installer—it checks for updates automatically and
offers to download and install this release. Or download and run the installer below to update
in place.

Prefer a manual install? Download the zip and copy `version.dll` and `prism.dll`
into your Siralim Ultimate game folder. `Tolk.dll` and `nvdaControllerClient64.dll` from older
versions are no longer used and can be deleted.

Press F1 in-game to hear all mod keys, or F2 to open Mod Settings. The README installed next to the mod has the full list.

## What's new

- **Fixed Achievements browser navigation (`obj_achievemenu`).** Previously, pressing Up/Down (or W/S / D-pad) inside an opened achievement category also triggered the underlying menu's category switcher, jumping across categories and cutting off speech before you could read past the first achievement. Up/Down (including remapped movement keys and controller D-pad/left stick) now step cleanly through every achievement in the opened category while Q/Escape returns to the 11-category list.
- **Cleaner Achievements readouts and paging.** The category name is now spoken once when opening a category instead of repeating on every item, Left/Right page flips speak the page number and first achievement as one uninterrupted announcement, PageUp/PageDown jump by 9 achievements (1 page), the visual page stays synchronized as you scroll across page boundaries, and empty categories announce cleanly instead of staying silent.
