#pragma once

#include <stdint.h>
#include <stdbool.h>

enum { ORBIT_SIZE = 480 };
void orbit_panel_init(uint16_t *frames[2]);
void orbit_panel_show(const uint16_t *frame);
bool orbit_panel_has_touch(void);
bool orbit_panel_touch(int *x, int *y);
