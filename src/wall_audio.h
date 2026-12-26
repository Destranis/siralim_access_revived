// wall_audio.h — Continuous wall proximity hum
// Encodes adjacent walls as a spatial audio tone:
//   - Wall west  → left ear only
//   - Wall east  → right ear only
//   - Wall north → high pitch (600 Hz)
//   - Wall south → low pitch (200 Hz)
//   - No east/west wall but north/south → center (both ears)
//   - Only east/west walls → medium pitch (350 Hz)
// Tone plays continuously while walls are adjacent, stops when all clear.

#pragma once
#include <mmsystem.h>
#include <math.h>

// ============================================================
// Wall hum constants
// ============================================================

#define WALL_HUM_SAMPLE_RATE 44100
// 4410 samples = 100ms — exact cycle count for 200/350/600 Hz (seamless loop)
#define WALL_HUM_SAMPLES 4410

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ============================================================
// Wall hum state
// ============================================================

struct WallHumSample {
    short left;
    short right;
};

static WallHumSample g_wallHumBuf[WALL_HUM_SAMPLES];
static HWAVEOUT g_wallHumWaveOut = NULL;
static WAVEHDR g_wallHumHdr = {};
static bool g_wallHumPlaying = false;
static unsigned char g_wallHumCurrentMask = 0xFF; // mask currently generating sound for

// ============================================================
// Generate the hum buffer from a walkable mask
// walkableMask: bit 0=north open, 1=east open, 2=south open, 3=west open
// ============================================================

static void GenerateWallHumBuffer(unsigned char walkableMask) {
    // Invert: we want wall presence, not open presence
    bool wallNorth = !(walkableMask & 0x01);
    bool wallEast  = !(walkableMask & 0x02);
    bool wallSouth = !(walkableMask & 0x04);
    bool wallWest  = !(walkableMask & 0x08);

    bool anyWall = wallNorth || wallEast || wallSouth || wallWest;
    if (!anyWall) {
        // Silence
        memset(g_wallHumBuf, 0, sizeof(g_wallHumBuf));
        return;
    }

    // Frequencies
    double freqHigh = 600.0;  // north
    double freqLow  = 200.0;  // south
    double freqMid  = 350.0;  // east/west only (no north/south)

    // Stereo volume: which ears get the tone
    double volLeft = 0.0, volRight = 0.0;
    if (wallWest)  volLeft  = 1.0;
    if (wallEast)  volRight = 1.0;
    // If only north/south walls (no east/west), play in both ears (centered)
    if (!wallWest && !wallEast) {
        volLeft  = 0.7;
        volRight = 0.7;
    }

    // Gentle volume — background awareness, not attention-grabbing
    double amplitude = 5000.0;  // ~15% of max 16-bit

    // Triangle wave helper: distinct buzzy timbre vs beacon's sine waves
    // Returns value in [-1, +1] for a triangle wave at given phase
    #define TRIANGLE_WAVE(phase) (2.0 * fabs(2.0 * ((phase) - floor((phase) + 0.5))) - 1.0)

    for (int i = 0; i < WALL_HUM_SAMPLES; i++) {
        double t = (double)i / WALL_HUM_SAMPLE_RATE;
        double sample = 0.0;
        int components = 0;

        if (wallNorth) { sample += TRIANGLE_WAVE(freqHigh * t); components++; }
        if (wallSouth) { sample += TRIANGLE_WAVE(freqLow * t);  components++; }

        // If no north/south walls but east/west present, use mid frequency
        if (!wallNorth && !wallSouth && (wallEast || wallWest)) {
            sample += TRIANGLE_WAVE(freqMid * t);
            components++;
        }

        // Normalize when mixing multiple frequencies
        if (components > 1) sample /= components;

        g_wallHumBuf[i].left  = (short)(sample * amplitude * volLeft);
        g_wallHumBuf[i].right = (short)(sample * amplitude * volRight);
    }

    #undef TRIANGLE_WAVE
}

// ============================================================
// Start/stop/update the wall hum
// ============================================================

static void StopWallHum() {
    if (!g_wallHumPlaying) return;
    g_wallHumPlaying = false;

    if (g_wallHumWaveOut) {
        waveOutReset(g_wallHumWaveOut);
        if (g_wallHumHdr.dwFlags & WHDR_PREPARED) {
            waveOutUnprepareHeader(g_wallHumWaveOut, &g_wallHumHdr, sizeof(g_wallHumHdr));
        }
        waveOutClose(g_wallHumWaveOut);
        g_wallHumWaveOut = NULL;
    }
    g_wallHumCurrentMask = 0xFF;
}

static void StartOrUpdateWallHum(unsigned char walkableMask) {
    // Check if any wall is adjacent
    bool wallNorth = !(walkableMask & 0x01);
    bool wallEast  = !(walkableMask & 0x02);
    bool wallSouth = !(walkableMask & 0x04);
    bool wallWest  = !(walkableMask & 0x08);
    bool anyWall = wallNorth || wallEast || wallSouth || wallWest;

    if (!anyWall) {
        // No walls — stop the hum
        if (g_wallHumPlaying) StopWallHum();
        g_wallHumCurrentMask = walkableMask;
        return;
    }

    // If the mask hasn't changed, nothing to do
    if (walkableMask == g_wallHumCurrentMask && g_wallHumPlaying) return;

    // Stop current playback before changing the buffer
    if (g_wallHumPlaying) {
        if (g_wallHumWaveOut) {
            waveOutReset(g_wallHumWaveOut);
            if (g_wallHumHdr.dwFlags & WHDR_PREPARED) {
                waveOutUnprepareHeader(g_wallHumWaveOut, &g_wallHumHdr, sizeof(g_wallHumHdr));
            }
        }
        g_wallHumPlaying = false;
    }

    g_wallHumCurrentMask = walkableMask;

    // Generate the new tone
    GenerateWallHumBuffer(walkableMask);

    // Open waveOut device if not yet open
    if (!g_wallHumWaveOut) {
        WAVEFORMATEX wfx = {};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = 2;
        wfx.nSamplesPerSec = WALL_HUM_SAMPLE_RATE;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = 4;
        wfx.nAvgBytesPerSec = WALL_HUM_SAMPLE_RATE * 4;
        MMRESULT mr = waveOutOpen(&g_wallHumWaveOut, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
        if (mr != MMSYSERR_NOERROR) {
            LogMsg("WallHum: waveOutOpen failed (error %d)", mr);
            return;
        }
    }

    // Prepare and play the buffer in an infinite loop
    memset(&g_wallHumHdr, 0, sizeof(g_wallHumHdr));
    g_wallHumHdr.lpData = (LPSTR)g_wallHumBuf;
    g_wallHumHdr.dwBufferLength = sizeof(g_wallHumBuf);
    g_wallHumHdr.dwFlags = WHDR_BEGINLOOP | WHDR_ENDLOOP;
    g_wallHumHdr.dwLoops = 0xFFFFFFFF;  // infinite loop

    waveOutPrepareHeader(g_wallHumWaveOut, &g_wallHumHdr, sizeof(g_wallHumHdr));
    waveOutWrite(g_wallHumWaveOut, &g_wallHumHdr, sizeof(g_wallHumHdr));
    g_wallHumPlaying = true;
}
