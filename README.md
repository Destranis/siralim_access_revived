# Siralim Access Revived

A screen reader accessibility mod for **Siralim Ultimate** (Steam, Windows 64-bit).
Menus, dialogs, battles, quests, tutorials, character sheets, the teleporter and dungeon
navigation are spoken directly from the game's own data through your screen reader (NVDA, ZDSR, JAWS and others, via
[Prism](https://github.com/ethindp/prism)), with no OCR.
In the overworld and in realms you can pick a point of interest (chests, shrines, portals,
NPCs, ...) and the mod navigates you there with a stereo audio beacon and pathfinding around
walls. The beacon plays only while you are navigating; there are no other sounds.

## Installing

1. Download **SiralimAccessMod-Setup.exe** from the
   [latest release](https://github.com/Destranis/siralim_access_revived/releases/latest).
2. Close the game and run the installer. It finds your Siralim Ultimate folder through Steam.
3. Start your screen reader, then launch the game. You will hear "Siralim accessibility mod version … loaded".

To update, run the installer again: on every start it checks GitHub for the newest version, tells you
whether you need to update, and offers to download and install it. To uninstall, use
Windows Settings, Apps, Installed apps, "Siralim Ultimate Accessibility Mod".

Prefer a manual install? Each release also has a zip. Copy `version.dll` and `prism.dll`
into the game folder.

The full hotkey list and what is supported are in [dist/README.txt](dist/README.txt)
(also installed next to the mod, and spoken in-game with F1).

Found a bug? Press F12 in-game to turn on the debug log, reproduce the problem, and attach
`accessibility_proxy.log` from the game folder to an
[issue](https://github.com/Destranis/siralim_access_revived/issues).

## macOS (Steam)

The Steam version for macOS is supported with the Apple silicon (arm64) build of the game.

1. Install the Xcode command line tools and CMake (`brew install cmake`).
2. Run `src/install-mac.sh`. It builds the mod and Prism and installs into the Steam game in place:
   it adds `libsiralimaccess.dylib` and `libprism.dylib` next to the game binary, makes the arm64
   binary load the mod (an `LC_LOAD_DYLIB` entry), re-signs the game copy and puts it back. No
   second copy of the game is kept. To restore the original game, use Steam: right-click Siralim
   Ultimate > Properties > Installed Files > Verify integrity of game files.
3. Start VoiceOver first (or leave it off to hear the mod through AVSpeech), then launch Siralim
   Ultimate from Steam. The mod starts about 8 seconds after launch instead of 15, so the first-run
   language screen is read as soon as it appears.

Speech hotkeys: `F3` switches between VoiceOver and AVSpeech, `F4` / `Shift+F4` change the voice,
`F6` / `Shift+F6` change the rate. The F2 Mod Settings menu has rows for the speech engine, voice
and rate. All of them are saved in `siralim_access_config.ini` and can be rebound in F2. On
macOS, pressing any key stops the current announcement and drops the text still queued; text
queued without a key press continues to queue as usual.

The mod log is in the game container at
`~/Library/Containers/com.thylacinestudios.siralimultimate/Data/Library/Application Support/SiralimAccess/accessibility_proxy.log`.
Set `SIRALIM_DEBUG=1` when starting the game binary to turn on the debug log.

## Contributing

The mod is open source. If you want to look at the code or help, see
[CONTRIBUTING.md](CONTRIBUTING.md).

## License

MIT, see [LICENSE](LICENSE). `redist/prism.dll` and `src/prism/` come from
[Prism](https://github.com/ethindp/prism) v0.18.4 (MPL-2.0); its notices are in
[redist/prism-LICENSES.txt](redist/prism-LICENSES.txt).
