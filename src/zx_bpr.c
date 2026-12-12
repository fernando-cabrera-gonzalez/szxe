/*
 * zx_bpr.c - Beeper Implementation
 *
 * Implements the beeper (audio) functionality for the ZX Spectrum emulator.
 *
 * Emulated time (T-states) is converted to audio samples by averaging the speaker level
 * over each sample period, so pulses shorter than a sample are not lost (some games build
 * their music out of them). This is done at 8x the output rate and then decimated, because
 * multi-voice routines switch the speaker at ultrasonic rates (e.g. 36 kHz in Fairlight) that
 * would otherwise alias into the audible range. A DC blocker then centers the signal.
 * Samples go into a ring buffer consumed by the SDL audio callback. Since the emulator is
 * paced with SDL_Delay (not by the audio device), the number of T-states per sample is
 * slightly adjusted according to the buffer fill level (dynamic rate control), which absorbs
 * speed differences of slightly less than 1%. After a longer stall the output stays silent until the
 * buffer has been refilled.
 */

#include <SDL.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "zx_bpr.h"

#define BPR_SAMPLE_RATE         44100
#define BPR_DEVICE_SAMPLES      512
#define BPR_RING_SIZE           16384                   // Power of 2
#define BPR_RING_MASK           (BPR_RING_SIZE - 1)
#define BPR_TARGET_FILL         3584                    // Samples (~81 ms)
#define BPR_START_FILL          3584
#define BPR_AMPLITUDE           7000.0
#define BPR_RATE_ADJUST         0.01                    // Max +-1% pitch correction
#define BPR_CPU_FREQ            3494400.0               // 69888 T-states * 50 frames/s
#define BPR_OVERSAMPLE          8
#define BPR_FIR_TAPS            192                     // Multiple of BPR_OVERSAMPLE
#define BPR_FIR_CUTOFF_HZ       18000.0                 // Anti-aliasing only (-6 dB at this frequency)
#define BPR_HIGH_PASS_HZ        10.0                    // DC blocker

static SDL_AudioDeviceID bpr_device = 0;
static SDL_mutex *bpr_mutex = NULL;

static int16_t bpr_ring[BPR_RING_SIZE];
static uint32_t bpr_read_pos = 0;
static uint32_t bpr_write_pos = 0;
static bool bpr_buffering = true;                       // Waiting for the buffer to fill up
static int16_t bpr_last_out = 0;

static uint8_t bpr_level = 0;
static double bpr_acc = 0.0;                            // Sum of level * tstates in current subsample
static double bpr_nominal_period = BPR_CPU_FREQ / (BPR_SAMPLE_RATE * BPR_OVERSAMPLE);
static double bpr_period = BPR_CPU_FREQ / (BPR_SAMPLE_RATE * BPR_OVERSAMPLE);   // T-states of the subsample in progress
static double bpr_remaining = BPR_CPU_FREQ / (BPR_SAMPLE_RATE * BPR_OVERSAMPLE);

static double bpr_fir[BPR_FIR_TAPS];                    // Anti-aliasing filter (windowed sinc)
static double bpr_sub[BPR_FIR_TAPS];                    // Last subsamples (circular)
static uint32_t bpr_sub_pos = 0;

static double bpr_hp_coef = 0.0;
static double bpr_hp_x = 0.0, bpr_hp_y = 0.0;

static uint32_t bpr_fill() {
    return bpr_write_pos - bpr_read_pos;
}

static void bpr_audio_callback(void *userdata, Uint8 *stream, int len) {
    (void) userdata;
    int16_t *out = (int16_t *) stream;
    int count = len / (int) sizeof(int16_t);

    SDL_LockMutex(bpr_mutex);
    if (bpr_fill() >= BPR_START_FILL) {
        bpr_buffering = false;
    }
    for (int i = 0; i < count; i++) {
        if (!bpr_buffering && bpr_fill() > 0) {
            bpr_last_out = bpr_ring[bpr_read_pos & BPR_RING_MASK];
            bpr_read_pos++;
        } else {
            // Underrun: fade out and wait until there is enough margin again
            bpr_buffering = true;
            bpr_last_out = (int16_t) (bpr_last_out * 0.995);
        }
        out[i] = bpr_last_out;
    }
    SDL_UnlockMutex(bpr_mutex);
}

static void bpr_init_fir(double sub_rate) {
    double sum = 0.0;
    for (int i = 0; i < BPR_FIR_TAPS; i++) {
        double t = i - (BPR_FIR_TAPS - 1) / 2.0;        // Never 0: the number of taps is even
        double phase = 2.0 * M_PI * i / (BPR_FIR_TAPS - 1);
        double window = 0.42 - 0.5 * cos(phase) + 0.08 * cos(2.0 * phase);
        bpr_fir[i] = window * sin(2.0 * M_PI * BPR_FIR_CUTOFF_HZ / sub_rate * t) / (M_PI * t);
        sum += bpr_fir[i];
    }
    for (int i = 0; i < BPR_FIR_TAPS; i++) {
        bpr_fir[i] /= sum;
    }
}

void bpr_init() {
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = BPR_SAMPLE_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = BPR_DEVICE_SAMPLES;
    want.callback = bpr_audio_callback;

    bpr_mutex = SDL_CreateMutex();
    if (bpr_mutex == NULL) {
        SDL_Log("Error creating mutex: %s", SDL_GetError());
        return;
    }

    bpr_device = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (bpr_device == 0) {
        SDL_Log("Failed to open audio device: %s", SDL_GetError());
        return;
    }
    SDL_Log("Audio device opened successfully with frequency: %d, format: %d, channels: %d, samples: %d",
            have.freq, have.format, have.channels, have.samples);

    bpr_init_fir((double) have.freq * BPR_OVERSAMPLE);
    bpr_nominal_period = BPR_CPU_FREQ / (have.freq * BPR_OVERSAMPLE);
    bpr_period = bpr_remaining = bpr_nominal_period;
    bpr_hp_coef = 1.0 - 2.0 * M_PI * BPR_HIGH_PASS_HZ / have.freq;
    SDL_PauseAudioDevice(bpr_device, 0);                // Silent until the buffer fills up
}

static void bpr_push_sample(double average) {
    // average is in [0, 1] (plus a small filter overshoot)
    double x = average * 2.0 * BPR_AMPLITUDE;
    double y = x - bpr_hp_x + bpr_hp_coef * bpr_hp_y;
    bpr_hp_x = x;
    bpr_hp_y = y;

    SDL_LockMutex(bpr_mutex);
    if (bpr_fill() >= BPR_RING_SIZE - 1) {
        bpr_read_pos++;                                 // Overflow: drop the oldest sample
    }
    bpr_ring[bpr_write_pos & BPR_RING_MASK] = (int16_t) y;
    bpr_write_pos++;
    uint32_t fill = bpr_fill();
    SDL_UnlockMutex(bpr_mutex);

    // Dynamic rate control: buffer too empty -> produce samples faster, too full -> slower
    double error = ((double) BPR_TARGET_FILL - (double) fill) / BPR_TARGET_FILL;
    if (error > 1.0) error = 1.0;
    if (error < -1.0) error = -1.0;
    bpr_period = bpr_nominal_period * (1.0 - BPR_RATE_ADJUST * error);
}

static void bpr_push_subsample(double average) {
    bpr_sub[bpr_sub_pos] = average;
    bpr_sub_pos = (bpr_sub_pos + 1) % BPR_FIR_TAPS;
    if (bpr_sub_pos % BPR_OVERSAMPLE == 0) {
        double sample = 0.0;
        for (int i = 0; i < BPR_FIR_TAPS; i++) {
            sample += bpr_fir[i] * bpr_sub[(bpr_sub_pos + i) % BPR_FIR_TAPS];
        }
        bpr_push_sample(sample);
    }
}

// Integrates the current speaker level over the given amount of emulated T-states.
static void bpr_advance(double tstates) {
    while (tstates > 0.0) {
        double step = tstates < bpr_remaining ? tstates : bpr_remaining;
        bpr_acc += bpr_level * step;
        bpr_remaining -= step;
        tstates -= step;

        if (bpr_remaining <= 1e-9) {
            double average = bpr_acc / bpr_period;
            bpr_acc = 0.0;
            bpr_push_subsample(average);
            bpr_remaining += bpr_period;
        }
    }
}

void bpr_set_level(uint8_t level) {
    bpr_level = level ? 1 : 0;
}

void bpr_update(uint32_t tstates) {
    if (bpr_device == 0) {
        return;
    }
    bpr_advance((double) tstates);
}

void bpr_dispose() {
    if (bpr_device) {
        SDL_CloseAudioDevice(bpr_device);
        bpr_device = 0;
    }
    if (bpr_mutex) {
        SDL_DestroyMutex(bpr_mutex);
        bpr_mutex = NULL;
    }
}
