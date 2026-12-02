#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t bend_low, bend_high, modulation;
    uint8_t live_level, song_level, master_level;
    uint8_t live_filter, song_filter;
    uint8_t extra[12];
} midi_ble_controls_t;

void midi_ble_start(void);
void midi_ble_publish(unsigned track, const uint8_t notes[128]);
void midi_ble_controls(const midi_ble_controls_t *controls);

void midi_ble_trace(bool output, const uint8_t packet[4]);
void midi_ble_flush_trace(void);
