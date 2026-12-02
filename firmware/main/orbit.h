#pragma once

#include <stdint.h>
#include <stdbool.h>

void orbit_start(void);
void orbit_midi_packet(const uint8_t packet[4]);
void orbit_reset_controls(void);
void orbit_set_mode(bool quiet, bool playing);
