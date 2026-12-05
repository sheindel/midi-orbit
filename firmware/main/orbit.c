#include "orbit.h"
#include "orbit_visuals.h"
#include "midi_engine.h"

#include <stdbool.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define FRAME_BYTES (ORBIT_SIZE * ORBIT_SIZE * sizeof(uint16_t))

static portMUX_TYPE midi_lock = portMUX_INITIALIZER_UNLOCKED;
static orbit_snapshot_t state = { .latest = -1 };
static uint32_t open_hits[NOTES];
static int64_t last_clock_us;
static uint16_t *canvas;
static atomic_uint display_mode;
static atomic_uint selected_scene;
static atomic_uint reset_generation;
static TaskHandle_t render_task;

static const char *const scenes[ORBIT_SCENE_COUNT] = {
    "MIDI ORBIT", "KALEIDOSCOPE", "PARTICLES", "CHROMATIC WHEEL", "MIDI SCOPE",
    "RIPPLES", "CONSTELLATION", "PIANO ROLL", "CIRCLE OF FIFTHS", "LIVE CHORD",
    "TONNETZ", "LIVE NOTATION", "VELOCITY", "TEMPO", "SESSION", "KEYBOARD HEATMAP",
    "MIDI PAINT", "FIREWORKS", "MATCH THE NOTE", "NOTE MEMORY", "MIDI LOOPER", "STATUS", "KEYBOARD CONTROLLER",
};

const uint32_t palette[PITCHES] = {
    0xFF5375, 0xFF7851, 0xFFA745, 0xFFD76A, 0xC1F470, 0x75F8A7,
    0x44F3DB, 0x58D8FF, 0x6A9AFF, 0xA486FF, 0xD477FF, 0xFF75BC,
};
const char *const names[PITCHES] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B",
};

static uint32_t millis(void)
{
    return esp_timer_get_time() / 1000;
}

void orbit_note(uint8_t key, uint8_t sounding, uint8_t strike, bool live, int64_t at_us)
{
    uint32_t now = at_us / 1000;
    portENTER_CRITICAL(&midi_lock);
    note_t *note = &state.notes[key];
    if ((strike || !sounding) && note->held && state.next_hit - open_hits[key] <= state.hit_count) {
        orbit_hit_t *hit = &state.hits[open_hits[key] % ORBIT_HITS];
        hit->ended = now;
        hit->held = false;
    }
    if (strike) {
        open_hits[key] = state.next_hit;
        state.hits[state.next_hit++ % ORBIT_HITS] = (orbit_hit_t) {
            .started = now, .note = key, .velocity = strike, .held = true, .live = live,
        };
        if (state.hit_count < ORBIT_HITS) ++state.hit_count;
        note->started = now;
        state.latest = key;
        if (!state.strikes) state.session_start = now;
        ++state.strikes;
        ++state.heat[key];
        state.velocity_total += strike;
        if (strike > state.velocity_peak) state.velocity_peak = strike;
    }
    if (!sounding && note->held) note->released = now;
    if (sounding) note->velocity = sounding;
    note->held = sounding != 0;
    portEXIT_CRITICAL(&midi_lock);
}

void orbit_controls(int bend, uint8_t modulation)
{
    portENTER_CRITICAL(&midi_lock);
    state.bend = bend;
    state.mod = modulation;
    portEXIT_CRITICAL(&midi_lock);
}

void orbit_surface_input(uint8_t status, uint8_t number, uint8_t value)
{
    portENTER_CRITICAL(&midi_lock);
    if (status >> 4 == 11) {
        state.cc[number] = value;
        state.cc_seen[number / 8] |= 1u << (number % 8);
    } else if ((status == 0x99 || status == 0x89) && number >= 36 && number <= 51) {
        state.pads[number - 36] = status == 0x99 ? value : 0;
    }
    portEXIT_CRITICAL(&midi_lock);
}

void orbit_surface_clear(void)
{
    portENTER_CRITICAL(&midi_lock);
    memset(state.cc_seen, 0, sizeof(state.cc_seen));
    memset(state.cc, 0, sizeof(state.cc));
    memset(state.pads, 0, sizeof(state.pads));
    portEXIT_CRITICAL(&midi_lock);
}

void orbit_clock(int64_t at_us)
{
    portENTER_CRITICAL(&midi_lock);
    int64_t interval = at_us - last_clock_us;
    if (last_clock_us && interval >= 8000 && interval <= 130000) {
        state.clock_period_us = state.clock_period_us ? (state.clock_period_us * 7 + interval) / 8 : interval;
    } else {
        state.clock_period_us = 0;
    }
    last_clock_us = at_us;
    state.clock_at = at_us / 1000;
    portEXIT_CRITICAL(&midi_lock);
}

void orbit_clear_clock(void)
{
    portENTER_CRITICAL(&midi_lock);
    last_clock_us = 0;
    state.clock_period_us = 0;
    portEXIT_CRITICAL(&midi_lock);
}

void orbit_reset_view(void)
{
    portENTER_CRITICAL(&midi_lock);
    state.strikes = state.velocity_peak = state.velocity_total = 0;
    state.hit_count = 0;
    memset(state.heat, 0, sizeof(state.heat));
    portEXIT_CRITICAL(&midi_lock);
    atomic_fetch_add(&reset_generation, 1);
}

void orbit_pad_colors(uint8_t colors[12])
{
    uint8_t peaks[PITCHES] = {0};
    uint32_t now = millis();
    // Nearest Launchkey palette entries for the screen's pitch colors.
    static const uint8_t pad_palette[PITCHES] = {5, 9, 84, 13, 17, 21, 33, 37, 41, 49, 53, 57};
    portENTER_CRITICAL(&midi_lock);
    for (unsigned i = 0; i < NOTES; ++i) {
        const note_t *note = &state.notes[i];
        if (note->held || (note->velocity && now - note->released < 180)) {
            if (note->velocity > peaks[i % PITCHES]) peaks[i % PITCHES] = note->velocity;
        }
    }
    portEXIT_CRITICAL(&midi_lock);
    for (unsigned i = 0; i < PITCHES; ++i) colors[i] = peaks[i] ? pad_palette[i] : 0;
}

void orbit_set_mode(bool quiet, bool playing)
{
    unsigned mode = quiet ? (playing ? 2 : 1) : 0;
    if (atomic_exchange(&display_mode, mode) != mode) xTaskNotifyGive(render_task);
}

void orbit_select(orbit_scene_t scene)
{
    if (scene < ORBIT_SCENE_COUNT && scene != ORBIT_STATUS) atomic_store(&selected_scene, scene);
}

orbit_scene_t orbit_selected(void)
{
    return atomic_load(&selected_scene);
}

const char *orbit_scene_name(orbit_scene_t scene)
{
    return scenes[scene];
}

uint16_t ink(uint32_t color, unsigned intensity)
{
    unsigned r = ((color >> 16) & 255) * intensity / 255;
    unsigned g = ((color >> 8) & 255) * intensity / 255;
    unsigned b = (color & 255) * intensity / 255;
    return ((r & 248) << 8) | ((g & 252) << 3) | (b >> 3);
}

void pixel(int x, int y, uint16_t color)
{
    if ((unsigned)x < ORBIT_SIZE && (unsigned)y < ORBIT_SIZE) {
        canvas[y * ORBIT_SIZE + x] = color;
    }
}

void disk(point_t center, int radius, uint16_t color)
{
    int width = radius;
    for (int y = 0; y <= radius; ++y) {
        while (width * width + y * y > radius * radius) {
            --width;
        }
        for (int x = -width; x <= width; ++x) {
            pixel(center.x + x, center.y + y, color);
            pixel(center.x + x, center.y - y, color);
        }
    }
}

void ring(point_t center, int radius, uint16_t color)
{
    int error = 1 - radius;
    for (int x = radius, y = 0; x >= y; ++y) {
        pixel(center.x + x, center.y + y, color);
        pixel(center.x + y, center.y + x, color);
        pixel(center.x - x, center.y + y, color);
        pixel(center.x - y, center.y + x, color);
        pixel(center.x + x, center.y - y, color);
        pixel(center.x + y, center.y - x, color);
        pixel(center.x - x, center.y - y, color);
        pixel(center.x - y, center.y - x, color);
        if (error < 0) {
            error += 2 * y + 3;
        } else {
            error += 2 * (y - x) + 5;
            --x;
        }
    }
}

point_t polar(point_t origin, float angle, float radius)
{
    return (point_t){ origin.x + (int)(cosf(angle) * radius),
                      origin.y + (int)(sinf(angle) * radius) };
}

static const uint8_t glyphs['Z' - '#' + 1][7] = {
    ['#' - '#'] = {10, 31, 10, 10, 31, 10, 0},
    ['+' - '#'] = {0, 4, 4, 31, 4, 4, 0},
    ['.' - '#'] = {0, 0, 0, 0, 0, 12, 12},
    ['/' - '#'] = {1, 2, 2, 4, 8, 8, 16},
    [':' - '#'] = {0, 12, 12, 0, 12, 12, 0},
    ['-' - '#'] = {0, 0, 0, 31, 0, 0, 0},
    ['0' - '#'] = {14, 17, 19, 21, 25, 17, 14},
    ['1' - '#'] = {4, 12, 4, 4, 4, 4, 14},
    ['2' - '#'] = {14, 17, 1, 2, 4, 8, 31},
    ['3' - '#'] = {30, 1, 1, 14, 1, 1, 30},
    ['4' - '#'] = {2, 6, 10, 18, 31, 2, 2},
    ['5' - '#'] = {31, 16, 16, 30, 1, 1, 30},
    ['6' - '#'] = {14, 16, 16, 30, 17, 17, 14},
    ['7' - '#'] = {31, 1, 2, 4, 8, 8, 8},
    ['8' - '#'] = {14, 17, 17, 14, 17, 17, 14},
    ['9' - '#'] = {14, 17, 17, 15, 1, 1, 14},
    ['A' - '#'] = {14, 17, 17, 31, 17, 17, 17},
    ['B' - '#'] = {30, 17, 17, 30, 17, 17, 30},
    ['C' - '#'] = {14, 17, 16, 16, 16, 17, 14},
    ['D' - '#'] = {30, 17, 17, 17, 17, 17, 30},
    ['E' - '#'] = {31, 16, 16, 30, 16, 16, 31},
    ['F' - '#'] = {31, 16, 16, 30, 16, 16, 16},
    ['G' - '#'] = {14, 17, 16, 23, 17, 17, 14},
    ['I' - '#'] = {14, 4, 4, 4, 4, 4, 14},
    ['L' - '#'] = {16, 16, 16, 16, 16, 16, 31},
    ['M' - '#'] = {17, 27, 21, 21, 17, 17, 17},
    ['N' - '#'] = {17, 25, 21, 19, 17, 17, 17},
    ['O' - '#'] = {14, 17, 17, 17, 17, 17, 14},
    ['P' - '#'] = {30, 17, 17, 30, 16, 16, 16},
    ['R' - '#'] = {30, 17, 17, 30, 20, 18, 17},
    ['T' - '#'] = {31, 4, 4, 4, 4, 4, 4},
    ['H' - '#'] = {17, 17, 17, 31, 17, 17, 17},
    ['J' - '#'] = {7, 2, 2, 2, 18, 18, 12},
    ['K' - '#'] = {17, 18, 20, 24, 20, 18, 17},
    ['Q' - '#'] = {14, 17, 17, 17, 21, 18, 13},
    ['S' - '#'] = {15, 16, 16, 14, 1, 1, 30},
    ['U' - '#'] = {17, 17, 17, 17, 17, 17, 14},
    ['V' - '#'] = {17, 17, 17, 17, 17, 10, 4},
    ['W' - '#'] = {17, 17, 17, 21, 21, 21, 10},
    ['X' - '#'] = {17, 17, 10, 4, 10, 17, 17},
    ['Z' - '#'] = {31, 1, 2, 4, 8, 16, 31},
    ['Y' - '#'] = {17, 17, 10, 4, 4, 4, 4},
};

void label(const char *text, int center_x, int y, int scale, uint16_t color)
{
    int x = center_x - ((int)strlen(text) * 6 - 1) * scale / 2;
    for (; *text; ++text, x += 6 * scale) {
        if (*text < '#' || *text > 'Z') {
            continue;
        }
        for (int row = 0; row < 7; ++row) {
            for (int col = 0; col < 5; ++col) {
                if (glyphs[*text - '#'][row] & (16 >> col)) {
                    for (int dy = 0; dy < scale; ++dy) {
                        for (int dx = 0; dx < scale; ++dx) {
                            pixel(x + col * scale + dx, y + row * scale + dy, color);
                        }
                    }
                }
            }
        }
    }
}

static void draw_background(void)
{
    const point_t center = { CENTER, CENTER };
    for (int y = 0; y < ORBIT_SIZE; ++y) {
        for (int x = 0; x < ORBIT_SIZE; ++x) {
            int dx = x - CENTER;
            int dy = y - CENTER;
            int brightness = 240 - (dx * dx + dy * dy) / 240;
            canvas[y * ORBIT_SIZE + x] = ink(0x101A36, brightness > 0 ? brightness : 0);
        }
    }
    for (int i = 0; i < 150; ++i) {
        int x = (i * 131 + 17) % ORBIT_SIZE;
        int y = (i * i * 67 + i * 11) % ORBIT_SIZE;
        pixel(x, y, ink(0x839BCE, 35 + i % 70));
    }
    ring(center, 91, ink(0x324469, 160));
    ring(center, 137, ink(0x324469, 175));
    ring(center, 185, ink(0x324469, 195));
    ring(center, 226, ink(0x4C6494, 170));
    for (int i = 0; i < 60; ++i) {
        float angle = i * (6.2831853f / 60);
        disk(polar(center, angle, 216), i % 5 == 0 ? 2 : 1, ink(0x6E88B7, 135));
    }
}

static void draw_frame(const uint16_t *background, const note_t snapshot[NOTES],
                       int last, int wheel, unsigned modulation, uint32_t now)
{
    const point_t center = { CENTER, CENTER };
    memcpy(canvas, background, FRAME_BYTES);
    float rotation = wheel * (0.45f / 8192);
    for (int pitch = 0; pitch < PITCHES; ++pitch) {
        float angle = pitch * (6.2831853f / PITCHES) - 1.5707963f;
        point_t marker = polar(center, angle, 185);
        disk(marker, 4, ink(palette[pitch], 125));
        point_t text = polar(center, angle, 204);
        label(names[pitch], text.x, text.y - 3, 1, ink(palette[pitch], 205));
    }

    for (int key = 0; key < NOTES; ++key) {
        const note_t *note = &snapshot[key];
        uint32_t age = now - note->started;
        uint32_t release_age = now - note->released;
        if (!note->velocity || (!note->held && release_age >= 560)) {
            continue;
        }
        int pitch = key % PITCHES;
        float angle = pitch * (6.2831853f / PITCHES) - 1.5707963f + rotation;
        point_t origin = polar(center, angle, 95 + (key / 12) * 9);
        unsigned peak = 128 + note->velocity;
        unsigned glow = note->held ? peak : peak * (560 - release_age) / 560;
        uint32_t hue = palette[pitch];
        disk(origin, 11 + note->velocity / 15, ink(hue, glow / 6));
        disk(origin, 5 + note->velocity / 23, ink(hue, glow));
        if (age < 620) {
            int spread = 10 + age * (75 + modulation / 2) / 620;
            unsigned intensity = glow * (620 - age) / 620;
            ring(origin, spread, ink(hue, intensity));
            ring(origin, spread + 1, ink(hue, intensity / 2));
            for (int i = 0; i < 5; ++i) {
                point_t spark = polar(origin, angle + i * 1.256637f + age * 0.0015f,
                                      spread * 0.84f + i * 2);
                disk(spark, 2, ink(hue, intensity));
            }
        }
    }

    if (last < 0) {
        label("MIDI ORBIT", CENTER, 222, 3, ink(0xF1F5FF, 255));
        label("PLAY A NOTE", CENTER, 252, 2, ink(0xA9BEDD, 225));
    } else {
        char text[16];
        snprintf(text, sizeof(text), "%s%d", names[last % PITCHES], last / 12 - 1);
        label(text, CENTER, 208, 6, ink(palette[last % PITCHES], 255));
        label("MIDI ORBIT", CENTER, 264, 2, ink(0xA9BEDD, 225));
    }
}

enum { MENU_ROWS = 5, MENU_FIRST_Y = 128, MENU_ROW_HEIGHT = 48, MENU_FOOTER_Y = 392 };
static const point_t center = { CENTER, CENTER };

static void draw_menu(unsigned page, orbit_scene_t scene)
{
    label("DISPLAY", CENTER, 75, 3, ink(0xF1F5FF, 255));
    for (unsigned row = 0; row < MENU_ROWS; ++row) {
        unsigned item = page * MENU_ROWS + row;
        if (item >= ORBIT_SCENE_COUNT) break;
        int y = MENU_FIRST_Y + row * MENU_ROW_HEIGHT;
        bool active = item == scene;
        uint16_t fill = ink(active ? 0x294772 : 0x172641, 255);
        for (int dy = -9; dy < 28; ++dy) {
            for (int x = 112; x < 368; ++x) pixel(x, y + dy, fill);
        }
        label(scenes[item], CENTER, y, 2, ink(active ? 0xA4EECC : 0xC6D9F7, 255));
    }
    if (page) label("PREV", 135, 388, 2, ink(0xA4EECC, 255));
    if ((page + 1) * MENU_ROWS < ORBIT_SCENE_COUNT) label("NEXT", 345, 388, 2, ink(0xA4EECC, 255));
    label("CLOSE", CENTER, 388, 2, ink(0xA4EECC, 255));
}

static void render(void *arg)
{
    (void)arg;
    uint16_t *frames[2];
    orbit_panel_init(frames);
    uint16_t *background = heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(background ? ESP_OK : ESP_ERR_NO_MEM);
    canvas = background;
    draw_background();

    static orbit_snapshot_t snapshot;
    bool first_frame = true, menu = false, pressed = false;
    unsigned page = 0, previous_mode = 0, previous_reset = 0;
    orbit_scene_t previous_scene = ORBIT_SCENE_COUNT;
#if CONFIG_ORBIT_KEYBOARD_BENCHMARK
    int64_t window_start = 0, worst_draw = 0;
    unsigned measured_frames = 0;
#endif
    for (unsigned next = 1; ;) {
        unsigned mode = atomic_load(&display_mode);
        orbit_scene_t scene = mode ? ORBIT_STATUS : orbit_selected();
        unsigned reset = atomic_load(&reset_generation);
        int x, y;
        bool down = orbit_panel_touch(&x, &y);
        bool tapped = down && !pressed;
        pressed = down;
        if (tapped && menu) {
            if (y >= 362 && y < 432) {
                if (x < 185 && page) --page;
                else if (x > 295 && (page + 1) * MENU_ROWS < ORBIT_SCENE_COUNT) ++page;
                else if (x >= 185 && x <= 295) menu = false;
            } else if (x >= 102 && x <= 378 && y >= MENU_FIRST_Y - 10 && y < MENU_FIRST_Y + MENU_ROWS * MENU_ROW_HEIGHT - 10) {
                unsigned item = page * MENU_ROWS + (y - MENU_FIRST_Y + 10) / MENU_ROW_HEIGHT;
                if (item < ORBIT_SCENE_COUNT) {
                    midi_engine_display(item);
                    menu = false;
                }
            }
        } else if (tapped && y >= MENU_FOOTER_Y && x >= 150 && x <= 330) {
            menu = true;
            page = scene / MENU_ROWS;
        } else if (tapped && y >= 315 && y < 382 && x >= 85 && x <= 395) {
            if (scene == ORBIT_LOOPER) midi_engine_looper(x < 230);
            if (scene == ORBIT_PAINT || scene == ORBIT_SESSION || scene == ORBIT_HEATMAP) orbit_reset_view();
        }
#if CONFIG_ORBIT_KEYBOARD_BENCHMARK
        bool measure = !menu && scene == ORBIT_KEYBOARD && !mode;
        int64_t draw_start = measure ? esp_timer_get_time() : 0;
        if (!measure) {
            window_start = 0;
            worst_draw = 0;
            measured_frames = 0;
        } else if (!window_start) {
            window_start = draw_start;
        }
#endif
        if (mode && mode == previous_mode && !menu && !tapped) {
            ulTaskNotifyTake(pdTRUE, orbit_panel_has_touch() ? pdMS_TO_TICKS(40) : portMAX_DELAY);
            continue;
        }

        canvas = frames[next];
        if (menu) {
            memcpy(canvas, background, FRAME_BYTES);
            draw_menu(page, scene);
        } else if (mode) {
            memcpy(canvas, background, FRAME_BYTES);
            label("MIDI ORBIT", CENTER, 206, 4, ink(0xF1F5FF, 255));
            label(mode == 2 ? "PLAYING" : "READY", CENTER, 251, 3, ink(0xA9BEDD, 255));
        } else {
            portENTER_CRITICAL(&midi_lock);
            memcpy(&snapshot, &state, sizeof(snapshot));
            portEXIT_CRITICAL(&midi_lock);

            uint32_t now = millis();
            if (scene == ORBIT_DIAL) {
                draw_frame(background, snapshot.notes, snapshot.latest, snapshot.bend, snapshot.mod, now);
            } else {
                memcpy(canvas, background, FRAME_BYTES);
                orbit_draw_visual(scene, &snapshot, now, scene != previous_scene, reset != previous_reset);
            }
            previous_reset = reset;
        }
        if (!menu) {
            if (orbit_panel_has_touch()) {
                ring(center, 211, ink(0x314968, 140));
                label("DISPLAY", CENTER, 426, 2, ink(0xA4EECC, 255));
            }
            previous_scene = scene;
        }
#if CONFIG_ORBIT_KEYBOARD_BENCHMARK
        if (measure) {
            int64_t draw_time = esp_timer_get_time() - draw_start;
            if (draw_time > worst_draw) worst_draw = draw_time;
        }
#endif
        orbit_panel_show(canvas);
#if CONFIG_ORBIT_KEYBOARD_BENCHMARK
        if (measure) {
            ++measured_frames;
            int64_t elapsed = esp_timer_get_time() - window_start;
            if (elapsed >= 10000000) {
                ESP_LOGI("keyboard", "frames=%u elapsed_us=%lld max_draw_us=%lld internal_free=%u psram_free=%u",
                         measured_frames, (long long)elapsed, (long long)worst_draw,
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
                measured_frames = 0;
                worst_draw = 0;
                window_start = 0;
            }
        }
#endif
        previous_mode = mode;
        next ^= 1;
        if (first_frame) {
            ESP_LOGI("orbit", "MIDI Orbit first frame displayed");
            first_frame = false;
        }
    }
}

void orbit_start(void)
{
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(render, "orbit", 6144, NULL, 4, &render_task, 1)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
