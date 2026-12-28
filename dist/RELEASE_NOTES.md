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

- **Rebindable on-demand detail sections (`Ctrl+1`–`Ctrl+4`, `Ctrl+0`):** Normal arrowing continues reading everything in full, and you can now jump straight to a single section of long readouts at any time. All 5 keys are rebindable in `F2` Mod Settings, persisted in `siralim_access_config.ini`, and localized across all 15 supported languages:
  - **Blacksmith, Enchanter, Inventory, Artifacts, and Shops:** `Ctrl+1` reads Description / Tooltip (or Artifact stats & slots), `Ctrl+2` reads Quantity / Tier / Owner, `Ctrl+3` reads Cost and owned currency, and `Ctrl+4` reads the Item Name.
  - **Creature Sheets, Bestiary, Summoning Brazier, Battle Inspect, Level Match, Menagerie, and Fusion:** `Ctrl+1` reads Identity (name, level, class, race, personality), `Ctrl+2` reads Traits, `Ctrl+3` reads Stats in one block, and `Ctrl+4` reads Extra info (source, knowledge/mana, artifact, spell gems, buffs/debuffs/minions).
  - **`Ctrl+0`:** Lists which detail sections are available on the current screen, announcing your actual bound keys.
  - Also fixed `siralim_access_config.ini` key parsing so bindings using the `0` key (such as `Ctrl+0`) save and reload properly.
- **Fixed Summoning Brazier stopping speech after several opens:** The game creates a new `obj_library_beastiary` instance each time the Summoning Brazier is opened while leaving older hidden instances (`showme=0`) alive. The mod's previous 8-instance scan cap missed the visible instance starting on the 9th open; it now scans backwards from the newest instance so the Brazier (and multi-bookshelf Library rooms) keep reading reliably no matter how many times you open them.
- **Fixed Decorations Menu not reading items:** `obj_decorationmenu` stores `menuSelected` as an array indexed by submenu `state` (`menuSelected[state]`), which previously locked speech onto item 1 (`Add Decoration`). The Decorations Menu now reads every item as you navigate, announces the `Add Decoration` and `Reset Castle Layout` submenus cleanly, speaks `"current"` on the active walk-speed option, and yields during Rename Castle text input.
