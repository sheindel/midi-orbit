#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LIGHT_OFF, LIGHT_RED, LIGHT_GREEN, LIGHT_BLUE, LIGHT_WHITE,
    LIGHT_DIM_RED, LIGHT_DIM_GREEN, LIGHT_DIM_BLUE,
    LIGHT_FAINT_RED, LIGHT_FAINT_GREEN, LIGHT_FAINT_BLUE
} light_color_t;

typedef enum {
    LIGHT_OCTAVES, LIGHT_RIPPLE, LIGHT_WASH, LIGHT_DISABLED, LIGHT_BLOOM,
    LIGHT_COMETS, LIGHT_BASS_TREBLE, LIGHT_GHOSTS, LIGHT_SEQUENCER, LIGHT_SCREEN, LIGHT_MODE_COUNT
} light_mode_t;

enum { LIGHT_SEQUENCE_STEPS = 16 };

typedef struct {
    int64_t at_us;
    unsigned pixel;
    uint8_t note, velocity;
} light_hit_t;

typedef struct {
    int64_t released_at;
    unsigned pixel;
    bool held;
    bool seen;
} light_key_t;

typedef struct {
    light_hit_t hits[8];
    unsigned next, count;
    light_key_t keys[128];
    light_color_t steps[LIGHT_SEQUENCE_STEPS];
    int64_t sequence_start;
} light_pattern_t;

light_color_t light_octave_color(unsigned note);
void light_pattern_key(light_pattern_t *pattern, unsigned pixel, unsigned note, uint8_t velocity, int64_t now);
void light_pattern_toggle_step(light_pattern_t *pattern, unsigned step);
light_color_t light_pattern_pixel(const light_pattern_t *pattern, light_mode_t mode, unsigned pixel,
                                  unsigned width, int64_t now);
