#include "orbit_visuals.h"
#include "midi_songs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TURN 6.283185307f
#define LIGHT ink(0xF1F5FF, 255)
#define MUTED ink(0xA9BEDD, 230)
#define GRID ink(0x456089, 150)
#define ACCENT ink(0xA4EECC, 255)

static const point_t center = {CENTER, CENTER};
static const uint8_t fifths[] = {0, 7, 2, 9, 4, 11, 6, 1, 8, 3, 10, 5};

static int clamp(int n, int low, int high)
{
    return n < low ? low : n > high ? high : n;
}

static void rectangle(int x, int y, int width, int height, uint16_t color)
{
    for (int dy = 0; dy < height; ++dy) {
        for (int dx = 0; dx < width; ++dx) pixel(x + dx, y + dy, color);
    }
}

static void line(point_t a, point_t b, uint16_t color)
{
    int dx = abs(b.x - a.x), dy = -abs(b.y - a.y);
    int sx = a.x < b.x ? 1 : -1, sy = a.y < b.y ? 1 : -1;
    int error = dx + dy;
    for (;;) {
        pixel(a.x, a.y, color);
        if (a.x == b.x && a.y == b.y) break;
        int twice = 2 * error;
        if (twice >= dy) { error += dy; a.x += sx; }
        if (twice <= dx) { error += dx; a.y += sy; }
    }
}

static float angle(unsigned pitch, unsigned count)
{
    return (pitch / (float)count - 0.25f) * TURN;
}

static const orbit_hit_t *recent(const orbit_snapshot_t *state, unsigned age)
{
    return &state->hits[(state->next_hit - 1 - age) % ORBIT_HITS];
}

static unsigned pitches(const orbit_snapshot_t *state, uint8_t peaks[PITCHES], int *bass)
{
    unsigned mask = 0;
    *bass = -1;
    for (unsigned key = 0; key < NOTES; ++key) {
        if (!state->notes[key].held) continue;
        unsigned pitch = key % PITCHES;
        mask |= 1u << pitch;
        if (state->notes[key].velocity > peaks[pitch]) peaks[pitch] = state->notes[key].velocity;
        if (*bass < 0) *bass = pitch;
    }
    return mask;
}

static int chord(unsigned mask, int bass, char name[24])
{
    static const struct { unsigned notes; const char *suffix; } shapes[] = {
        {0x891, "MAJ7"}, {0x491, "7"}, {0x489, "MIN7"}, {0x449, "MIN7 B5"},
        {0x249, "DIM7"}, {0x291, "6"}, {0x289, "MIN6"}, {0x895, "MAJ9"},
        {0x091, "MAJ"}, {0x089, "MIN"}, {0x049, "DIM"}, {0x111, "AUG"},
        {0x0A1, "SUS4"}, {0x085, "SUS2"}, {0x081, "5"},
    };
    if (bass < 0) {
        strcpy(name, "PLAY A CHORD");
        return -1;
    }
    for (unsigned offset = 0; offset < PITCHES; ++offset) {
        int root = (bass + offset) % PITCHES;
        unsigned normalized = ((mask >> root) | (mask << (PITCHES - root))) & 0xFFF;
        for (unsigned i = 0; i < sizeof(shapes) / sizeof(shapes[0]); ++i) {
            if (normalized != shapes[i].notes) continue;
            if (root == bass) snprintf(name, 24, "%s %s", names[root], shapes[i].suffix);
            else snprintf(name, 24, "%s %s/%s", names[root], shapes[i].suffix, names[bass]);
            return root;
        }
    }
    snprintf(name, 24, "%s", (mask & (mask - 1)) ? "CUSTOM VOICING" : names[bass]);
    return -1;
}

static void wheel(const orbit_snapshot_t *state, bool harmonic)
{
    uint8_t peaks[PITCHES] = {0};
    int bass;
    unsigned mask = pitches(state, peaks, &bass);
    char title[24];
    int root = chord(mask, bass, title);
    int focus = root >= 0 ? root : state->latest >= 0 ? state->latest % PITCHES : -1;
    point_t linked[PITCHES];
    unsigned count = 0;
    ring(center, 149, GRID);
    if (harmonic) ring(center, 106, GRID);
    for (unsigned slot = 0; slot < PITCHES; ++slot) {
        unsigned pitch = harmonic ? fifths[slot] : slot;
        if (peaks[pitch]) linked[count++] = polar(center, angle(slot, PITCHES), 149);
    }
    if (!harmonic && count >= 2) {
        for (unsigned i = 0; i < count; ++i) line(linked[i], linked[(i + 1) % count], MUTED);
    }
    for (unsigned slot = 0; slot < PITCHES; ++slot) {
        unsigned pitch = harmonic ? fifths[slot] : slot;
        float theta = angle(slot, PITCHES);
        point_t p = polar(center, theta, 149);
        int neighbor = focus >= 0 ? ((int)pitch - focus + PITCHES) % PITCHES : -1;
        bool highlighted = harmonic && (neighbor == 0 || neighbor == 5 || neighbor == 7);
        disk(p, 17 + peaks[pitch] / 18, ink(palette[pitch], peaks[pitch] ? 66 + peaks[pitch] : highlighted ? 90 : 24));
        ring(p, 18 + peaks[pitch] / 18, ink(palette[pitch], highlighted || peaks[pitch] ? 255 : 130));
        label(names[pitch], p.x, p.y - 7, 2, LIGHT);
        if (harmonic) {
            int relative = (pitch + 9) % PITCHES;
            char minor[7];
            snprintf(minor, sizeof(minor), "%sMIN", names[relative]);
            point_t q = polar(center, theta, 106);
            label(minor, q.x, q.y - 4, 1, peaks[relative] ? ink(palette[relative], 255) : MUTED);
        }
    }
    if (harmonic) label(title, CENTER, 226, strlen(title) > 13 ? 2 : 3, LIGHT);
    else label(count ? title : "PLAY A NOTE", CENTER, 231, 2, MUTED);
}

static void live_chord(const orbit_snapshot_t *state)
{
    uint8_t peaks[PITCHES] = {0};
    int bass;
    unsigned mask = pitches(state, peaks, &bass);
    char title[24];
    int root = chord(mask, bass, title);
    if (bass < 0) {
        label(title, CENTER, 224, 3, LIGHT);
        return;
    }
    int scale = clamp(52 / (int)strlen(title), 2, 7);
    label(title, CENTER, 155, scale, root >= 0 ? ink(palette[root], 255) : LIGHT);
    snprintf(title, sizeof(title), "BASS %s", names[bass]);
    label(title, CENTER, 229, 2, MUTED);
    unsigned count = 0;
    for (unsigned pitch = 0; pitch < PITCHES; ++pitch) count += peaks[pitch] != 0;
    unsigned column = 0;
    for (unsigned i = 0; i < PITCHES; ++i) {
        unsigned pitch = (bass + i) % PITCHES;
        if (!peaks[pitch]) continue;
        point_t p = {CENTER + (2 * (int)column++ - (int)count + 1) * 14, 292};
        disk(p, 13, ink(palette[pitch], 90 + peaks[pitch]));
        label(names[pitch], p.x, p.y - 4, 1, LIGHT);
    }
}

static void tonnetz(const orbit_snapshot_t *state)
{
    uint8_t peaks[PITCHES] = {0};
    int bass;
    unsigned mask = pitches(state, peaks, &bass);
    char title[24];
    chord(mask, bass, title);
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 5; ++col) {
            int p = (col * 7 + row * 4 + (row / 2) * 5) % PITCHES;
            point_t a = {100 + col * 62 + (row % 2) * 31, 144 + row * 54};
            if (col < 4) line(a, (point_t){a.x + 62, a.y}, peaks[p] && peaks[(p + 7) % PITCHES] ? ACCENT : GRID);
            if (row == 3) continue;
            // Each triangle connects a fifth, a major third and a minor third.
            int x = a.x + 31;
            if (!(row % 2) || col < 4) line(a, (point_t){x, a.y + 54}, peaks[p] && peaks[(p + 4) % PITCHES] ? ACCENT : GRID);
            if (row % 2 || col > 0) line(a, (point_t){x - 62, a.y + 54}, peaks[p] && peaks[(p + 9) % PITCHES] ? ACCENT : GRID);
        }
    }
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 5; ++col) {
            int pitch = (col * 7 + row * 4 + (row / 2) * 5) % PITCHES;
            point_t p = {100 + col * 62 + (row % 2) * 31, 144 + row * 54};
            disk(p, 15, ink(palette[pitch], peaks[pitch] ? 135 : 35));
            ring(p, 15, ink(palette[pitch], peaks[pitch] ? 255 : 120));
            label(names[pitch], p.x, p.y - 7, 2, LIGHT);
        }
    }
    label(title, CENTER, 343, 2, LIGHT);
}

static void kaleidoscope(const orbit_snapshot_t *state, uint32_t now)
{
    for (unsigned key = 0; key < NOTES; ++key) {
        const note_t *note = &state->notes[key];
        unsigned age = now - (note->held ? note->started : note->released);
        if (!note->velocity || (!note->held && age >= 800)) continue;
        float theta = (key % 12 - 5.5f) * 0.033f + (now % 10000) * (TURN / 10000);
        int radius = 42 + key * 118 / 127;
        int size = 10 + note->velocity / 4;
        unsigned glow = note->held ? 185u + note->velocity / 2 : 190 * (800 - age) / 800;
        uint16_t color = ink(palette[key % 12], glow);
        for (unsigned spoke = 0; spoke < 8; ++spoke) {
            float direction = angle(spoke, 8);
            for (int mirror = -1; mirror <= 1; mirror += 2) {
                point_t inner = polar(center, direction, radius - size);
                point_t edge = polar(center, direction + mirror * 0.19f, radius + size);
                point_t tip = polar(center, direction + mirror * 0.36f, radius);
                line(inner, edge, color);
                line(edge, tip, color);
                line(tip, inner, color);
                disk(polar(center, direction + mirror * sinf(theta) * 0.32f, radius), 3, color);
            }
        }
    }
}

static bool inside(point_t p, int radius)
{
    int x = p.x - CENTER, y = p.y - CENTER;
    return x * x + y * y <= radius * radius;
}

static void effects(orbit_scene_t scene, const orbit_snapshot_t *state, uint32_t now)
{
    bool fireworks = scene == ORBIT_FIREWORKS;
    bool paint = scene == ORBIT_PAINT;
    uint32_t lifetime = paint ? 24000 : 1450;
    point_t previous = {-1, -1};
    unsigned limit = paint ? state->hit_count : (unsigned)clamp(state->hit_count, 0, 28);
    for (unsigned i = limit; i > 0; --i) {
        const orbit_hit_t *hit = recent(state, i - 1);
        unsigned age = now - hit->started;
        if (age >= lifetime) continue;
        unsigned pitch = hit->note % 12;
        float heading = angle(pitch, PITCHES);
        point_t origin = polar(center, heading, paint ? 32 + hit->note * 112 / 127 : 77);
        unsigned glow = 255 - 220 * age / lifetime;
        uint16_t color = ink(palette[pitch], glow);
        if (paint) {
            if (previous.x >= 0) line(previous, origin, ink(palette[pitch], glow / 2));
            disk(origin, 5 + hit->velocity / 8, color);
            ring(origin, 9 + hit->velocity / 8, color);
            previous = origin;
        } else if (scene == ORBIT_RIPPLES) {
            int radius = 4 + age * (45 + hit->velocity / 3 + state->mod / 5) / lifetime;
            ring(origin, radius, color);
            ring(origin, radius + 2, ink(palette[pitch], glow / 2));
        } else {
            float time = age / 1000.0f;
            if (fireworks && age < 270) {
                point_t rocket = {origin.x, 340 - age * (340 - origin.y) / 270};
                line(rocket, (point_t){rocket.x, rocket.y + 11}, color);
                disk(rocket, 3, LIGHT);
                continue;
            }
            if (fireworks) time -= 0.27f;
            for (unsigned j = 0; j < (unsigned)(5 + hit->velocity / 10); ++j) {
                float direction = (fireworks ? angle(j, 17) : heading + (j % 7 - 3.0f) * 0.24f);
                float speed = 22 + (j * 23 % 35) + hit->velocity * 0.63f;
                point_t p = polar(origin, direction, speed * time);
                p.y += (fireworks ? 38 : 18) * time * time;
                if (inside(p, 196)) disk(p, 1 + hit->velocity / 43, color);
            }
        }
    }
    if (paint) label("CLEAR", CENTER, 350, 2, ACCENT);
}

static void constellation(const orbit_snapshot_t *state, uint32_t now)
{
    point_t previous = {-1, -1};
    for (unsigned i = state->hit_count < 35 ? state->hit_count : 35; i > 0; --i) {
        const orbit_hit_t *hit = recent(state, i - 1);
        uint32_t age = now - hit->started;
        if (age > 9000) continue;
        float theta = angle(hit->note % 12, PITCHES) + (hit->note / 12) * 0.075f;
        point_t p = polar(center, theta, 34 + (hit->note * 47 % 136));
        uint16_t color = ink(palette[hit->note % 12], 255 - age / 44);
        if (previous.x >= 0) line(previous, p, ink(palette[hit->note % 12], 104 - age / 90));
        disk(p, 2 + hit->velocity / 37, color);
        if (age < 350) ring(p, 9, color);
        previous = p;
    }
}

static void scope(const orbit_snapshot_t *state, uint32_t now)
{
    for (int x = 96; x <= 384; x += 24) line((point_t){x, 143}, (point_t){x, 333}, GRID);
    for (int y = 143; y <= 333; y += 24) line((point_t){96, y}, (point_t){384, y}, GRID);
    float phase[6], frequency[6], strength[6], sum = 0;
    unsigned count = 0;
    for (unsigned key = 0; key < NOTES && count < 6; ++key) {
        const note_t *note = &state->notes[key];
        uint32_t release = now - note->released;
        if (!note->velocity || (!note->held && release >= 260)) continue;
        float hz = 440 * exp2f(((float)key - 69 + state->bend / 4096.0f) / 12);
        frequency[count] = fminf(hz, 7600) * (TURN / 20000);
        phase[count] = fmodf((now % 10000) * 0.001f * hz, 1) * TURN;
        strength[count] = note->velocity * (note->held ? 1.0f : (260 - release) / 260.0f);
        sum += strength[count];
        ++count;
    }
    if (sum < 120) sum = 120;
    point_t previous = {96, CENTER};
    for (int x = 96; x <= 384; x += 2) {
        float value = 0;
        for (unsigned i = 0; i < count; ++i) {
            value += sinf(phase[i] + (x - 96) * frequency[i]) * strength[i];
        }
        point_t p = {x, CENTER + (int)(value * 84 / sum)};
        line((point_t){previous.x, previous.y + 3}, (point_t){p.x, p.y + 3}, ink(0x45FFB4, 65));
        line(previous.x == x ? p : previous, p, ink(0x79FFB4, 255));
        previous = p;
    }
    label("MIDI SYNTH TRACE", CENTER, 353, 1, MUTED);
}

static void piano_roll(const orbit_snapshot_t *state, uint32_t now)
{
    enum { LEFT = 82, RIGHT = 395, TOP = 130, BOTTOM = 342, WINDOW = 4500 };
    int low = 48, high = 83;
    for (unsigned i = 0; i < state->hit_count; ++i) {
        const orbit_hit_t *hit = recent(state, i);
        if (!hit->held && now - hit->ended > WINDOW) continue;
        if (hit->note < low) low = hit->note / 12 * 12;
        if (hit->note > high) high = hit->note / 12 * 12 + 11;
    }
    for (int i = 0; i <= 4; ++i) {
        int x = LEFT + i * (RIGHT - LEFT) / 4;
        line((point_t){x, TOP}, (point_t){x, BOTTOM}, GRID);
    }
    for (int key = low; key <= high; key += 12) {
        int y = BOTTOM - (key - low) * (BOTTOM - TOP) / (high - low);
        line((point_t){LEFT, y}, (point_t){RIGHT, y}, GRID);
        char text[16];
        snprintf(text, sizeof(text), "C%d", key / 12 - 1);
        label(text, LEFT - 14, y - 3, 1, MUTED);
    }
    for (unsigned i = state->hit_count; i > 0; --i) {
        const orbit_hit_t *hit = recent(state, i - 1);
        unsigned end = hit->held ? 0 : now - hit->ended;
        if (end > WINDOW) continue;
        unsigned start = now - hit->started;
        if (start > WINDOW) start = WINDOW;
        int x = RIGHT - start * (RIGHT - LEFT) / WINDOW;
        int stop = RIGHT - end * (RIGHT - LEFT) / WINDOW;
        int y = BOTTOM - (hit->note - low) * (BOTTOM - TOP) / (high - low);
        rectangle(x, y - 2, clamp(stop - x, 2, RIGHT - LEFT), 4, ink(palette[hit->note % 12], 126 + hit->velocity));
    }
    label("LAST 4.5 SECONDS", CENTER, 362, 1, MUTED);
}

static void notation(const orbit_snapshot_t *state, uint32_t now)
{
    static const unsigned degree[] = {0, 0, 1, 1, 2, 3, 3, 4, 4, 5, 5, 6};
    static const unsigned sharps = 0x54A;
    // Line coordinates represent E4-G4-B4-D5-F5 and G2-B2-D3-F3-A3.
    for (unsigned staff = 0; staff < 2; ++staff) {
        int bottom = staff ? 315 : 215;
        for (int row = 0; row < 5; ++row) line((point_t){90, bottom - row * 12}, (point_t){389, bottom - row * 12}, MUTED);
        label(staff ? "F" : "G", 105, bottom - 34, 2, LIGHT);
    }
    unsigned drawn = 0;
    for (unsigned i = 0; i < state->hit_count && drawn < 8; ++i) {
        const orbit_hit_t *hit = recent(state, i);
        if (now - hit->started > 8000 && !hit->held) continue;
        int pitch = hit->note % 12;
        int step = hit->note / 12 * 7 + degree[pitch];
        bool bass = hit->note < 60;
        int x = 366 - drawn++ * 32;
        int from_bottom = step - (bass ? 25 : 37);
        int bottom = bass ? 315 : 215;
        if (from_bottom < -6 || from_bottom > 14) {
            char text[8];
            snprintf(text, sizeof(text), "%s%d", names[pitch], hit->note / 12 - 1);
            label(text, x, bass ? 353 : 123, 1, MUTED);
            continue;
        }
        uint16_t color = ink(palette[pitch], hit->held ? 255 : 170);
        for (int ledger = -2; ledger >= from_bottom; ledger -= 2) {
            int y = bottom - ledger * 6;
            line((point_t){x - 10, y}, (point_t){x + 10, y}, MUTED);
        }
        for (int ledger = 10; ledger <= from_bottom; ledger += 2) {
            int y = bottom - ledger * 6;
            line((point_t){x - 10, y}, (point_t){x + 10, y}, MUTED);
        }
        int y = bottom - from_bottom * 6;
        disk((point_t){x, y}, 5, color);
        line((point_t){x + 5, y}, (point_t){x + 5, y - 20}, color);
        if (sharps & (1u << pitch)) label("#", x - 12, y - 4, 1, LIGHT);
    }
    label("PITCH HISTORY", CENTER, 378, 1, MUTED);
}

static void velocity(const orbit_snapshot_t *state)
{
    enum { BARS = 24, Y = 312 };
    for (unsigned tick = 0; tick <= 4; ++tick) {
        int y = Y - tick * 42;
        line((point_t){99, y}, (point_t){381, y}, GRID);
    }
    for (unsigned i = 0; i < BARS && i < state->hit_count; ++i) {
        const orbit_hit_t *hit = recent(state, i);
        int height = hit->velocity * 166 / 127;
        rectangle(371 - i * 11, Y - height, 7, height, ink(palette[hit->note % 12], 120 + hit->velocity));
    }
    char text[32];
    if (state->hit_count) {
        snprintf(text, sizeof(text), "LAST %u   PEAK %u", recent(state, 0)->velocity, state->velocity_peak);
    } else {
        strcpy(text, "PLAY A NOTE");
    }
    label(text, CENTER, 345, 2, LIGHT);
}

static unsigned onset_interval(const orbit_snapshot_t *state, uint32_t now, uint32_t *onset)
{
    unsigned intervals[7], count = 0;
    if (!state->hit_count || now - recent(state, 0)->started > 2500) return 0;
    *onset = recent(state, 0)->started;
    uint32_t newer = *onset;
    for (unsigned i = 1; i < state->hit_count && count < 7; ++i) {
        uint32_t older = recent(state, i)->started;
        unsigned gap = newer - older;
        if (gap > 1500) break;
        if (gap < 135) continue;
        newer = older;
        unsigned j = count++;
        for (; j > 0 && gap < intervals[j - 1]; --j) intervals[j] = intervals[j - 1];
        intervals[j] = gap;
    }
    if (count < 3) return 0;
    unsigned pulse = intervals[count / 2];
    // Fast note subdivisions can represent a slower beat.
    while (pulse < 300) pulse *= 2;
    return pulse;
}

static void tempo(const orbit_snapshot_t *state, uint32_t now)
{
    bool clock = state->clock_period_us && now - state->clock_at < 500;
    uint32_t phase_start = 0;
    unsigned interval = clock ? state->clock_period_us * 24 / 1000 : onset_interval(state, now, &phase_start);
    char text[20];
    if (interval) snprintf(text, sizeof(text), "%u BPM", (60000 + interval / 2) / interval);
    else strcpy(text, "-- BPM");
    for (unsigned i = 0; i < 48; ++i) disk(polar(center, angle(i, 48), 117), i % 12 ? 2 : 4, GRID);
    // MIDI clock gives tempo even when it has no start/position reference.
    if (interval && !clock) {
        unsigned phase = (now - phase_start) % interval;
        disk(polar(center, angle(phase, interval), 117), 7, ACCENT);
    }
    label(text, CENTER, 207, 5, LIGHT);
    label(clock ? "MIDI CLOCK" : interval ? "ESTIMATED FROM NOTES" : "PLAY A STEADY BEAT", CENTER, 267, 2, MUTED);
}

static void session(const orbit_snapshot_t *state, uint32_t now)
{
    unsigned unique = 0, current = 0;
    for (unsigned note = 0; note < NOTES; ++note) {
        unique += state->heat[note] > 0;
        current += state->notes[note].held;
    }
    unsigned secs = state->strikes ? (now - state->session_start) / 1000 : 0;
    char text[32];
    snprintf(text, sizeof(text), "%u:%02u", secs / 60, secs % 60);
    label(text, CENTER, 140, 5, LIGHT);
    snprintf(text, sizeof(text), "%lu STRIKES", (unsigned long)state->strikes);
    label(text, CENTER, 209, 3, LIGHT);
    snprintf(text, sizeof(text), "%u UNIQUE   %u SOUNDING", unique, current);
    label(text, CENTER, 254, 2, MUTED);
    unsigned average = state->strikes ? state->velocity_total / state->strikes : 0;
    snprintf(text, sizeof(text), "VELOCITY %u AVG   %u PEAK", average, state->velocity_peak);
    label(text, CENTER, 291, 2, MUTED);
    label("RESET", CENTER, 350, 2, ACCENT);
}

static void heatmap(const orbit_snapshot_t *state)
{
    unsigned peak = 1;
    for (unsigned key = 0; key < NOTES; ++key) {
        if (state->heat[key] > peak) peak = state->heat[key];
    }
    uint32_t maximum = 0;
    int hottest = -1;
    for (unsigned key = 0; key < NOTES; ++key) {
        int pitch = key % PITCHES;
        int x = 114 + pitch * 21, y = 127 + (10 - key / 12) * 17;
        unsigned hits = state->heat[key];
        unsigned glow = 24 + (uint64_t)hits * 231 / peak;
        rectangle(x, y, 18, 13, ink(palette[pitch], glow));
        if (state->notes[key].held) rectangle(x, y, 18, 2, LIGHT);
        if (hits > maximum) { maximum = hits; hottest = key; }
    }
    for (unsigned pitch = 0; pitch < PITCHES; ++pitch) {
        label(names[pitch], 123 + pitch * 21, 317, 1, MUTED);
    }
    char text[32];
    if (hottest >= 0) snprintf(text, sizeof(text), "%s%d   %lu STRIKES", names[hottest % 12],
                               hottest / 12 - 1, (unsigned long)maximum);
    else strcpy(text, "PLAY TO ADD HEAT");
    label(text, CENTER, 335, 1, MUTED);
    label("RESET", CENTER, 359, 2, ACCENT);
}

typedef struct {
    uint32_t next_hit, reveal_at, judged_at, seed;
    unsigned score, step, length;
    uint8_t target, sequence[8];
    bool hit;
} game_t;

static uint8_t next_pitch(game_t *game)
{
    game->seed = game->seed * 1664525u + 1013904223u;
    return (game->seed >> 16) % PITCHES;
}

static void game_scene(orbit_scene_t scene, const orbit_snapshot_t *state, uint32_t now, bool reset)
{
    static game_t game;
    bool memory = scene == ORBIT_MEMORY_GAME;
    if (reset) {
        game = (game_t){ .next_hit = state->next_hit, .reveal_at = now, .seed = now, .length = 2 };
        game.target = next_pitch(&game);
        for (unsigned i = 0; i < sizeof(game.sequence); ++i) game.sequence[i] = next_pitch(&game);
    }
    unsigned available = state->next_hit - game.next_hit;
    if (available > state->hit_count) available = state->hit_count;
    for (unsigned i = available; i > 0; --i) {
        const orbit_hit_t *hit = recent(state, i - 1);
        if (!hit->live) continue;
        unsigned pitch = hit->note % PITCHES;
        if (!memory) {
            game.hit = pitch == game.target;
            game.judged_at = now;
            if (game.hit) {
                ++game.score;
                game.target = (game.target + 1 + next_pitch(&game) % 11) % PITCHES;
            }
        } else {
            if ((int32_t)(hit->started - game.reveal_at) < (int32_t)(game.length * 650)) continue;
            if (pitch != game.sequence[game.step]) {
                game.step = 0;
                game.reveal_at = now;
                game.hit = false;
            } else if (++game.step == game.length) {
                ++game.score;
                game.hit = true;
                game.step = 0;
                if (game.length < sizeof(game.sequence)) ++game.length;
                else for (unsigned j = 0; j < sizeof(game.sequence); ++j) game.sequence[j] = next_pitch(&game);
                game.reveal_at = now;
            }
        }
    }
    game.next_hit = state->next_hit;
    char text[20];
    snprintf(text, sizeof(text), "SCORE %u", game.score);
    label(text, CENTER, 311, 2, MUTED);
    if (!memory) {
        label("PLAY THIS PITCH", CENTER, 143, 2, MUTED);
        label(names[game.target], CENTER, 188, 10, ink(palette[game.target], 255));
        bool feedback = game.judged_at && now - game.judged_at < 760;
        label(feedback ? (game.hit ? "MATCHED" : "TRY AGAIN") : "ANY OCTAVE", CENTER, 274, 2,
              feedback && game.hit ? ACCENT : MUTED);
        return;
    }
    unsigned show = (now - game.reveal_at) / 650;
    if (show < game.length) {
        unsigned pitch = game.sequence[show];
        label("WATCH THE SEQUENCE", CENTER, 143, 2, MUTED);
        if ((now - game.reveal_at) % 650 < 490) label(names[pitch], CENTER, 190, 8, ink(palette[pitch], 255));
    } else {
        label("PLAY THE SEQUENCE", CENTER, 143, 2, MUTED);
        for (unsigned i = 0; i < game.length; ++i) {
            point_t p = {CENTER + (2 * (int)i - (int)game.length + 1) * 15, CENTER};
            disk(p, 9, i < game.step ? ACCENT : GRID);
        }
    }
    label("ANY OCTAVE", CENTER, 273, 2, MUTED);
}

static uint32_t mix_color(uint32_t a, uint32_t b, unsigned amount)
{
    uint32_t color = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        unsigned channel = (((a >> shift) & 255) * (64 - amount) + ((b >> shift) & 255) * amount) / 64;
        color |= channel << shift;
    }
    return color;
}

static unsigned note_glow(const note_t *note, uint32_t now, unsigned fade)
{
    unsigned peak = 128 + note->velocity;
    if (!note->velocity) return 0;
    if (note->held) return peak;
    uint32_t age = now - note->released;
    return age < fade ? peak * (fade - age) / fade : 0;
}

static void note_label(uint8_t key, int y, int scale)
{
    char text[8];
    snprintf(text, sizeof(text), "%s%d", names[key % PITCHES], key / PITCHES - 1);
    label(text, CENTER, y, scale, ink(palette[key % PITCHES], 255));
}

static void draw_knob(point_t center, unsigned value, bool received)
{
    const float start = 2.3561945f;
    const float sweep = 4.7123890f;
    disk(center, 14, ink(0x243853, 255));
    ring(center, 14, ink(0x577596, 255));
    for (unsigned tick = 0; tick <= 12; ++tick) {
        bool lit = received && tick * 127 <= 12 * value;
        disk(polar(center, start + sweep * tick / 12, 20), 1,
             ink(lit ? 0x63EDD5 : 0x344C69, 255));
    }
    if (received) {
        float angle = start + sweep * value / 127;
        disk(polar(center, angle, 9), 3, ink(0x97FCE7, 255));
    }
}

static bool black_key(int key)
{
    return (0x54Au & (1u << (key % PITCHES))) != 0;
}

static void draw_keys(int first, const note_t snapshot[NOTES], uint32_t now)
{
    enum { KEY_X = 66, KEY_Y = 253, WHITE_WIDTH = 12, WHITE_COUNT = 29, WHITE_HEIGHT = 94 };
    rectangle(KEY_X - 4, KEY_Y - 4, WHITE_WIDTH * WHITE_COUNT + 8, WHITE_HEIGHT + 10,
         ink(0x283B57, 255));
    // Lay down the white keys first, then overlay the accidentals.
    for (unsigned black = 0; black <= 1; ++black) {
        int x = KEY_X;
        for (int key = first; key <= first + 48; ++key) {
            bool accidental = black_key(key);
            if (accidental == black) {
                unsigned glow = key < NOTES ? (note_glow(&snapshot[key], now, 180) + 3) / 4 : 0;
                uint32_t hue = palette[key % PITCHES];
                if (black) {
                    rectangle(x - 4, KEY_Y, 9, 59, ink(0x0B1326, 255));
                    rectangle(x - 3, KEY_Y + 2, 7, 53, ink(mix_color(0x243551, hue, glow), 255));
                } else {
                    rectangle(x, KEY_Y, WHITE_WIDTH - 1, WHITE_HEIGHT, ink(0x8EA8B9, 255));
                    rectangle(x, KEY_Y, WHITE_WIDTH - 1, WHITE_HEIGHT - 7,
                         ink(mix_color(0xDBE7EB, hue, glow), 255));
                }
            }
            if (!accidental) x += WHITE_WIDTH;
        }
    }
}

static void keyboard_controller(const orbit_snapshot_t *state, uint32_t now)
{
    int last = state->latest;
    static int first_key = 36;
    // Keep the 49-key window steady unless a transposed note falls outside it.
    if (last < 0) first_key = 36;
    else if (last < first_key) first_key = last / PITCHES * PITCHES;
    else if (last > first_key + 48) first_key = (last + PITCHES - 1) / PITCHES * PITCHES - 48;

    const uint16_t text = ink(0xB3C9DE, 255);
    const uint16_t accent = ink(0x63EDD5, 255);
    const uint16_t track = ink(0x344C69, 255);
    ring((point_t){ CENTER, CENTER }, 225, ink(0x355172, 255));
    label("KNOBS", CENTER, 87, 1, text);
    label("FADERS", CENTER, 167, 1, text);
    for (int i = 0; i < 8; ++i) {
        int x = 79 + i * 46;
        char number[] = { '1' + i, '\0' };
        unsigned cc = 21 + i;
        draw_knob((point_t){ x, 123 }, state->cc[cc], state->cc_seen[cc / 8] & (1u << (cc % 8)));
        label(number, x, 147, 1, text);
    }
    for (int i = 0; i < 9; ++i) {
        int x = 92 + i * 37;
        char number[] = { '1' + i, '\0' };
        rectangle(x - 1, 182, 3, 48, track);
        unsigned cc = i == 8 ? 7 : 41 + i;
        if (state->cc_seen[cc / 8] & (1u << (cc % 8))) {
            int travel = state->cc[cc] * 42 / 127;
            rectangle(x - 1, 224 - travel, 3, travel + 6, ink(0x2F897E, 255));
            rectangle(x - 7, 224 - travel, 15, 5, accent);
        }
        label(number, x, 234, 1, state->cc[51 + i] ? accent : text);
    }

    draw_keys(first_key, state->notes, now);
    for (int i = 0; i < 8; ++i) {
        int pad = i / 4 * 8 + i % 4;
        for (int row = 0; row < 2; ++row) {
            int index = pad + (row ? 0 : 4);
            rectangle(104 + i * 11, 359 + row * 10, 9, 8,
                      ink(palette[index % PITCHES], state->pads[index] ? 255 : 70));
        }
    }
    static const uint8_t buttons[] = {103, 102, 104, 105, 112, 113, 114, 115, 116, 117};
    for (unsigned i = 0; i < sizeof(buttons); ++i) {
        rectangle(288 + i * 9, 363, 7, 7, state->cc[buttons[i]] ? accent : track);
    }
    if (last >= 0) note_label(last, 362, 3);
    label("PITCH", 167, 390, 1, text);
    label("MOD", 313, 390, 1, text);
    rectangle(120, 405, 95, 3, track);
    rectangle(266, 405, 95, 3, track);
    rectangle(166, 402, 3, 9, text);
    int pitch_x = 167 + state->bend * 46 / 8192;
    disk((point_t){ pitch_x, 406 }, 4, accent);
    int level = state->mod * 94 / 127;
    rectangle(266, 405, level + 1, 3, accent);
    disk((point_t){ 266 + level, 406 }, 4, accent);
}

static void looper(void)
{
    take_status_t status = midi_songs_take_status();
    if (status == TAKE_RECORDING) {
        disk((point_t){CENTER, 191}, 12, ink(0xFF5375, 255));
        label("RECORDING", CENTER, 226, 4, LIGHT);
    } else if (status == TAKE_LOOPING) {
        ring((point_t){CENTER, 191}, 14, ACCENT);
        label("LOOPING", CENTER, 226, 4, LIGHT);
    } else {
        label(status == TAKE_READY ? "TAKE READY" : "PLAY A PHRASE", CENTER, 213, 3, LIGHT);
    }
    if (status != TAKE_RECORDING) label("RECORD", 156, 351, 2, ACCENT);
    const char *action = status == TAKE_RECORDING ? "FINISH AND LOOP" :
                         status == TAKE_LOOPING ? "STOP" : status == TAKE_READY ? "LOOP" : "";
    label(action, 296, 351, 2, ACCENT);
}

void orbit_draw_visual(orbit_scene_t scene, const orbit_snapshot_t *state, uint32_t now,
                       bool entered, bool reset)
{
    int title_y = 84;
    switch (scene) {
    case ORBIT_CHROMATIC: case ORBIT_FIFTHS:
        title_y = 55;
        wheel(state, scene == ORBIT_FIFTHS);
        break;
    case ORBIT_CHORDS: live_chord(state); break;
    case ORBIT_TONNETZ: tonnetz(state); break;
    case ORBIT_KALEIDOSCOPE: kaleidoscope(state, now); break;
    case ORBIT_PARTICLES: case ORBIT_RIPPLES: case ORBIT_PAINT: case ORBIT_FIREWORKS:
        effects(scene, state, now);
        break;
    case ORBIT_CONSTELLATION: constellation(state, now); break;
    case ORBIT_SCOPE: scope(state, now); break;
    case ORBIT_ROLL: piano_roll(state, now); break;
    case ORBIT_NOTATION: notation(state, now); break;
    case ORBIT_VELOCITY: velocity(state); break;
    case ORBIT_TEMPO: tempo(state, now); break;
    case ORBIT_SESSION: session(state, now); break;
    case ORBIT_HEATMAP: heatmap(state); break;
    case ORBIT_PITCH_GAME: case ORBIT_MEMORY_GAME: game_scene(scene, state, now, entered || reset); break;
    case ORBIT_KEYBOARD: title_y = 51; keyboard_controller(state, now); break;
    case ORBIT_LOOPER: looper(); break;
    default: return;
    }
    label(orbit_scene_name(scene), CENTER, title_y, 2, LIGHT);
}
