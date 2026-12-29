// Bridge between version_proxy.cpp (platform independent game reading) and the macOS runtime.
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// The runner function that runs once per frame on the main thread.
void* MacMainLoopProcess();

// Installs the per-frame hook. Returns false when the code page could not be written.
bool MacInstallFrameHook(void* target, void (*onFrame)());

// GML access. A script name is the game's own script name, e.g. "scr_BiomeName".
int MacResolveScript(const char* name);
void* MacResolveBuiltin(const char* gmlName);

// Plays interleaved stereo 16-bit PCM on the audio beacon queue.
void MacBeaconPlay(const short* samples, int frames);

// True on macOS: the mod must speak through the Prism worker thread and is not loaded as a proxy.
#define SIRALIM_MAC 1

#ifdef __cplusplus
}
#endif
