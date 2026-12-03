#include "light_pattern.h"

light_color_t light_octave_color(unsigned note)
{
    const light_color_t colors[] = { LIGHT_BLUE, LIGHT_GREEN, LIGHT_RED };
    return colors[(note / 12) % 3];
}

void light_pattern_hit(light_pattern_t *pattern, unsigned pixel, unsigned note, uint8_t velocity, int64_t now)
{
    const unsigned capacity = sizeof(pattern->hits) / sizeof(pattern->hits[0]);
    pattern->hits[pattern->next] = (light_hit_t) { now, pixel, light_octave_color(note), velocity };
    pattern->next = (pattern->next + 1) % capacity;
    if (pattern->count < capacity) ++pattern->count;
}

light_color_t light_pattern_pixel(const light_pattern_t *pattern, light_mode_t mode, unsigned pixel, int64_t now)
{
    const unsigned capacity = sizeof(pattern->hits) / sizeof(pattern->hits[0]);
    if (mode != LIGHT_RIPPLE && mode != LIGHT_WASH) return LIGHT_OFF;
    for (unsigned i = 0; i < pattern->count; ++i) {
        const light_hit_t *hit = &pattern->hits[(pattern->next + capacity - 1 - i) % capacity];
        int64_t age = now - hit->at_us;
        if (mode == LIGHT_WASH) {
            if (age >= 320000) return LIGHT_OFF;
            return hit->velocity >= 110 && age < 65000 ? LIGHT_WHITE : hit->color;
        }
        unsigned distance = pixel >= hit->pixel ? pixel - hit->pixel : hit->pixel - pixel;
        int64_t arrival = (int64_t)distance * 60000;
        if (age >= arrival && age < arrival + 130000) {
            return hit->velocity >= 110 && age < arrival + 60000 ? LIGHT_WHITE : hit->color;
        }
    }
    return LIGHT_OFF;
}
