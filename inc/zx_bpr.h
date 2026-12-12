/*
 * zx_bpr.h - Beeper Interface
 *
 * Contains declarations for the beeper (audio) subsystem of the ZX Spectrum emulator.
 * Every T-state of emulated time is integrated into an oversampled signal, which is then
 * filtered and decimated to the output rate, so pulses shorter than a sample are not lost.
 */

#ifndef BPR_H
#define BPR_H

#include <SDL.h>
#include <stdint.h>

void bpr_init();
void bpr_set_level(uint8_t level);
void bpr_update(uint32_t tstates);
void bpr_dispose();

#endif // BPR_H
