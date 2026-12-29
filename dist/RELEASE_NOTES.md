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

- **Blocked castle pathfinding and decoration obstacle fixes**:
  - When a placed decoration or wall completely blocks the path to a target (or traps you in an enclosed spot), navigation now announces `"Path blocked"` (localized in all 15 languages) and pauses the audio beacon instead of silently steering straight into the obstacle, then automatically resumes if the blockage clears.
  - Increased the 4-cardinal A* search budget so long castle detours around placed decorations find the open route instead of giving up early.
  - Saved NPC standing spots (`npc_interact_points.txt`) are now checked for live walkability so placing a decoration on an old spot automatically reroutes to an open side of the NPC instead of stalling.
  - Surrounded targets and blocked fixed standing spots (such as the Menagerie or Reliquary) now properly report as blocked instead of routing to an un-interactable tile outside the decorations.
