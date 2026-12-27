## Installing

1. Download **SiralimAccessMod-Setup.exe** below.
2. Close the game and run the installer. It finds your Siralim Ultimate folder through Steam.
3. Start NVDA, then launch the game. You will hear "Siralim accessibility mod version ... loaded".

Already have the mod? Just run the new installer; it updates the old version in place.

Prefer a manual install? Download the zip and copy `version.dll`, `Tolk.dll` and
`nvdaControllerClient64.dll` into your Siralim Ultimate game folder.

Press F1 in-game to hear all mod keys. The README installed next to the mod has the full list.

## What's new

- Blacksmith socketing and unsocketing costs: empty slots in the Socket slot picker now announce
  their exact Brimstone cost (`100` to `25000`), Unsocket now announces its `1000` Brimstone cost
  on unsocketable slots, and the Socket material/gem/stone picker now announces Brimstone cost
  right after the item name and quantity instead of after the long description.
- Cleaner Blacksmith stage transitions: entering the slot picker no longer drops Slot 1's label,
  and returning after socketing immediately reads the newly socketed stat without a stale empty
  slot or stale cost.
- Artifact contents across all artifact views: viewing artifacts before upgrading, socketing, or
  unsocketing at the Blacksmith, browsing `Items -> Artifacts`, equipping an artifact from
  `Creatures -> Equip Artifact` (including stat comparisons), inspecting a creature's equipped
  artifact slot, and opening the `View Artifact` popup now announce the artifact's tier, all
  filled stats/traits/spells, and empty slots.
