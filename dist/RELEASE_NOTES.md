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

- **In-game Mod Settings menu (`F2`):** Press `F2` anywhere in the game to open Mod Settings without affecting the game behind it (all keys are isolated from the game while open; `Escape` or `F2` closes). Settings are saved automatically to `siralim_access_config.ini` in your game folder and localized across all 15 supported languages:
  - **Navigation beacon volume (`0%`–`100%`):** Adjust with `Left`/`Right` (`5%` steps), `Shift+Left/Right` or `PageUp`/`PageDown` (`10%` steps), `Home` (`0%` Muted), `End` (`100%`), or `Delete` (reset to `50%`). Plays an immediate preview beep as you adjust.
  - **Rebindable mod hotkeys:** Rebind all 15 mod actions (including `Open Mod Settings` itself) to any single key or `Ctrl`/`Shift`/`Alt` combo, with automatic conflict handling (swapping with `Open Mod Settings` so you can never lock yourself out), per-key reset (`Delete`), two-step full reset, and dynamic `F1` help that speaks your current bindings.
  - **Reliable hotkey detection:** Gameplay mod hotkeys now use the same Win32 `WM_KEYDOWN` path as key capture so synthetic/laptop `Fn` keys, Numpad navigation keys, and screen-reader pass-through keys trigger reliably.
- **Fixed untranslated debuff, buff, and game macro names in Chinese and all non-English languages:** Tokens such as `{CONDNAME_DEBUFF_CURSED}`, `{CONDNAME_DEBUFF_POISON}`, `{CONDNAME_BUFF_ARCANE}`, `{CONDDESC_*}`, `{ACTION_*}`, `{RACE_*}`, `{GOD_*}`, `{SPEC_*}`, `{RELIC_*}`, `{STAT_*}`, `{RES_*}`, `{CLASS_*}`, and `{SPELL_*}` are now resolved natively through the game's own `process_all_macros` / `process_complex_macros` pipeline instead of falling back to English text. Also fixed multi-word race tokens such as `{RACE_Diabolic Horde}`.
