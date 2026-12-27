## Installing

1. Download **SiralimAccessMod-Setup.exe** below.
2. Close the game and run the installer. It finds your Siralim Ultimate folder through Steam.
3. Start NVDA, then launch the game. You will hear "Siralim accessibility mod version ... loaded".

Already have the mod? Just run the new installer; it updates the old version in place.

Prefer a manual install? Download the zip and copy `version.dll`, `Tolk.dll` and
`nvdaControllerClient64.dll` into your Siralim Ultimate game folder.

Press F1 in-game to hear all mod keys. The README installed next to the mod has the full list.

## What's new

- Obstacle-avoiding navigation: pathfinding now routes cleanly around NPCs, castle decorations,
  furniture, and solid interactables (not just walls) using live collision checks, refreshes
  obstacles as you move so wandering NPCs and broken objects stay accurate, and announces
  detour turns immediately when an obstacle blocks your path.
- Multi-tile interactables: navigation now targets the full collision footprint of multi-tile
  objects (such as the Tome of Credits, Wardrobe, Mailbox, Summoning Brazier, Teleportation
  Shrine, and Realm Shrines), stopping cleanly on an interactable edge instead of pulling you
  into the solid object.
- Accurate arrival facing and `\` readout: fixed player facing detection so arrival prompts
  ("Face north/south/east/west and interact") and the `\` status readout always announce the
  true direction, and removed awkward "Face here" announcements when already on the target.
- Castle navigation polish and Menagerie creatures: deduplicated Everett (removing the stray
  "Customizable NPC" duplicate), switched castle decoration names to the game's live lookup
  (fixing "Tome of Credits" and other castle stations across all 15 languages), and added your
  party creatures resting in the Menagerie to navigation so you can walk straight to them and
  interact.
