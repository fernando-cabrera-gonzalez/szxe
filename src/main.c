/*
 * main.c - Main Entry Point
 *
 * Entry point and main initialization routines for the ZX Spectrum emulator.
 * Sets up memory, random number generator, Z80 CPU, ULA, and beeper.
 */

#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>

#include "z80_public.h"
#include "zx_bpr.h"
#include "zx_key.h"
#include "zx_mem.h"
#include "zx_rnd.h"
#include "zx_ula.h"

#define FRAME_T_STATES  69888

bool zx_init(char* file) {
    if (rnd_init() != 0) {
        return false;
    }
    mem_init(MEM_SIZE);
    Z80InitData z80InitData = {file, memory, &mem_read, &mem_write, &ula_readPort, &ula_writePort, &rnd_update};
    z80_init(&z80InitData);
    ula_init();
    bpr_init();

    return true;
}

void zx_update() {
    bool running = true;
    SDL_Event event;
    bool poll = true;
    uint32_t cyclesSincePoll = 0;

    while (running) {
        // Polling is a (slow) system call on some platforms, so it is done once per frame: right
        // after the frame wait and before the interrupt routine reads the keyboard
        if (poll) {
            key_newFrame();
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_QUIT) {
                    running = false;
                }
                key_update(event);
            }
            cyclesSincePoll = 0;
        }

        uint32_t lastTStates = tStates;
        uint8_t totalCycles = z80_update();
        totalCycles += mem_getContendedCycles();
        ula_update(!z80_isHalted() ? totalCycles : 4);
        bpr_update(!z80_isHalted() ? totalCycles : 4);

        // The ULA resets tStates at the end of each frame. The counter is only a safeguard to keep
        // the window responsive if the CPU gets stuck in instructions that take no time
        cyclesSincePoll += totalCycles > 0 ? totalCycles : 1;
        poll = tStates < lastTStates || cyclesSincePoll >= 2 * FRAME_T_STATES;
    }
}

void zx_dispose() {
    bpr_dispose();
    ula_dispose();
    rnd_dispose();
    mem_dispose();
}

int main(int argc, char* argv[]) {
    if (!zx_init(argv[1])) {
        return 1;
    }
    zx_update();
    zx_dispose();

    return 0;
}