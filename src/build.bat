@echo off
cd /d "%~dp0"
echo Building version.dll with g++...
REM -static-libgcc -static-libstdc++ -static: embed the MinGW runtime so the DLL has NO external
REM libgcc_s_seh-1.dll / libstdc++-6.dll / libwinpthread-1.dll dependency. Without these flags the
REM mod only loads on machines that have MinGW on PATH (i.e. the dev box) and crashes for end users
REM with "libgcc_s_seh-1.dll was not found". NEVER drop these flags from the shipped build.
g++ -std=c++17 -O2 -shared -static -static-libgcc -static-libstdc++ -DWIN32 -D_WINDOWS -o version.dll version_proxy.cpp -lwinmm -luser32 -ladvapi32 -lversion -lole32 2>&1
if errorlevel 1 (
    echo BUILD FAILED
) else (
    echo BUILD OK
)
echo.
echo Building tests...
g++ -std=c++17 -O2 -DWIN32 -D_WINDOWS -o tests.exe tests.cpp -lwinmm 2>&1
if errorlevel 1 (
    echo TEST BUILD FAILED
) else (
    echo TEST BUILD OK
    echo Running tests...
    tests.exe
)
echo.
echo Building speech tests...
g++ -std=c++17 -O2 -o speech_tests.exe speech_tests.cpp -lole32 2>&1
if errorlevel 1 (
    echo SPEECH TEST BUILD FAILED
) else (
    speech_tests.exe
)
