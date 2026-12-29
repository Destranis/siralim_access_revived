// poi_audio.h — Ambient spatial audio cues for nearby POIs
// Each POI category has a distinct sound:
//   Chests:     sparkly shimmer (rapid high arpeggio C5-E5-G5-C6)
//   Shrines:    deep resonant chord (organ-like C3+E3+G3)
//   Portals:    ethereal sweep (rising frequency whoosh)
//   NPCs:       warm two-tone chime (alternating G4-C5)
//   Breakables: crisp percussive tick
//
// Sound plays spatially: stereo pan = direction, volume = distance.
// Only the nearest POI per category triggers a sound.
// Sounds repeat on a timer so they pulse gently as you walk.

#pragma once
#ifdef __APPLE__
#include "mac/mac_bridge.h"
#else
#include <mmsystem.h>
#endif
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ============================================================
// Constants
// ============================================================

#define POI_AUDIO_SAMPLE_RATE 44100
#define POI_AUDIO_MAX_MS 300          // max sound duration
#define POI_AUDIO_MAX_SAMPLES (POI_AUDIO_SAMPLE_RATE * POI_AUDIO_MAX_MS / 1000)
#define POI_AUDIO_MAX_RANGE 320.0     // max distance in pixels to hear a POI (~10 tiles)
#define POI_AUDIO_PULSE_MS 1500       // ms between sound pulses

// Number of categories (must match POICategory enum in poi_system.h)
#define POI_AUDIO_CATEGORIES 5

// ============================================================
// Per-category audio state
// ============================================================

struct POIAudioSample {
    short left;
    short right;
};

// Each category gets its own waveOut device so sounds can overlap
struct POICatAudio {
#ifndef __APPLE__
    HWAVEOUT waveOut;
    WAVEHDR hdr;
#endif
    POIAudioSample buf[POI_AUDIO_MAX_SAMPLES];
    int sampleCount;          // actual samples in buf for this sound
    bool playing;
    DWORD lastPlayTick;       // GetTickCount() when last played
    double nearestDist;       // distance to nearest POI in this category (pixels)
    double nearestDirX;       // direction vector to nearest POI
    double nearestDirY;
    bool hasNearby;           // any POI in range?
};

static POICatAudio g_poiAudio[POI_AUDIO_CATEGORIES] = {};
static bool g_poiAudioInitialized = false;

// ============================================================
// Sound generation per category
// ============================================================

// Helper: fade envelope (attack + decay)
static inline double FadeEnvelope(int i, int total, int fadeIn, int fadeOut) {
    if (i < fadeIn) return (double)i / fadeIn;
    if (i > total - fadeOut) return (double)(total - i) / fadeOut;
    return 1.0;
}

// --- Chests: sparkly shimmer (rapid ascending arpeggio, bright harmonics) ---
static void GenChestSound(POIAudioSample* buf, int* outCount, double volume, double panL, double panR) {
    // C5=523, E5=659, G5=784, C6=1047 — each note ~40ms, repeated
    static const double notes[] = { 523.25, 659.25, 783.99, 1046.50 };
    int noteMs = 35;
    int noteSamples = POI_AUDIO_SAMPLE_RATE * noteMs / 1000;
    int totalSamples = noteSamples * 4 * 2; // play arpeggio twice
    if (totalSamples > POI_AUDIO_MAX_SAMPLES) totalSamples = POI_AUDIO_MAX_SAMPLES;
    int fade = POI_AUDIO_SAMPLE_RATE / 200; // 5ms fade

    for (int i = 0; i < totalSamples; i++) {
        double t = (double)i / POI_AUDIO_SAMPLE_RATE;
        int noteIdx = (i / noteSamples) % 4;
        double freq = notes[noteIdx];
        // Shimmer: fundamental + octave harmonic
        double sample = 0.6 * sin(2.0 * M_PI * freq * t)
                      + 0.4 * sin(2.0 * M_PI * freq * 2.0 * t);
        double env = FadeEnvelope(i % noteSamples, noteSamples, fade, fade);
        double amp = volume * 10000.0;
        buf[i].left  = (short)(sample * env * amp * panL);
        buf[i].right = (short)(sample * env * amp * panR);
    }
    *outCount = totalSamples;
}

// --- Shrines: deep resonant chord (organ-like, sustained) ---
static void GenShrineSound(POIAudioSample* buf, int* outCount, double volume, double panL, double panR) {
    // C3=130.8, E3=164.8, G3=196.0 — play together for 250ms
    int totalSamples = POI_AUDIO_SAMPLE_RATE * 250 / 1000;
    if (totalSamples > POI_AUDIO_MAX_SAMPLES) totalSamples = POI_AUDIO_MAX_SAMPLES;
    int fade = POI_AUDIO_SAMPLE_RATE * 30 / 1000; // 30ms fade

    for (int i = 0; i < totalSamples; i++) {
        double t = (double)i / POI_AUDIO_SAMPLE_RATE;
        // Three-note chord with triangle waves for organ texture
        double phase1 = 130.81 * t;
        double phase2 = 164.81 * t;
        double phase3 = 196.00 * t;
        // Triangle wave: 2*|2*(x - floor(x+0.5))| - 1
        #define TRI(ph) (2.0 * fabs(2.0 * ((ph) - floor((ph) + 0.5))) - 1.0)
        double sample = 0.4 * TRI(phase1) + 0.35 * TRI(phase2) + 0.25 * TRI(phase3);
        #undef TRI
        double env = FadeEnvelope(i, totalSamples, fade, fade);
        double amp = volume * 10000.0;
        buf[i].left  = (short)(sample * env * amp * panL);
        buf[i].right = (short)(sample * env * amp * panR);
    }
    *outCount = totalSamples;
}

// --- Portals: ethereal rising sweep ---
static void GenPortalSound(POIAudioSample* buf, int* outCount, double volume, double panL, double panR) {
    // Frequency sweeps from 200Hz to 800Hz over 200ms
    int totalSamples = POI_AUDIO_SAMPLE_RATE * 200 / 1000;
    if (totalSamples > POI_AUDIO_MAX_SAMPLES) totalSamples = POI_AUDIO_MAX_SAMPLES;
    int fade = POI_AUDIO_SAMPLE_RATE * 20 / 1000;

    double freqStart = 200.0, freqEnd = 800.0;
    double phase = 0.0;
    for (int i = 0; i < totalSamples; i++) {
        double frac = (double)i / totalSamples;
        double freq = freqStart + (freqEnd - freqStart) * frac;
        phase += freq / POI_AUDIO_SAMPLE_RATE;
        double sample = sin(2.0 * M_PI * phase);
        double env = FadeEnvelope(i, totalSamples, fade, fade);
        double amp = volume * 8000.0;
        buf[i].left  = (short)(sample * env * amp * panL);
        buf[i].right = (short)(sample * env * amp * panR);
    }
    *outCount = totalSamples;
}

// --- NPCs: warm two-tone chime (alternating G4-C5) ---
static void GenNPCSound(POIAudioSample* buf, int* outCount, double volume, double panL, double panR) {
    // G4=392, C5=523 — two chime notes, 80ms each
    int noteSamples = POI_AUDIO_SAMPLE_RATE * 80 / 1000;
    int totalSamples = noteSamples * 2;
    if (totalSamples > POI_AUDIO_MAX_SAMPLES) totalSamples = POI_AUDIO_MAX_SAMPLES;
    int fade = POI_AUDIO_SAMPLE_RATE / 200;

    for (int i = 0; i < totalSamples; i++) {
        double t = (double)i / POI_AUDIO_SAMPLE_RATE;
        double freq = (i < noteSamples) ? 392.0 : 523.25;
        // Sine with gentle decay for bell-like quality
        double sample = sin(2.0 * M_PI * freq * t);
        double notePos = (double)(i % noteSamples);
        double decay = exp(-3.0 * notePos / noteSamples); // exponential decay
        double env = FadeEnvelope(i % noteSamples, noteSamples, fade, 0) * decay;
        double amp = volume * 9000.0;
        buf[i].left  = (short)(sample * env * amp * panL);
        buf[i].right = (short)(sample * env * amp * panR);
    }
    *outCount = totalSamples;
}

// --- Breakables: crisp percussive tick (short noise burst) ---
static void GenBreakableSound(POIAudioSample* buf, int* outCount, double volume, double panL, double panR) {
    // Very short (30ms) filtered noise burst
    int totalSamples = POI_AUDIO_SAMPLE_RATE * 30 / 1000;
    if (totalSamples > POI_AUDIO_MAX_SAMPLES) totalSamples = POI_AUDIO_MAX_SAMPLES;

    // Simple pseudo-random tick using high freq sine bursts
    for (int i = 0; i < totalSamples; i++) {
        double t = (double)i / POI_AUDIO_SAMPLE_RATE;
        double decay = exp(-8.0 * t / 0.03); // fast decay
        // Mix multiple high frequencies for click texture
        double sample = 0.5 * sin(2.0 * M_PI * 2000.0 * t)
                      + 0.3 * sin(2.0 * M_PI * 3500.0 * t)
                      + 0.2 * sin(2.0 * M_PI * 5000.0 * t);
        double amp = volume * 7000.0;
        buf[i].left  = (short)(sample * decay * amp * panL);
        buf[i].right = (short)(sample * decay * amp * panR);
    }
    *outCount = totalSamples;
}

// ============================================================
// Generate sound for a category
// ============================================================

typedef void (*GenSoundFunc)(POIAudioSample*, int*, double, double, double);
static GenSoundFunc g_genFuncs[POI_AUDIO_CATEGORIES] = {
    GenNPCSound,       // CAT_NPC = 0
    GenChestSound,     // CAT_CHEST = 1
    GenShrineSound,    // CAT_SHRINE = 2
    GenPortalSound,    // CAT_PORTAL = 3
    GenBreakableSound  // CAT_BREAKABLE = 4
};

// ============================================================
// Play a POI category sound
// ============================================================

static void PlayPOICategorySound(int cat) {
    if (cat < 0 || cat >= POI_AUDIO_CATEGORIES) return;
    POICatAudio& ca = g_poiAudio[cat];
    if (!ca.hasNearby) return;

    // Compute volume from distance (1.0 at 0px, 0.0 at max range)
    double distNorm = ca.nearestDist / POI_AUDIO_MAX_RANGE;
    if (distNorm > 1.0) distNorm = 1.0;
    double volume = 1.0 - distNorm;
    if (volume < 0.05) return; // too quiet

    // Compute stereo panning from direction
    double dirLen = sqrt(ca.nearestDirX * ca.nearestDirX + ca.nearestDirY * ca.nearestDirY);
    double panNorm = (dirLen > 1.0) ? (ca.nearestDirX / dirLen) : 0.0;
    double panL = 0.7 - panNorm * 0.5;
    double panR = 0.7 + panNorm * 0.5;
    if (panL < 0.1) panL = 0.1;
    if (panR < 0.1) panR = 0.1;
    if (panL > 1.0) panL = 1.0;
    if (panR > 1.0) panR = 1.0;

    // Generate the sound
    g_genFuncs[cat](ca.buf, &ca.sampleCount, volume, panL, panR);

#ifdef __APPLE__
    MacBeaconPlay((const short*)ca.buf, ca.sampleCount);
    ca.playing = true;
#else
    // Open waveOut device if needed
    if (!ca.waveOut) {
        WAVEFORMATEX wfx = {};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = 2;
        wfx.nSamplesPerSec = POI_AUDIO_SAMPLE_RATE;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = 4;
        wfx.nAvgBytesPerSec = POI_AUDIO_SAMPLE_RATE * 4;
        MMRESULT mr = waveOutOpen(&ca.waveOut, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
        if (mr != MMSYSERR_NOERROR) return;
    }

    // Unprepare previous buffer if needed
    if (ca.hdr.dwFlags & WHDR_PREPARED) {
        waveOutUnprepareHeader(ca.waveOut, &ca.hdr, sizeof(ca.hdr));
    }

    memset(&ca.hdr, 0, sizeof(ca.hdr));
    ca.hdr.lpData = (LPSTR)ca.buf;
    ca.hdr.dwBufferLength = ca.sampleCount * sizeof(POIAudioSample);
    waveOutPrepareHeader(ca.waveOut, &ca.hdr, sizeof(ca.hdr));
    waveOutWrite(ca.waveOut, &ca.hdr, sizeof(ca.hdr));
#endif
    ca.playing = true;
    ca.lastPlayTick = GetTickCount();
}

// ============================================================
// Update: scan POIs, find nearest per category, pulse sounds
// Called from main thread every few frames when player position is valid.
// ============================================================

static void UpdatePOIAudio(double playerX, double playerY) {
    DWORD now = GetTickCount();

    // Reset nearest tracking
    for (int c = 0; c < POI_AUDIO_CATEGORIES; c++) {
        g_poiAudio[c].hasNearby = false;
        g_poiAudio[c].nearestDist = POI_AUDIO_MAX_RANGE + 1.0;
    }

    // Find nearest POI per category
    for (int i = 0; i < g_poiCount; i++) {
        int cat = g_pois[i].category;
        if (cat < 0 || cat >= POI_AUDIO_CATEGORIES) continue;

        double dx = g_pois[i].x - playerX;
        double dy = g_pois[i].y - playerY;
        double dist = sqrt(dx * dx + dy * dy);

        if (dist < POI_AUDIO_MAX_RANGE && dist < g_poiAudio[cat].nearestDist) {
            g_poiAudio[cat].nearestDist = dist;
            g_poiAudio[cat].nearestDirX = dx;
            g_poiAudio[cat].nearestDirY = dy;
            g_poiAudio[cat].hasNearby = true;
        }
    }

    // Play sounds on pulse interval — stagger categories to avoid simultaneous playback
    for (int c = 0; c < POI_AUDIO_CATEGORIES; c++) {
        if (!g_poiAudio[c].hasNearby) continue;

        // Stagger: each category offset by 300ms so they don't overlap
        DWORD stagger = (DWORD)(c * 300);
        DWORD elapsed = now - g_poiAudio[c].lastPlayTick;

        // Closer = faster pulse (750ms at closest, 1500ms at range limit)
        double distNorm = g_poiAudio[c].nearestDist / POI_AUDIO_MAX_RANGE;
        DWORD interval = (DWORD)(750 + distNorm * 750);

        if (elapsed >= interval + stagger || g_poiAudio[c].lastPlayTick == 0) {
            PlayPOICategorySound(c);
        }
    }
}

// ============================================================
// Cleanup
// ============================================================

static void StopAllPOIAudio() {
    for (int c = 0; c < POI_AUDIO_CATEGORIES; c++) {
        POICatAudio& ca = g_poiAudio[c];
#ifndef __APPLE__
        if (ca.waveOut) {
            waveOutReset(ca.waveOut);
            if (ca.hdr.dwFlags & WHDR_PREPARED) {
                waveOutUnprepareHeader(ca.waveOut, &ca.hdr, sizeof(ca.hdr));
            }
            waveOutClose(ca.waveOut);
            ca.waveOut = NULL;
        }
#endif
        ca.playing = false;
        ca.hasNearby = false;
        ca.lastPlayTick = 0;
    }
}
