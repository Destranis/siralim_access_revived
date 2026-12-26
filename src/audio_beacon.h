// audio_beacon.h — Stereo audio beacon for POI navigation
// Uses waveOut API to generate stereo sine wave beeps
// Pitch = distance (closer = higher), panning = direction (left/right)

#pragma once
#include <mmsystem.h>
#include <math.h>

// ============================================================
// Beacon state (written by main thread, read by beacon thread)
// ============================================================

static volatile bool g_beaconActive = false;
static volatile double g_beaconFreq = 600.0;      // Hz
static volatile double g_beaconPanL = 0.5;         // 0.0-1.0
static volatile double g_beaconPanR = 0.5;         // 0.0-1.0
static volatile int g_beaconIntervalMs = 400;      // ms between beeps
static volatile bool g_beaconRunning = false;

// Target position for beacon (real POI destination — owns arrival & distance tempo)
static volatile double g_beaconTargetX = 0.0;
static volatile double g_beaconTargetY = 0.0;

// Steering waypoint for beacon (A* corner waypoint around walls — owns stereo pan & N/S pitch;
// equals target when line-of-sight is clear)
static volatile double g_beaconSteerX = 0.0;
static volatile double g_beaconSteerY = 0.0;

// Name of the POI we're navigating to (for arrival announcement)
static char g_beaconTargetName[64] = "";
// True when the target is a LEARNED standing spot (where the player stood when the NPC's dialog
// opened) rather than the NPC itself: arrival then means "on the spot", not "adjacent".
static bool g_beaconStandPoint = false;
static int  g_beaconStandFace  = -1;      // facing (degrees, 0=east 90=north) recorded there, -1 unknown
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
static HWAVEOUT g_hWaveOut = NULL;
static WAVEHDR g_waveHdr = {};
static HANDLE g_beaconThread = NULL;

static void GenerateBeepBuffer(double freq, double panLeft, double panRight) {
    double amplitude = 14000.0;  // ~43% of max 16-bit (comfortable volume)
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

// ============================================================
// Beacon background thread
// ============================================================

static DWORD WINAPI BeaconThreadProc(LPVOID param) {
    LogMsg("Beacon thread started");
    while (g_beaconRunning) {
        if (g_beaconActive) {
            GenerateBeepBuffer(g_beaconFreq, g_beaconPanL, g_beaconPanR);
            PlayBeepBuffer();
        }
        // Sleep for the current interval
        int sleepMs = g_beaconIntervalMs;
        if (sleepMs < 100) sleepMs = 100;
        if (sleepMs > 1000) sleepMs = 1000;
        Sleep(sleepMs);
    }
    // Cleanup
    if (g_hWaveOut) {
        waveOutReset(g_hWaveOut);
        if (g_waveHdr.dwFlags & WHDR_PREPARED) {
            waveOutUnprepareHeader(g_hWaveOut, &g_waveHdr, sizeof(g_waveHdr));
        }
        waveOutClose(g_hWaveOut);
        g_hWaveOut = NULL;
    }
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
    // Arrival & distance tempo always use the REAL final target
    double dx = targetX - playerX;
    double dy = targetY - playerY;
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
        const char* face = NULL;
        int f = g_beaconStandFace;
        if (f >= 0) {
            f = ((f % 360) + 360) % 360;
            face = (f >= 45 && f < 135) ? "north" : (f >= 135 && f < 225) ? "west"
                 : (f >= 225 && f < 315) ? "south" : "east";
        } else {
            double ndx = g_beaconNpcX - playerX, ndy = g_beaconNpcY - playerY;
            if (fabs(ndx) > 1.0 || fabs(ndy) > 1.0)
                face = (fabs(ndy) > fabs(ndx)) ? ((ndy < 0) ? "north" : "south") : ((ndx < 0) ? "west" : "east");
        }
        static char standBuf[256];
        if (face) snprintf(standBuf, sizeof(standBuf), "Arrived at %s. Face %s and interact", g_beaconTargetName, face);
        else      snprintf(standBuf, sizeof(standBuf), "Arrived at %s. Interact here", g_beaconTargetName);
        SpeakText(standBuf, false);
        return;
    }
    if (!g_beaconStandPoint && distTiles <= 1.15) {
        g_beaconActive = false;
        // Announce arrival with POI name and direction to target
        static char arrivalBuf[256];
        const char* dirToTarget = "here";
        if (fabs(dx) > 1.0 || fabs(dy) > 1.0) {
            // Simple 4-direction for interaction hint (which way to face)
            if (fabs(dy) > fabs(dx))
                dirToTarget = (dy < 0) ? "north" : "south";
            else
                dirToTarget = (dx < 0) ? "west" : "east";
        }
        if (g_beaconTargetName[0]) {
            snprintf(arrivalBuf, sizeof(arrivalBuf), "Arrived at %s. Face %s to interact",
                g_beaconTargetName, dirToTarget);
        } else {
            snprintf(arrivalBuf, sizeof(arrivalBuf), "Arrived. Face %s", dirToTarget);
        }
        SpeakText(arrivalBuf, false);
    }
}

static void SetBeaconSteerPoint(double steerX, double steerY) {
    g_beaconSteerX = steerX;
    g_beaconSteerY = steerY;
}

static void SetBeaconTarget(double targetX, double targetY, const char* name = NULL) {
    g_beaconTargetX = targetX;
    g_beaconTargetY = targetY;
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
}
