#include "orbit.h"
#include "orbit_panel.h"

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

enum { CENTER = ORBIT_SIZE / 2, PITCHES = 12, NOTES = 128 };
#define FRAME_BYTES (ORBIT_SIZE * ORBIT_SIZE * sizeof(uint16_t))

typedef struct {
    uint32_t started;
    uint32_t released;
    uint16_t held;
    uint8_t velocity;
} note_t;

typedef struct { int x, y; } point_t;

static portMUX_TYPE midi_lock = portMUX_INITIALIZER_UNLOCKED;
static note_t notes[NOTES];
static int latest = -1;
static int bend;
static uint8_t mod;
static uint16_t *canvas;
static atomic_uint display_mode;
static TaskHandle_t render_task;

static const uint32_t palette[PITCHES] = {
    0xFF5375, 0xFF7851, 0xFFA745, 0xFFD76A, 0xC1F470, 0x75F8A7,
    0x44F3DB, 0x58D8FF, 0x6A9AFF, 0xA486FF, 0xD477FF, 0xFF75BC,
};
static const char *const names[PITCHES] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B",
};

static uint32_t millis(void)
{
    return esp_timer_get_time() / 1000;
}

void orbit_midi_packet(const uint8_t packet[4])
{
    uint8_t kind = packet[0] & 0x0F;
    uint8_t status = packet[1] >> 4;
    if (status != kind || packet[2] >= 128 || packet[3] >= 128) {
        return;
    }
    uint32_t now = millis();
    uint16_t channel = 1u << (packet[1] & 0x0F);
    portENTER_CRITICAL(&midi_lock);
    note_t *note = &notes[packet[2]];
    if (kind == 9 && packet[3]) {
        note->held |= channel;
        note->velocity = packet[3];
        note->started = now;
        latest = packet[2];
    } else if ((kind == 8 || kind == 9) && (note->held & channel)) {
        note->held &= ~channel;
        note->released = now;
    } else if (kind == 14) {
        bend = (packet[3] << 7 | packet[2]) - 8192;
    } else if (kind == 11 && packet[2] == 1) {
        mod = packet[3];
    } else if (kind == 11 && (packet[2] == 120 || packet[2] == 123)) {
        for (int i = 0; i < NOTES; ++i) {
            if (notes[i].held & channel) {
                notes[i].held &= ~channel;
                notes[i].released = now;
            }
        }
    }
    portEXIT_CRITICAL(&midi_lock);
}

void orbit_reset_controls(void)
{
    portENTER_CRITICAL(&midi_lock);
    latest = -1;
    bend = 0;
    mod = 0;
    portEXIT_CRITICAL(&midi_lock);
}

void orbit_set_mode(bool quiet, bool playing)
{
    unsigned mode = quiet ? (playing ? 2 : 1) : 0;
    if (atomic_exchange(&display_mode, mode) != mode) {
        xTaskNotifyGive(render_task);
    }
}

static uint16_t ink(uint32_t color, unsigned intensity)
{
    unsigned r = ((color >> 16) & 255) * intensity / 255;
    unsigned g = ((color >> 8) & 255) * intensity / 255;
    unsigned b = (color & 255) * intensity / 255;
    return ((r & 248) << 8) | ((g & 252) << 3) | (b >> 3);
}

static void pixel(int x, int y, uint16_t color)
{
    if ((unsigned)x < ORBIT_SIZE && (unsigned)y < ORBIT_SIZE) {
        canvas[y * ORBIT_SIZE + x] = color;
    }
}

static void disk(point_t center, int radius, uint16_t color)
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

static void ring(point_t center, int radius, uint16_t color)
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

static point_t polar(point_t origin, float angle, float radius)
{
    return (point_t){ origin.x + (int)(cosf(angle) * radius),
                      origin.y + (int)(sinf(angle) * radius) };
}

static const uint8_t glyphs['Y' - '#' + 1][7] = {
    ['#' - '#'] = {10, 31, 10, 10, 31, 10, 0},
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
    ['Y' - '#'] = {17, 17, 10, 4, 4, 4, 4},
};

static void label(const char *text, int center_x, int y, int scale, uint16_t color)
{
    int x = center_x - ((int)strlen(text) * 6 - 1) * scale / 2;
    for (; *text; ++text, x += 6 * scale) {
        if (*text < '#' || *text > 'Y') {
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

static void render(void *arg)
{
    (void)arg;
    uint16_t *frames[2];
    orbit_panel_init(frames);
    uint16_t *background = heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(background ? ESP_OK : ESP_ERR_NO_MEM);
    canvas = background;
    draw_background();

    bool first_frame = true;
    unsigned previous_mode = 0;
    for (unsigned next = 1; ;) {
        unsigned mode = atomic_load(&display_mode);
        if (mode && mode == previous_mode) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        note_t snapshot[NOTES];
        portENTER_CRITICAL(&midi_lock);
        memcpy(snapshot, notes, sizeof(snapshot));
        int last = latest;
        int wheel = bend;
        uint8_t modulation = mod;
        portEXIT_CRITICAL(&midi_lock);

        canvas = frames[next];
        if (mode) {
            memcpy(canvas, background, FRAME_BYTES);
            label("MIDI ORBIT", CENTER, 206, 4, ink(0xF1F5FF, 255));
            label(mode == 2 ? "PLAYING" : "READY", CENTER, 251, 3, ink(0xA9BEDD, 255));
        } else {
            draw_frame(background, snapshot, last, wheel, modulation, millis());
        }
        orbit_panel_show(canvas);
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
