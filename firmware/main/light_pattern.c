#include "light_pattern.h"

light_color_t light_octave_color(unsigned note)
{
    const light_color_t colors[] = { LIGHT_BLUE, LIGHT_GREEN, LIGHT_RED };
    return colors[(note / 12) % 3];
}

static light_color_t dim(light_color_t color, bool faint)
{
    return color + (faint ? LIGHT_FAINT_RED : LIGHT_DIM_RED) - LIGHT_RED;
}

void light_pattern_key(light_pattern_t *pattern, unsigned pixel, unsigned note, uint8_t velocity, int64_t now)
{
    light_key_t *key = &pattern->keys[note];
    if (!velocity) {
        if (key->held) key->released_at = now;
        key->held = false;
        return;
    }
    *key = (light_key_t) { .pixel = pixel, .held = true, .seen = true };
    const unsigned capacity = sizeof(pattern->hits) / sizeof(pattern->hits[0]);
    pattern->hits[pattern->next] = (light_hit_t) { now, pixel, note, velocity };
    pattern->next = (pattern->next + 1) % capacity;
    if (pattern->count < capacity) ++pattern->count;
}

void light_pattern_toggle_step(light_pattern_t *pattern, unsigned step)
{
    if (step >= LIGHT_SEQUENCE_STEPS) return;
    pattern->steps[step] = pattern->steps[step] ? LIGHT_OFF : LIGHT_RED + step % 3;
}

static light_color_t bloom(const light_pattern_t *pattern, unsigned pixel)
{
    const light_color_t pitch_colors[] = {
        LIGHT_RED, LIGHT_GREEN, LIGHT_BLUE, LIGHT_RED, LIGHT_GREEN, LIGHT_BLUE,
        LIGHT_GREEN, LIGHT_BLUE, LIGHT_RED, LIGHT_GREEN, LIGHT_BLUE, LIGHT_RED
    };
    light_color_t color = LIGHT_OFF;
    unsigned nearest = 0;
    unsigned held = 0;
    for (unsigned note = 0; note < 128; ++note) {
        const light_key_t *key = &pattern->keys[note];
        if (!key->held) continue;
        unsigned distance = pixel >= key->pixel ? pixel - key->pixel : key->pixel - pixel;
        if (!held || distance < nearest) {
            nearest = distance;
            color = pitch_colors[note % 12];
        }
        ++held;
    }
    if (!held || nearest >= held * 2) return LIGHT_OFF;
    return nearest ? dim(color, nearest >= held) : color;
}

static light_color_t ghosts(const light_pattern_t *pattern, unsigned pixel, int64_t now)
{
    unsigned recent_note = 0;
    int64_t recent_age = 850000;
    for (unsigned note = 0; note < 128; ++note) {
        const light_key_t *key = &pattern->keys[note];
        if (!key->seen || key->pixel != pixel) continue;
        if (key->held) return light_octave_color(note);
        int64_t age = now - key->released_at;
        if (age < recent_age) {
            recent_age = age;
            recent_note = note;
        }
    }
    if (recent_age >= 850000) return LIGHT_OFF;
    light_color_t color = light_octave_color(recent_note);
    return recent_age < 140000 ? color : dim(color, recent_age >= 430000);
}

static light_color_t comet(const light_hit_t *hit, unsigned pixel, unsigned width, int64_t age)
{
    int direction = hit->pixel < width / 2 ? 1 : -1;
    int distance = ((int)pixel - (int)hit->pixel) * direction;
    if (distance < 0) return LIGHT_OFF;
    unsigned travel = distance;
    unsigned head = age / (100000 - hit->velocity * 550);
    unsigned range = 3 + hit->velocity / 10;
    if (travel > head || travel > range || head - travel > 3) return LIGHT_OFF;
    light_color_t color = light_octave_color(hit->note);
    if (head == travel) return hit->velocity >= 110 ? LIGHT_WHITE : color;
    return dim(color, head - travel >= 2);
}

light_color_t light_pattern_pixel(const light_pattern_t *pattern, light_mode_t mode, unsigned pixel,
                                  unsigned width, int64_t now)
{
    if (pixel >= width) return LIGHT_OFF;
    if (mode == LIGHT_BLOOM) return bloom(pattern, pixel);
    if (mode == LIGHT_GHOSTS) return ghosts(pattern, pixel, now);
    if (mode == LIGHT_SEQUENCER) {
        unsigned step = pixel * LIGHT_SEQUENCE_STEPS / width;
        unsigned playhead = ((now - pattern->sequence_start) / 250000) % LIGHT_SEQUENCE_STEPS;
        light_color_t color = pattern->steps[step];
        if (step == playhead) return color ? color : LIGHT_WHITE;
        return color ? dim(color, true) : LIGHT_OFF;
    }
    if (mode == LIGHT_OCTAVES || mode == LIGHT_DISABLED || mode == LIGHT_SCREEN) return LIGHT_OFF;

    const unsigned capacity = sizeof(pattern->hits) / sizeof(pattern->hits[0]);
    light_color_t edge = LIGHT_OFF;
    for (unsigned i = 0; i < pattern->count; ++i) {
        const light_hit_t *hit = &pattern->hits[(pattern->next + capacity - 1 - i) % capacity];
        int64_t age = now - hit->at_us;
        if (age < 0 || age >= (int64_t)width * 100000 + 320000) continue;
        if (mode == LIGHT_WASH) {
            if (age >= 320000) return LIGHT_OFF;
            return hit->velocity >= 110 && age < 65000 ? LIGHT_WHITE : light_octave_color(hit->note);
        }
        if (mode == LIGHT_COMETS) {
            light_color_t color = comet(hit, pixel, width, age);
            if (color) return color;
            continue;
        }
        if (mode == LIGHT_BASS_TREBLE) {
            bool bass = hit->note < 60;
            unsigned distance = bass ? pixel : width - 1 - pixel;
            int64_t arrival = distance * 55000;
            if (age >= arrival && age < arrival + 140000) {
                light_color_t color = bass ? LIGHT_BLUE : LIGHT_RED;
                if (edge && edge != color) return LIGHT_WHITE;
                edge = color;
            }
            continue;
        }
        unsigned distance = pixel >= hit->pixel ? pixel - hit->pixel : hit->pixel - pixel;
        int64_t arrival = (int64_t)distance * 60000;
        if (age >= arrival && age < arrival + 130000) {
            return hit->velocity >= 110 && age < arrival + 60000 ? LIGHT_WHITE : light_octave_color(hit->note);
        }
    }
    return edge;
}
