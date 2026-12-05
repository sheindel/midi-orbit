#pragma once

#include <stdbool.h>
#include <stdint.h>

void midi_engine_start(void);
void midi_engine_wake(void);
bool midi_engine_display(unsigned scene);
bool midi_engine_looper(bool record);
void midi_engine_input(const uint8_t packet[4], bool launchkey);
void midi_engine_disconnect(void);
bool midi_usb_enqueue(const uint8_t message[3]);
bool midi_usb_available(void);
bool midi_usb_test_led(uint8_t button);
bool midi_usb_light_mode(uint8_t mode);
bool midi_usb_rgb(uint8_t number, uint8_t effect, uint8_t color, uint8_t base);
void midi_usb_panic(void);
typedef struct {
    unsigned peak;
    unsigned errors;
    unsigned sent;
    unsigned note_offs;
} midi_usb_stats_t;

midi_usb_stats_t midi_usb_metrics(bool reset);
