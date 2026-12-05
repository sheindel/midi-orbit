#include "midi_songs.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

enum { CAPACITY = 2048, EVENT_BYTES = 7, CHUNK_EVENTS = 2 };
typedef struct {
    song_event_t events[CAPACITY];
    unsigned count;
    uint32_t duration;
} song_t;

static song_t uploads[2];
static song_t take;
static SemaphoreHandle_t lock;
static int published = -1, staging = -1, active = -1;
static unsigned expected;
static bool recording, truncated, looping_take;
static int64_t record_start;
static int read_offset = -1;
static uint16_t take_generation;
static atomic_uint pending;
static atomic_uint worst_late;

static uint32_t read32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = value >> (8 * i);
}

static void begin_recording(void)
{
    read_offset = -1;
    ++take_generation;
    take.count = 0;
    take.duration = 0;
    record_start = esp_timer_get_time();
    recording = true;
    truncated = false;
}

static void finish_recording(void)
{
    if (recording) {
        int64_t elapsed = esp_timer_get_time() - record_start;
        take.duration = elapsed > UINT32_MAX ? UINT32_MAX : elapsed;
        recording = false;
    }
}

void midi_songs_toggle_recording(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (recording) finish_recording();
    else if (!looping_take) begin_recording();
    xSemaphoreGive(lock);
}

void midi_songs_init(void)
{
    lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(lock ? ESP_OK : ESP_ERR_NO_MEM);
}

static bool upload_events(const uint8_t *packet, unsigned length)
{
    if (staging < 0 || (length != 8 && length != 15)) return false;
    song_t *song = &uploads[staging];
    unsigned count = (length - 1) / EVENT_BYTES;
    if (song->count + count > expected) return false;
    uint32_t last = song->count ? song->events[song->count - 1].at_us : 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t *event = packet + 1 + i * EVENT_BYTES;
        uint32_t at = read32(event);
        if (at < last || at > song->duration || event[4] < 0x80 || event[4] >= 0xf0 ||
            event[5] >= 128 || event[6] >= 128) return false;
        song_event_t *dest = &song->events[song->count + i];
        dest->at_us = at;
        memcpy(dest->message, event + 4, 3);
        last = at;
    }
    song->count += count;
    return true;
}

bool midi_songs_write(const uint8_t *packet, unsigned length)
{
    if (!length) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool accepted = false;
    if (packet[0] != 8) read_offset = -1;
    switch (packet[0]) {
    case 1:
        if (length == 7) {
            unsigned count = packet[1] | packet[2] << 8;
            uint32_t duration = read32(packet + 3);
            int buffer = published == 0 ? 1 : 0;
            if (count && count <= CAPACITY && duration && buffer != active) {
                expected = count;
                staging = buffer;
                uploads[buffer].count = 0;
                uploads[buffer].duration = duration;
                accepted = true;
            }
        }
        break;
    case 2:
        accepted = upload_events(packet, length);
        break;
    case 3:
        if (length == 1 && staging >= 0 && uploads[staging].count == expected) {
            published = staging;
            staging = -1;
            accepted = true;
        }
        break;
    case SONG_PLAY:
    case SONG_STOP:
        if (length == 1) {
            atomic_store(&pending, packet[0]);
            accepted = true;
        }
        break;
    case SONG_RECORD:
        if (length == 1 && !recording && !looping_take) {
            begin_recording();
            accepted = true;
        }
        break;
    case SONG_FINISH:
        if (length == 1) {
            finish_recording();
            accepted = true;
        }
        break;
    case 8:
        if (length == 5 && !recording) {
            unsigned offset = packet[1] | packet[2] << 8;
            unsigned generation = packet[3] | packet[4] << 8;
            if (generation == take_generation && offset < take.count) {
                read_offset = offset;
                accepted = true;
            }
        }
        break;
    }
    xSemaphoreGive(lock);
    return accepted;
}

unsigned midi_songs_read(uint8_t buffer[20])
{
    xSemaphoreTake(lock, portMAX_DELAY);
    unsigned length;
    if (read_offset >= 0) {
        unsigned offset = read_offset;
        unsigned count = take.count - offset >= CHUNK_EVENTS ? CHUNK_EVENTS : 1;
        buffer[0] = 1;
        for (unsigned i = 0; i < count; ++i) {
            uint8_t *dest = buffer + 1 + i * EVENT_BYTES;
            put32(dest, take.events[offset + i].at_us);
            memcpy(dest + 4, take.events[offset + i].message, 3);
        }
        length = 1 + count * EVENT_BYTES;
        read_offset = -1;
    } else {
        buffer[0] = 0;
        buffer[1] = (recording ? 1 : 0) | (truncated ? 2 : 0) | 4 | 8 | 16 | 32 | 64; // LEDs, lighting patterns, and display controls.
        buffer[2] = take.count;
        buffer[3] = take.count >> 8;
        put32(buffer + 4, take.duration);
        unsigned uploaded = published < 0 ? 0 : uploads[published].count;
        buffer[8] = uploaded;
        buffer[9] = uploaded >> 8;
        put32(buffer + 10, atomic_load(&worst_late));
        buffer[14] = take_generation;
        buffer[15] = take_generation >> 8;
        length = 16;
    }
    xSemaphoreGive(lock);
    return length;
}

unsigned midi_songs_command(void)
{
    return atomic_exchange(&pending, 0);
}

const song_event_t *midi_songs_play(size_t *count, uint32_t *duration)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    active = published;
    const song_event_t *events = NULL;
    if (active >= 0) {
        events = uploads[active].events;
        *count = uploads[active].count;
        *duration = uploads[active].duration;
    }
    xSemaphoreGive(lock);
    atomic_store(&worst_late, 0);
    return events;
}

take_status_t midi_songs_take_status(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    take_status_t status = recording ? TAKE_RECORDING : looping_take ? TAKE_LOOPING :
                           take.count ? TAKE_READY : TAKE_EMPTY;
    xSemaphoreGive(lock);
    return status;
}

const song_event_t *midi_songs_loop(size_t *count, uint32_t *duration)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    const song_event_t *events = NULL;
    if (!recording && take.count && take.duration) {
        looping_take = true;
        *count = take.count;
        *duration = take.duration;
        events = take.events;
    }
    xSemaphoreGive(lock);
    if (events) atomic_store(&worst_late, 0);
    return events;
}

void midi_songs_release(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    active = -1;
    looping_take = false;
    xSemaphoreGive(lock);
}

void midi_songs_record(const uint8_t message[3], int64_t now)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (recording && now >= record_start) {
        int64_t elapsed = now - record_start;
        if (take.count == CAPACITY || elapsed > UINT32_MAX) {
            truncated = true;
            finish_recording();
        } else {
            song_event_t *event = &take.events[take.count++];
            event->at_us = elapsed;
            memcpy(event->message, message, 3);
        }
    }
    xSemaphoreGive(lock);
}

void midi_songs_timing(unsigned lateness)
{
    if (lateness > atomic_load(&worst_late)) atomic_store(&worst_late, lateness);
}
