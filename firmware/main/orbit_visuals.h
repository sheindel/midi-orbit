#pragma once

#include "orbit.h"
#include "orbit_panel.h"

enum { CENTER = ORBIT_SIZE / 2, PITCHES = 12, NOTES = 128, ORBIT_HITS = 192 };

typedef struct { int x, y; } point_t;

typedef struct {
    uint32_t started, released;
    uint8_t velocity;
    bool held;
} note_t;

typedef struct {
    uint32_t started, ended;
    uint8_t note, velocity;
    bool held, live;
} orbit_hit_t;

typedef struct {
    note_t notes[NOTES];
    orbit_hit_t hits[ORBIT_HITS];
    uint32_t next_hit;
    unsigned hit_count;
    uint32_t heat[NOTES];
    uint32_t strikes;
    uint64_t velocity_total;
    uint32_t session_start;
    unsigned velocity_peak, clock_period_us;
    uint32_t clock_at;
    int latest, bend;
    uint8_t mod;
    uint8_t cc[128], cc_seen[16], pads[16];
} orbit_snapshot_t;

extern const uint32_t palette[PITCHES];
extern const char *const names[PITCHES];

uint16_t ink(uint32_t color, unsigned intensity);
void pixel(int x, int y, uint16_t color);
void disk(point_t center, int radius, uint16_t color);
void ring(point_t center, int radius, uint16_t color);
point_t polar(point_t origin, float angle, float radius);
void label(const char *text, int center_x, int y, int scale, uint16_t color);
void orbit_draw_visual(orbit_scene_t scene, const orbit_snapshot_t *state, uint32_t now,
                       bool entered, bool reset);
