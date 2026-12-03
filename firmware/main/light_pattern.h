#pragma once

#include <stdint.h>

typedef enum {
    LIGHT_OFF, LIGHT_RED, LIGHT_GREEN, LIGHT_BLUE, LIGHT_WHITE
} light_color_t;

typedef enum {
    LIGHT_OCTAVES, LIGHT_RIPPLE, LIGHT_WASH, LIGHT_DISABLED, LIGHT_MODE_COUNT
} light_mode_t;

typedef struct {
    int64_t at_us;
    unsigned pixel;
    light_color_t color;
    uint8_t velocity;
} light_hit_t;

typedef struct {
    light_hit_t hits[8];
    unsigned next;
    unsigned count;
} light_pattern_t;

light_color_t light_octave_color(unsigned note);
void light_pattern_hit(light_pattern_t *pattern, unsigned pixel, unsigned note, uint8_t velocity, int64_t now);
light_color_t light_pattern_pixel(const light_pattern_t *pattern, light_mode_t mode, unsigned pixel, int64_t now);
