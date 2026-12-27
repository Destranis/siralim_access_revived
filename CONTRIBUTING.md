# Contributing

## How it works

`version.dll` is a proxy for the Windows `version.dll`. The game loads it from its own folder; it
forwards every real call to the system DLL and, once the GameMaker runtime is up, reads the game's
live instance variables and calls the game's own scripts (for example `lcz` for localized text) on
the game thread. Nothing in the game's files is modified.

Each screen is described as an immediate-mode recipe on a small accessibility kernel (a graph of
focusable nodes with announce-once speech). The design is in
[docs/graph-a11y-spec.md](docs/graph-a11y-spec.md).

## Repository layout

- `src/version_proxy.cpp`: the mod: DLL proxy, game hooks, and every screen reader.
- `src/graph/`: the accessibility kernel (header-only, standard library only).
- `src/nav/`: navigator and screen manager that sit between the kernel and the game.
- `src/*.h`: data tables and subsystems (pathfinding, points of interest, audio beacon, …).
- `src/tests.cpp`, `src/graph_tests.cpp`, `src/nav_tests.cpp`, `src/speech_tests.cpp`:
  test suites.
- `src/speech.h`: speech output through Prism, on its own thread. `src/prism/` holds Prism's headers.
- `redist/`: `prism.dll` (Prism v0.18.4) and its licenses, shipped with the mod.
- `installer/SiralimAccessMod.iss`: Inno Setup installer script.
- `dist/README.txt`: the player README that ships in every release.
- `tools/yyc_disasm/`: Python helpers that disassemble the game's compiled GML events, used to
  find which variables a screen draws (see its README). Set `SIRALIM_DIR` if the game is not in
  the default Steam folder.

## Building

You need MinGW-w64 g++ (for example WinLibs UCRT, or MSYS2 UCRT64). Visual Studio is not needed.

```
cd src
g++ -std=c++17 -O2 -shared -static -static-libgcc -static-libstdc++ -DWIN32 -D_WINDOWS -o version.dll version_proxy.cpp -lwinmm -luser32 -ladvapi32 -lversion -lole32
```

The static flags matter: without them the DLL needs MinGW's runtime DLLs and crashes on other
people's machines. `src/build.bat` builds the DLL and runs the main test suite.

Tests:

```
g++ -std=c++17 -O2 -o graph_tests.exe graph_tests.cpp && graph_tests.exe
g++ -std=c++17 -O2 -o nav_tests.exe nav_tests.cpp && nav_tests.exe
g++ -std=c++17 -O2 -DWIN32 -D_WINDOWS -o tests.exe tests.cpp -lwinmm && tests.exe
g++ -std=c++17 -O2 -o speech_tests.exe speech_tests.cpp -lole32 && speech_tests.exe
```

`speech_tests.exe --live <full path of prism.dll>` speaks two sentences through your screen reader.

To try a build, copy `version.dll` (plus `prism.dll` from `redist/`) into the game folder.

## Releases

Releases are built automatically by GitHub Actions (`.github/workflows/release.yml`). Push a tag
named `v<version>` (for example `v1.1`), or publish a release with such a tag on GitHub. The
workflow builds the DLL with the version number baked in, runs all tests, builds the installer
and the zip, and attaches both to the release.

```
git tag v1.1
git push origin v1.1
```

Before tagging, update `dist/RELEASE_NOTES.md`: its text becomes the release page that players
read, so keep it to installing and what changed for them.
