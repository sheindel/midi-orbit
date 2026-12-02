#pragma once

#include "midi_songs.h"

enum { STREAM_STATUS_BYTES = 20, STREAM_WRITE_BYTES = 117 };

typedef enum {
    STREAM_WAIT, STREAM_EVENT, STREAM_STARTED, STREAM_RELEASE
} stream_step_t;

void midi_stream_init(void);
bool midi_stream_write(const uint8_t *data, unsigned length);
void midi_stream_status(uint8_t data[STREAM_STATUS_BYTES]);
void midi_stream_disconnect(void);
void midi_stream_cancel(void);
stream_step_t midi_stream_step(int64_t now, song_event_t *event, int64_t *deadline);
