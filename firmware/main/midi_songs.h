#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t at_us;
    uint8_t message[3];
} song_event_t;

enum { SONG_PLAY = 4, SONG_STOP = 5, SONG_RECORD = 6, SONG_FINISH = 7 };
typedef enum { TAKE_EMPTY, TAKE_READY, TAKE_RECORDING, TAKE_LOOPING } take_status_t;
take_status_t midi_songs_take_status(void);
const song_event_t *midi_songs_loop(size_t *count, uint32_t *duration);
void midi_songs_init(void);
bool midi_songs_write(const uint8_t *packet, unsigned length);
unsigned midi_songs_read(uint8_t buffer[20]);
unsigned midi_songs_command(void);
const song_event_t *midi_songs_play(size_t *count, uint32_t *duration);
void midi_songs_release(void);
void midi_songs_record(const uint8_t message[3], int64_t now);
void midi_songs_toggle_recording(void);
void midi_songs_timing(unsigned lateness);
