#pragma once

#include <stdint.h>

enum { ORBIT_SIZE = 480 };
void orbit_panel_init(uint16_t *frames[2]);
void orbit_panel_show(const uint16_t *frame);
