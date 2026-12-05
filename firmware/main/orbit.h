#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    ORBIT_DIAL, ORBIT_KALEIDOSCOPE, ORBIT_PARTICLES, ORBIT_CHROMATIC,
    ORBIT_SCOPE, ORBIT_RIPPLES, ORBIT_CONSTELLATION, ORBIT_ROLL,
    ORBIT_FIFTHS, ORBIT_CHORDS, ORBIT_TONNETZ, ORBIT_NOTATION,
    ORBIT_VELOCITY, ORBIT_TEMPO, ORBIT_SESSION, ORBIT_HEATMAP,
    ORBIT_PAINT, ORBIT_FIREWORKS, ORBIT_PITCH_GAME, ORBIT_MEMORY_GAME,
    ORBIT_LOOPER, ORBIT_STATUS, ORBIT_KEYBOARD, ORBIT_SCENE_COUNT
} orbit_scene_t;

void orbit_start(void);
void orbit_note(uint8_t note, uint8_t sounding, uint8_t strike, bool live, int64_t at_us);
void orbit_controls(int bend, uint8_t modulation);
void orbit_surface_input(uint8_t status, uint8_t number, uint8_t value);
void orbit_surface_clear(void);
void orbit_clock(int64_t at_us);
void orbit_clear_clock(void);
void orbit_set_mode(bool quiet, bool playing);
void orbit_select(orbit_scene_t scene);
void orbit_reset_view(void);
orbit_scene_t orbit_selected(void);
const char *orbit_scene_name(orbit_scene_t scene);
void orbit_pad_colors(uint8_t colors[12]);
