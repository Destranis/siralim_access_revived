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

Press F1 in-game to hear all mod keys. The README installed next to the mod has the full list.

## What's new

- **Fixed Divination Candle `"Item 1"` loop:** Completing the Divination Candles project no longer causes the mod to lock onto the Divination Candle world object and repeat `"Item 1"` whenever you walk up or down. The legacy menu detector now excludes all world props, NPCs, decorations, and POIs via GameMaker's object hierarchy (`object_is_ancestor`).
- **Full-game realm object audit (+56 navigable objects, 351 total):** Added every previously missing genuine interactive object across Realms, Nether Portal sub-rooms, and Boss rooms, all localized across all 15 supported languages:
  - **Realm & quest/buff objects:** Divination Candle (Shrine), Knight, Grimoire Page, Sorcery Bookshelf, Meteor, Small Shipwreck, Orange/Pink/Yellow Tree Fruit, and Dungeon Well.
  - **Boss-room story & final boss objects:** King of Nex, Damaos, and Hebron.
  - **Nether Portal sub-rooms:** All 43 Nether sub-room NPCs, tavern cats (Arya, Bud, Rudy, Sami), Fortune Teller, Miser, Kejal, Pristine/Gore/Forgotten/Final/Gauntlet/Random/Valve Chests, Pandemonium Statue, Valves, Nether Debris, and lootable tavern Vases.
