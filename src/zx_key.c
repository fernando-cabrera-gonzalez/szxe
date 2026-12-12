/*
 * zx_key.c - Keyboard Management
 *
 * Handles keyboard input for the ZX Spectrum emulator.
 * Maps SDL keyboard events to ZX Spectrum key matrix and triggers debug mode.
 */

#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>

#include "z80_public.h"
#include "zx_key.h"
#include "zx_ula.h"

#define NUM_KEYS (sizeof(keyMappings) / sizeof(keyMappings[0]))

// Games usually read the keyboard once per frame, so a key is held for at least one frame:
// if it is pressed and released in the same one, the release is left for the next
static bool pressedThisFrame[NUM_KEYS];
static bool releasePending[NUM_KEYS];

static void setKey(int i, bool isPressed) {
    uint8_t row = ula_readPort(keyMappings[i].port);
    ula_writePort_key(keyMappings[i].port, isPressed ? row & ~keyMappings[i].mask : row | keyMappings[i].mask);
}

// Must be called once per frame, before processing its events
void key_newFrame() {
    for (int i = 0; i < NUM_KEYS; i++) {
        if (releasePending[i]) {
            setKey(i, false);
        }
        pressedThisFrame[i] = releasePending[i] = false;
    }
}

void key_update(SDL_Event event)
{
    if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) {
        if (event.type == SDL_KEYDOWN && SDLK_ESCAPE == event.key.keysym.sym) {
            z80_debug();
        }

        for (int i = 0; i < NUM_KEYS; i++) {
            if (keyMappings[i].keyCode == event.key.keysym.sym) {
                if (event.type == SDL_KEYDOWN) {
                    if (!event.key.repeat) {
                        pressedThisFrame[i] = true;
                    }
                    releasePending[i] = false;
                    setKey(i, true);
                } else if (pressedThisFrame[i]) {
                    releasePending[i] = true;
                } else {
                    setKey(i, false);
                }
                break;
            }
        }
    }
}
