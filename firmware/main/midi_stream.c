#include "midi_stream.h"

#include <limits.h>
#include <string.h>

#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

enum { CAPACITY = 512, EVENT_BYTES = 7 };
enum { IDLE, BUFFERING, PLAYING, REFILLING, COMPLETE, STOPPED };
enum { BEGIN = 1, APPEND, ARM, END, STOP };

static SemaphoreHandle_t lock;
static song_event_t queue[CAPACITY];
static unsigned head, count, state;
static uint32_t accepted, duration, prebuffer, last_time, playhead;
static unsigned underruns, max_late;
static int64_t origin;
static bool eof, armed, release_pending;

static uint32_t read32(const uint8_t *bytes)
{
    return bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static void put16(uint8_t *bytes, unsigned value)
{
    bytes[0] = value;
    bytes[1] = value >> 8;
}

static void put32(uint8_t *bytes, uint32_t value)
{
    put16(bytes, value & UINT16_MAX);
    put16(bytes + 2, value >> 16);
}

static uint32_t ahead(void)
{
    uint32_t frontier = eof ? duration : last_time;
    return frontier > playhead ? frontier - playhead : 0;
}

static void set_playhead(int64_t now)
{
    if (state == PLAYING) {
        int64_t elapsed = now - origin;
        if (elapsed > playhead) playhead = elapsed < duration ? elapsed : duration;
    }
}

void midi_stream_init(void)
{
    lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(lock ? ESP_OK : ESP_ERR_NO_MEM);
}

static bool active(void)
{
    return state == BUFFERING || state == PLAYING || state == REFILLING;
}

static void stop(bool release)
{
    if (active()) {
        release_pending |= release && state == PLAYING;
        state = STOPPED;
        head = count = 0;
    }
}

void midi_stream_cancel(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    stop(false);
    release_pending = false;
    xSemaphoreGive(lock);
}

void midi_stream_disconnect(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    stop(true);
    xSemaphoreGive(lock);
}

static bool append(const uint8_t *packet, unsigned length)
{
    if (length < 5 + EVENT_BYTES || (length - 5) % EVENT_BYTES ||
        !active() || eof || read32(packet + 1) != accepted) return false;
    unsigned events = (length - 5) / EVENT_BYTES;
    if (events > CAPACITY - count) return false;

    uint32_t previous = last_time;
    for (unsigned i = 0; i < events; ++i) {
        const uint8_t *bytes = packet + 5 + i * EVENT_BYTES;
        uint32_t at = read32(bytes);
        if (at < previous || at > duration || bytes[4] < 0x80 || bytes[4] >= 0xf0 ||
            bytes[5] >= 128 || bytes[6] >= 128) return false;
        song_event_t *event = &queue[(head + count + i) % CAPACITY];
        event->at_us = at;
        memcpy(event->message, bytes + 4, 3);
        previous = at;
    }
    last_time = previous;
    accepted += events;
    count += events;
    return true;
}

bool midi_stream_write(const uint8_t *data, unsigned length)
{
    if (!length || length > STREAM_WRITE_BYTES) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool success = false;
    switch (data[0]) {
    case BEGIN:
        if (length == 7 && !active()) {
            unsigned target_ms = data[5] | data[6] << 8;
            uint32_t total = read32(data + 1);
            if (total && target_ms >= 250 && target_ms <= 5000) {
                duration = total;
                prebuffer = target_ms * 1000;
                state = BUFFERING;
                head = count = accepted = last_time = playhead = underruns = max_late = 0;
                armed = eof = false;
                success = true;
            }
        }
        break;
    case APPEND:
        success = append(data, length);
        break;
    case ARM:
        if (length == 1 && state == BUFFERING) {
            armed = true;
            success = true;
        }
        break;
    case END:
        if (length == 5 && active() && accepted && read32(data + 1) == accepted) {
            eof = true;
            success = true;
        }
        break;
    case STOP:
        if (length == 1) {
            stop(true);
            success = true;
        }
        break;
    }
    xSemaphoreGive(lock);
    return success;
}

void midi_stream_status(uint8_t data[STREAM_STATUS_BYTES])
{
    xSemaphoreTake(lock, portMAX_DELAY);
    data[0] = state;
    data[1] = eof;
    put16(data + 2, CAPACITY - count);
    put32(data + 4, accepted);
    put32(data + 8, ahead() / 1000);
    put32(data + 12, playhead / 1000);
    put16(data + 16, underruns > UINT16_MAX ? UINT16_MAX : underruns);
    put16(data + 18, max_late > UINT16_MAX ? UINT16_MAX : max_late);
    xSemaphoreGive(lock);
}

stream_step_t midi_stream_step(int64_t now, song_event_t *event, int64_t *deadline)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    stream_step_t step = STREAM_WAIT;
    if (release_pending) {
        release_pending = false;
        step = STREAM_RELEASE;
    } else if ((state == BUFFERING || state == REFILLING) && armed && (count || eof) &&
               (ahead() >= prebuffer || count == CAPACITY || eof)) {
        origin = now - playhead;
        state = PLAYING;
        step = STREAM_STARTED;
    } else if (state == PLAYING) {
        set_playhead(now);
        if (count) {
            const song_event_t *next = &queue[head];
            int64_t due = origin + next->at_us;
            if (now >= due) {
                *event = *next;
                head = (head + 1) % CAPACITY;
                --count;
                unsigned late = now - due;
                if (late > max_late) max_late = late;
                step = STREAM_EVENT;
            } else if (due < *deadline) {
                *deadline = due;
            }
        } else if (eof && playhead < duration) {
            if (origin + duration < *deadline) *deadline = origin + duration;
        } else {
            if (eof) {
                state = COMPLETE;
            } else {
                ++underruns;
                playhead = last_time;
                state = REFILLING;
            }
            step = STREAM_RELEASE;
        }
    }
    xSemaphoreGive(lock);
    return step;
}
