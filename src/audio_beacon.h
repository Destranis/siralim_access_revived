// audio_beacon.h — Stereo audio beacon for POI navigation
// Uses waveOut API to generate stereo sine wave beeps
// Pitch = distance (closer = higher), panning = direction (left/right)

#pragma once
#ifdef __APPLE__
#include "mac/mac_bridge.h"
#else
#include <mmsystem.h>
#endif
#include <math.h>
#include "mod_i18n.h"

// ============================================================
// Beacon state (written by main thread, read by beacon thread)
// ============================================================

static volatile bool g_beaconActive = false;
static volatile double g_beaconFreq = 600.0;      // Hz
static volatile double g_beaconPanL = 0.5;         // 0.0-1.0
static volatile double g_beaconPanR = 0.5;         // 0.0-1.0
static volatile int g_beaconIntervalMs = 400;      // ms between beeps
static volatile bool g_beaconRunning = false;
static volatile int g_beaconVolume = 50;           // 0..100 (0 = muted, 50 = 14000 amplitude, 100 = 28000)
static volatile int g_beaconMode = 0;              // 0 = Stereo continuous pulse, 1 = Mono turn tones only
static volatile bool g_beaconPreviewRequested = false;
static volatile int g_beaconPreviewVol = 50;
static volatile int g_beaconPreviewStyle = 0;      // 0 = single 500Hz beep, 1 = 3-tone ascending preview
static volatile bool g_beaconToneRequested = false;
static volatile double g_beaconToneFreq = 500.0;

// Target position for beacon (real POI destination — owns arrival & distance tempo)
static volatile double g_beaconTargetX = 0.0;
static volatile double g_beaconTargetY = 0.0;

// Target tile-origin footprint bounds [minX..maxX] x [minY..maxY] for multi-tile solid POIs
// (e.g., 2x2 Tome of Credits, 1x2 Wardrobe/Mailbox/Shrine). Equals (targetX, targetY) for 1x1 targets.
static double g_beaconMinX = 0.0, g_beaconMinY = 0.0;
static double g_beaconMaxX = 0.0, g_beaconMaxY = 0.0;

// Steering waypoint for beacon (A* corner waypoint around walls — owns stereo pan & N/S pitch;
// equals target when line-of-sight is clear)
static volatile double g_beaconSteerX = 0.0;
static volatile double g_beaconSteerY = 0.0;

// Name of the POI we're navigating to (for arrival announcement, localized UTF-8)
static char g_beaconTargetName[128] = "";
// True when the target is a LEARNED standing spot (where the player stood when the NPC's dialog
// opened) rather than the NPC itself: arrival then means "on the spot", not "adjacent".
static bool g_beaconStandPoint = false;
static int  g_beaconStandFace  = -1;      // obj_player.dir recorded there (0=south, 2=north, 4=east, 6=west), -1 unknown
static double g_beaconNpcX = 0.0, g_beaconNpcY = 0.0;  // the NPC itself (fallback facing hint)

// ============================================================
// Audio generation
// ============================================================

#define BEACON_SAMPLE_RATE 44100
#define BEACON_BEEP_MS 80
#define BEACON_SAMPLES (BEACON_SAMPLE_RATE * BEACON_BEEP_MS / 1000)

struct BeaconSample {
    short left;
    short right;
};

static BeaconSample g_beaconBuf[BEACON_SAMPLES];
#ifndef __APPLE__
static HWAVEOUT g_hWaveOut = NULL;
static WAVEHDR g_waveHdr = {};
#endif
static HANDLE g_beaconThread = NULL;

// Convert user beacon volume percent (0..100) to 16-bit PCM amplitude.
// 0% = muted (0.0), 50% = original default (14000.0), 100% = max comfortable peak (28000.0).
static inline double BeaconAmplitudeFromPercent(int pct) {
    if (pct <= 0) return 0.0;
    if (pct > 100) pct = 100;
    return (pct / 100.0) * 28000.0;
}

static inline void SetBeaconVolume(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    g_beaconVolume = pct;
}

static inline int GetBeaconVolume() {
    return g_beaconVolume;
}

static inline void SetBeaconMode(int mode) {
    g_beaconMode = (mode == 1) ? 1 : 0;
}

static inline int GetBeaconMode() {
    return g_beaconMode;
}

// Request a centered preview beep (or 3 ascending turn tones when ascendingPreview=true)
// on the beacon thread (safe to call from main thread).
static inline void RequestBeaconPreviewBeep(int pct, bool ascendingPreview = false) {
    if (pct <= 0) return;
    if (pct > 100) pct = 100;
    g_beaconPreviewVol = pct;
    g_beaconPreviewStyle = ascendingPreview ? 1 : 0;
    g_beaconPreviewRequested = true;
}

// Request a single centered turn-warning tone on the beacon thread (Mono / Turn Tones mode).
static inline void RequestBeaconTurnTone(double freq) {
    if (freq <= 0.0 || g_beaconVolume <= 0) return;
    g_beaconToneFreq = freq;
    g_beaconToneRequested = true;
}

static void GenerateBeepBuffer(double freq, double panLeft, double panRight, double amplitude) {
    int fadeFrames = BEACON_SAMPLE_RATE / 100;  // 10ms fade
    for (int i = 0; i < BEACON_SAMPLES; i++) {
        double t = (double)i / BEACON_SAMPLE_RATE;
        double sample = sin(2.0 * 3.14159265358979 * freq * t);
        // Fade envelope
        double envelope = 1.0;
        if (i < fadeFrames) envelope = (double)i / fadeFrames;
        else if (i > BEACON_SAMPLES - fadeFrames) envelope = (double)(BEACON_SAMPLES - i) / fadeFrames;
        g_beaconBuf[i].left  = (short)(sample * amplitude * panLeft * envelope);
        g_beaconBuf[i].right = (short)(sample * amplitude * panRight * envelope);
    }
}

#ifdef __APPLE__
static void PlayBeepBuffer() {
    MacBeaconPlay((const short*)g_beaconBuf, BEACON_SAMPLES);
}
#else
static void PlayBeepBuffer() {
    if (!g_hWaveOut) {
        WAVEFORMATEX wfx = {};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = 2;
        wfx.nSamplesPerSec = BEACON_SAMPLE_RATE;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = 4;
        wfx.nAvgBytesPerSec = BEACON_SAMPLE_RATE * 4;
        MMRESULT mr = waveOutOpen(&g_hWaveOut, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
        if (mr != MMSYSERR_NOERROR) {
            LogMsg("Beacon: waveOutOpen failed (error %d)", mr);
            return;
        }
    }
    // Unprepare previous buffer if needed
    if (g_waveHdr.dwFlags & WHDR_PREPARED) {
        waveOutUnprepareHeader(g_hWaveOut, &g_waveHdr, sizeof(g_waveHdr));
    }
    memset(&g_waveHdr, 0, sizeof(g_waveHdr));
    g_waveHdr.lpData = (LPSTR)g_beaconBuf;
    g_waveHdr.dwBufferLength = sizeof(g_beaconBuf);
    waveOutPrepareHeader(g_hWaveOut, &g_waveHdr, sizeof(g_waveHdr));
    waveOutWrite(g_hWaveOut, &g_waveHdr, sizeof(g_waveHdr));
}
#endif

// ============================================================
// Beacon background thread
// ============================================================

static DWORD WINAPI BeaconThreadProc(LPVOID param) {
    LogMsg("Beacon thread started");
    while (g_beaconRunning) {
        if (g_beaconPreviewRequested) {
            g_beaconPreviewRequested = false;
            int style = g_beaconPreviewStyle;
            double amp = BeaconAmplitudeFromPercent(g_beaconPreviewVol);
            if (amp > 0.0) {
                if (style == 1) {
                    static const double kPreviewFreqs[3] = { 440.0, 587.33, 783.99 };
                    for (int k = 0; k < 3 && g_beaconRunning && !g_beaconPreviewRequested; ++k) {
                        GenerateBeepBuffer(kPreviewFreqs[k], 0.7, 0.7, amp);
                        PlayBeepBuffer();
                        for (int e = 0; e < 110 && g_beaconRunning && !g_beaconPreviewRequested; e += 25) {
                            int step = (110 - e < 25) ? (110 - e) : 25;
                            Sleep(step);
                        }
                    }
                } else {
                    GenerateBeepBuffer(500.0, 0.7, 0.7, amp);
                    PlayBeepBuffer();
                    Sleep(90);
                }
            }
            continue;
        }
        if (g_beaconToneRequested) {
            g_beaconToneRequested = false;
            double freq = g_beaconToneFreq;
            double amp = BeaconAmplitudeFromPercent(g_beaconVolume);
            if (amp > 0.0 && freq > 0.0) {
                GenerateBeepBuffer(freq, 0.7, 0.7, amp);
                PlayBeepBuffer();
                Sleep(85);
            }
            continue;
        }
        if (g_beaconActive && g_beaconMode == 0) {
            double amp = BeaconAmplitudeFromPercent(g_beaconVolume);
            if (amp > 0.0) {
                GenerateBeepBuffer(g_beaconFreq, g_beaconPanL, g_beaconPanR, amp);
                PlayBeepBuffer();
            }
            // Sleep in small slices so stopping, mode switches, or preview/tone requests respond immediately
            int sleepMs = g_beaconIntervalMs;
            if (sleepMs < 100) sleepMs = 100;
            if (sleepMs > 1000) sleepMs = 1000;
            for (int elapsed = 0;
                 elapsed < sleepMs && g_beaconRunning && !g_beaconPreviewRequested &&
                 !g_beaconToneRequested && g_beaconMode == 0;
                 elapsed += 25) {
                int step = (sleepMs - elapsed < 25) ? (sleepMs - elapsed) : 25;
                Sleep(step);
            }
        } else {
            Sleep(25);
        }
    }
    // Cleanup
#ifndef __APPLE__
    if (g_hWaveOut) {
        waveOutReset(g_hWaveOut);
        if (g_waveHdr.dwFlags & WHDR_PREPARED) {
            waveOutUnprepareHeader(g_hWaveOut, &g_waveHdr, sizeof(g_waveHdr));
        }
        waveOutClose(g_hWaveOut);
        g_hWaveOut = NULL;
    }
#endif
    LogMsg("Beacon thread stopped");
    return 0;
}

static void StartBeaconThread() {
    g_beaconRunning = true;
    g_beaconThread = CreateThread(NULL, 0, BeaconThreadProc, NULL, 0, NULL);
    if (g_beaconThread) {
        LogMsg("Beacon thread created");
    } else {
        LogMsg("ERROR: Could not create beacon thread (error %lu)", GetLastError());
    }
}

static void StopBeaconThread() {
    g_beaconActive = false;
    g_beaconRunning = false;
    if (g_beaconThread) {
        WaitForSingleObject(g_beaconThread, 2000);
        CloseHandle(g_beaconThread);
        g_beaconThread = NULL;
    }
}

// ============================================================
// Beacon control (called from main thread)
// ============================================================

// Cell size for distance calculation (set by navigation_grid.h or default)
static int g_cellSize = 32;

// 2D directional beacon mapping (pure function, unit-testable):
//   - stereo pan  = east/west component (left = west, right = east)
//   - pitch       = north/south component (north = higher, south = lower)
//   - beep tempo  = distance (closer = faster)
// This lets the ear place the target on BOTH axes — the old mapping used
// pitch for distance, so north/south was inaudible (only pan = left/right).
#define BEACON_CENTER_FREQ 500.0   // Hz, pitch when target is due east/west
#define BEACON_NS_OCTAVES  1.0     // north = +1 octave (1000Hz), south = -1 octave (250Hz)

static void ComputeBeaconParams(double dx, double dy, double distTiles,
                                double* outFreq, double* outPanL, double* outPanR,
                                int* outIntervalMs) {
    double dist = sqrt(dx * dx + dy * dy);

    // Unit direction vector. GM: +x = east, +y = SOUTH (screen-down).
    double dirX = (dist > 1.0) ? (dx / dist) : 0.0;   // -1 west .. +1 east
    double nsNorm = (dist > 1.0) ? (-dy / dist) : 0.0; // -1 south .. +1 north

    // Pitch encodes north/south: exponential so octaves are perceptually even.
    *outFreq = BEACON_CENTER_FREQ * pow(2.0, nsNorm * BEACON_NS_OCTAVES);

    // Stereo panning encodes east/west.
    double panL = 0.7 - dirX * 0.5;
    double panR = 0.7 + dirX * 0.5;
    if (panL < 0.1) panL = 0.1;
    if (panR < 0.1) panR = 0.1;
    if (panL > 1.0) panL = 1.0;
    if (panR > 1.0) panR = 1.0;
    *outPanL = panL;
    *outPanR = panR;

    // Tempo encodes distance: 150ms (adjacent) .. 600ms (far).
    double maxDist = 20.0;
    double t = (distTiles > maxDist) ? 1.0 : distTiles / maxDist;
    *outIntervalMs = (int)(150 + t * 450);
}

static void UpdateBeacon(double playerX, double playerY, double targetX, double targetY) {
    // Arrival & distance tempo use the closest tile of the target's footprint (handles 1x2 / 2x2 solid POIs)
    double nearX = targetX, nearY = targetY;
    if (!g_beaconStandPoint) {
        NavClampToBox(playerX, playerY, g_beaconMinX, g_beaconMinY, g_beaconMaxX, g_beaconMaxY, nearX, nearY);
    }
    double dx = nearX - playerX;
    double dy = nearY - playerY;
    double dist = sqrt(dx * dx + dy * dy);
    double distTiles = dist / g_cellSize;

    // Direction (pan & N/S pitch) uses the A* steering waypoint so audio pulls around walls
    double steerDx = g_beaconSteerX - playerX;
    double steerDy = g_beaconSteerY - playerY;
    if (fabs(steerDx) < 1.0 && fabs(steerDy) < 1.0) {
        steerDx = dx;
        steerDy = dy;
    }

    double freq, panL, panR;
    int intervalMs;
    ComputeBeaconParams(steerDx, steerDy, distTiles, &freq, &panL, &panR, &intervalMs);
    g_beaconFreq = freq;
    g_beaconPanL = panL;
    g_beaconPanR = panR;
    g_beaconIntervalMs = intervalMs;

    // Auto-stop if arrived (within ~1.15 tiles — standing adjacent to a solid POI is 1.0 tile).
    // A learned standing spot is walkable, so require actually reaching it (half a tile).
    if (g_beaconStandPoint && distTiles <= 0.5) {
        g_beaconActive = false;
        const char* face = DecodePlayerDir(g_beaconStandFace);
        if (!face) {
            double ndx = g_beaconNpcX - playerX, ndy = g_beaconNpcY - playerY;
            if (fabs(ndx) > 1.0 || fabs(ndy) > 1.0)
                face = (fabs(ndy) > fabs(ndx)) ? ((ndy < 0) ? "north" : "south") : ((ndx < 0) ? "west" : "east");
        }
        std::string standMsg = face
            ? TrFmt(MSTR_POI_ARRIVED_STAND_FACE, g_beaconTargetName, TrDir(face))
            : TrFmt(MSTR_POI_ARRIVED_STAND_HERE, g_beaconTargetName);
        SpeakText(standMsg.c_str(), false);
        return;
    }
    if (!g_beaconStandPoint && distTiles <= 1.15) {
        g_beaconActive = false;
        // Announce arrival with POI name and direction to target
        const char* dirToTarget = NULL;
        if (fabs(dx) > 1.0 || fabs(dy) > 1.0) {
            // Simple 4-direction for interaction hint (which way to face)
            if (fabs(dy) > fabs(dx))
                dirToTarget = (dy < 0) ? "north" : "south";
            else
                dirToTarget = (dx < 0) ? "west" : "east";
        }
        std::string arrivalMsg;
        if (g_beaconTargetName[0]) {
            arrivalMsg = dirToTarget
                ? TrFmt(MSTR_POI_ARRIVED_FACE, g_beaconTargetName, TrDir(dirToTarget))
                : TrFmt(MSTR_POI_ARRIVED_STAND_HERE, g_beaconTargetName);
        } else if (dirToTarget) {
            arrivalMsg = TrFmt(MSTR_POI_ARRIVED_ONLY_FACE, TrDir(dirToTarget));
        }
        if (!arrivalMsg.empty()) {
            SpeakText(arrivalMsg.c_str(), false);
        }
    }
}

static void SetBeaconSteerPoint(double steerX, double steerY) {
    g_beaconSteerX = steerX;
    g_beaconSteerY = steerY;
}

static void SetBeaconFootprint(double minX, double minY, double maxX, double maxY) {
    g_beaconMinX = minX;
    g_beaconMinY = minY;
    g_beaconMaxX = maxX;
    g_beaconMaxY = maxY;
}

static void SetBeaconTarget(double targetX, double targetY, const char* name = NULL) {
    g_beaconTargetX = targetX;
    g_beaconTargetY = targetY;
    g_beaconMinX = targetX;
    g_beaconMinY = targetY;
    g_beaconMaxX = targetX;
    g_beaconMaxY = targetY;
    g_beaconSteerX  = targetX;
    g_beaconSteerY  = targetY;
    if (name) {
        strncpy(g_beaconTargetName, name, sizeof(g_beaconTargetName) - 1);
        g_beaconTargetName[sizeof(g_beaconTargetName) - 1] = '\0';
    } else {
        g_beaconTargetName[0] = '\0';
    }
    g_beaconStandPoint = false;   // TargetPOI re-arms it for learned NPC standing spots
    g_beaconStandFace  = -1;
    g_beaconActive = true;
}

static void StopBeacon() {
    g_beaconActive = false;
    g_beaconToneRequested = false;
}
