Siralim Ultimate Accessibility Mod
===================================

Play Siralim Ultimate with a screen reader. Menus,
dialogs, battles, quests, tutorials, character sheets, teleporter
details, and dungeon navigation are spoken directly from the game
without OCR. In the overworld and in realms you can pick a point of
interest (chests, shrines, portals, NPCs, ...) and the mod navigates
you there: a stereo audio beacon plays while you are navigating, and
built-in pathfinding steers it around walls. There are no sounds when
you are not navigating. The mod does not modify any game files.

Requirements:
- Siralim Ultimate on Steam (Windows 64-bit)
- A screen reader: NVDA, ZDSR, JAWS, or another one supported by the
  Prism speech library. With no screen reader running, the mod speaks
  with a Windows voice.


INSTALLATION
============

Easiest: the installer
1. Download SiralimAccessMod-Setup.exe from the latest release:
   https://github.com/Destranis/siralim_access_revived/releases/latest
2. Close the game, run the installer, and follow the steps. It finds
   your Siralim Ultimate folder through Steam automatically (you can
   change it on the folder page if needed).
3. Start your screen reader first, then launch Siralim Ultimate through Steam.
   You should hear "Siralim accessibility mod version ... loaded".

To update later, just run any copy of the installer you have. Each
time it starts, it checks online for the newest version, tells you
whether your mod needs updating, and asks before installing. If a
newer version exists, it offers to download and start it for you.

Manual install (zip)
1. Copy these 2 files from the zip into your Siralim Ultimate game
   folder:
   - version.dll
   - prism.dll

   To find your game folder in Steam: right-click Siralim Ultimate,
   choose Properties, Installed Files, then Browse. Usually:
   C:\Program Files (x86)\Steam\steamapps\common\Siralim Ultimate
2. Start your screen reader first, then launch Siralim Ultimate through Steam.


HOTKEYS (the game's own controls continue to work normally)
===========================================================

General and Help:
- F2: Open in-game Mod Settings (adjust navigation beacon volume and
  mode, turn controller support on or off, and rebind all mod hotkeys
  and controller buttons; saved to siralim_access_config.ini in the
  game folder)
- F1: Speak all current mod keybindings
- F12: Toggle debug logging (writes accessibility_proxy.log in the
  game folder)

Navigation and Exploration (active during overworld/dungeon movement):
- Right bracket (]): Select the next point of interest (the list is
  sorted nearest first), speak its name, direction and distance, and
  start navigating to it
- Left bracket ([): Same, for the previous point of interest
- Minus (-): Navigate to the closest point of interest in the
  current category
- Ctrl + Right bracket (Ctrl+]): Next category filter (All, Quest
  targets, Exits, NPCs, Chests, ...). Changing the category stops
  navigation. Quest targets lists what your unfinished quests need:
  objects to collect or use, enemies to defeat, portals, altars, and
  the people to talk to in the castle.
- Ctrl + Left bracket (Ctrl+[): Previous category filter
- Backslash (\): Re-announce the current point of interest, its
  distance and direction, and which way you are facing
- Backspace: Stop navigation (Escape opens the game menu as usual)

While navigating, the default Stereo beacon beeps until you arrive:
stereo panning tells you east or west (left = west, right = east),
pitch tells you north or south (higher = north, lower = south), and
the beeps get faster as you get closer. Around walls it points to the
next corner of the path instead of straight at the target. Arrival is
announced.

For mono audio or speaker play, you can switch Beacon mode in F2 Mod
Settings to "Mono, turn tones": continuous beeping turns off, spoken
turn prompts switch to direction-first with step counts (for example,
"south 4"), and 3 ascending tones play at 3, 2, and 1 steps before
each turn and before arriving.

Party, Quests, Realm, and Menus:
- Equals (=): Read party creature stats
- Ctrl + Equals (Ctrl+=): Read active temporary realm effects
  (with duration and condition descriptions)
- Apostrophe ('): Re-read current quest and objective
- Ctrl + Apostrophe (Ctrl+'): Re-read the last tutorial popup
- Semicolon (;): Read the active menu or teleporter information panel
  (biome, god, enemy level, instability, realm properties, and resources)

On-Demand Detail Sections (rebindable in F2 Mod Settings):
Arrowing still reads everything in full. On screens with long readouts
(Blacksmith, Enchanter, Inventory, Artifacts, Shops, Creature Sheets,
Bestiary, Summoning Brazier, Battle Inspect, Level Match, Menagerie,
and Fusion), you can jump straight to a single section at any time:
- Ctrl + 1: Description / Tooltip (or Creature Identity: name, level,
  class, race, personality)
- Ctrl + 2: Quantity / Tier / Owner (or Creature Traits)
- Ctrl + 3: Cost and owned currency (or Creature Stats in one block)
- Ctrl + 4: Item Name (or Extra info: source, knowledge/mana, artifact,
  spell gems, buffs/debuffs/minions)
- Ctrl + 0: Announce which detail sections are available on the current
  screen (speaks your actual rebound keys)

Screen-Specific Reading Controls:
- Tutorial popups: Up/Down (or W/S) steps paragraph by paragraph,
  Left/Home (or A) jumps to the full tutorial, Space/Right (or D)
  re-reads the current paragraph.
- Achievements browser: Up/Down (or W/S and remapped keys) steps
  through every achievement in the opened category as one list ("N of
  total"), PageUp/PageDown jump a full page (9 items), Home/End jump
  to the first or last, Space re-reads, and Left/Right (or A/D) flip
  pages. Press Q/Escape to return to the category list.
- God Blessings (God Altar, or E on a god in Codex, Blessings of the
  Gods): Up/Down (or W/S) steps through each unlocked blessing,
  Home/End jump, Space re-reads, Left/Right change pages.
- Battle History / Combat Log: Up/Down (or W/S) moves entry by entry,
  Left/Right or PageUp/PageDown jumps pages, Home/End jumps to the
  first or last entry.
- Notifications (F in the overworld, or Escape Menu -> Notifications):
  Opens at the newest notification and marks unread entries as "New".
  Up/Down (or W/S) steps through notifications, Left/Right or
  PageUp/PageDown jumps 5 at a time, Home/End jumps to the newest or
  oldest, Space re-reads, and F or Q closes the screen.


CONTROLLER
==========

The mod works with any controller the game supports: Xbox, PlayStation,
Nintendo Switch Pro, Steam Input and most generic controllers. It reads
the controller the same way the game does, and speaks button names the
way they are printed on your controller (for example RB, R1 or R). The
mod announces when a controller is connected or disconnected. The
names below are for an Xbox controller; on PlayStation, LT is L2, LB
and RB are L1 and R1, View is Share and Menu is Options. On Nintendo,
LT is ZL, LB and RB are L and R, View is Minus and Menu is Plus.

Menus, battles, dialogs and the mod's own reading screens (tutorials,
battle history, notifications, achievements, blessings) follow the
D-pad and the left stick, exactly like the arrow keys.

The game never uses the shoulder buttons, the triggers, View, Menu or
the stick clicks, so the mod uses them. Holding LT turns on the "mod
layer": while LT is held the game ignores the controller, so LT can
be combined with any button, including A, B, X, Y and the D-pad, without
the game reacting. The game gets the controller back once you let go
of every button.

Walking and menus use the D-pad and the left stick, as in the game.
The game would also walk with the right stick; the mod takes the right
stick over for reading information instead. Holding a direction in a
menu scrolls calmly (one item at a time) so every item is spoken.

Default controller buttons:
- RB / LB: Next / previous point of interest
- LT + RB / LT + LB: Next / previous category
- RT: Closest point of interest in the current category
- Right stick up: Current quest
- Right stick right: Read party stats
- Right stick down: Realm effects
- Right stick left: Read the active menu information
- Right stick click: Current point of interest and facing
- Left stick click: Stop navigation
- LT + B: Re-read the last tutorial
- LT + D-pad up, right, down, left: Detail sections 1, 2, 3 and 4
- LT + A: List the detail sections on this screen
- LT + View: Speak all keyboard and controller bindings
- LT + Menu: Open or close Mod Settings

In Mod Settings: D-pad or left stick moves, left and right change
values, A selects or rebinds, X resets the controller button of the
selected action to its default, and B closes. To rebind with the
controller, press A on an action, then press the new button, or hold LT
together with another button for a combination. A, B, X, Y and the D-pad
can only be used together with LT, because the game uses them. Press B
alone to cancel. The "Controller support" setting turns all controller
hotkeys off or on (Mod Settings itself always works with the controller).

If you turned off "Gamepad Support" in the game's own Controls options,
the mod leaves the controller alone too.


WHAT IS SUPPORTED
=================

- Title menu, Save slots, Language picker, and Specialization chooser
- Main Menu and Options submenus (with live setting values)
- Character Menu right-hand panels: Status (name, specialization,
  play time, Fortune, Realm Item Bonus), Projects (progress, required
  items, creature parts, arcane dust, cancel confirm), Gods/Favor
  (ranks and XP), Bounties (target, depth, guild, runes), Guild
  Reputation (all 5 guilds), and Achievements summaries
- Character sub-screens: Perks, Anointments, Mastery, and the
  Achievements browser
- Creatures Menu and Creature Sheets: stats, classes, races,
  personalities with stat-growth descriptions (40% / 20% / neutral),
  traits, artifacts, relics, spell gems, and macros
- Inventory, Blacksmith (Forge and Upgrade), Spell Gem Crafting and
  Equipping, Bestiary (Stats, Lore, Knowledge), Codex, Blessings,
  and Artifact/Reward boxes
- Teleporter (Realm Selector): real realm names, depth, instability,
  biome god, enemy level, and visible realm properties
- Battles: turn/action menus, spell book, target selection, creature
  inspection (stats, stat changes, buffs/debuffs, traits, personality),
  damage/healing floating text, battle log messages, and victory screen
- NPC question popups, Save Game, Cloud Storage (import / export /
  Cloud ID), and the corrupt save warning
- Summoning, Fusion, and the Menagerie (deposit, withdraw, groups,
  release, lock)
- Blacksmith (brand, salvage, etch), Enchanter (transmute, enchant,
  disenchant), Nether Stones, Resource Conversion, and Transmogrify
- Endgame: Gate of the Gods, Fame, Godforge, Reliquary, Anointments,
  Divination Candle, Bounties and Runes, Projects, Arena draft, and
  Tavern Brawl bans
- Macros, Item Sets, Hotkey bindings, Ironman / Menagerie Duel /
  Battle Effect toggles, and the Quest Log
- Cosmetics (skins, wardrobe, accessories, titles), Card Album,
  Credits Book, Library books, Vendor shop, and Decoration Mode
- Gambling Dwarf minigames: Keno, Scratch Card, Board Game, and Slots
- Overworld/Realm navigation to points of interest with the stereo
  beacon and wall-avoiding pathfinding (sound plays only while
  navigating)


UNINSTALLING
============

If you used the installer: open Windows Settings, Apps, Installed
apps, and uninstall "Siralim Ultimate Accessibility Mod".

If you installed manually: delete version.dll and prism.dll from
your Siralim Ultimate game folder.


TROUBLESHOOTING
===============

- No speech: Make sure prism.dll is in the game folder next to
  version.dll. The "Speech:" lines in accessibility_proxy.log in the
  game folder say which screen reader the mod uses.
- A Windows voice speaks instead of your screen reader: Start the
  screen reader. The mod switches to it within a few seconds.
- Need to report a bug: Press F12 in-game to turn on debug logging,
  reproduce the issue, and share accessibility_proxy.log from your
  game folder.
- Safe proxy design: version.dll is a standalone static DLL proxy and
  does not modify SiralimUltimate.exe or any game files.
