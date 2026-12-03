idf_component_register(SRCS "midi_dump.c" "light_pattern.c" "midi_engine.c" "midi_songs.c" "midi_stream.c" "midi_ble.c" "orbit.c" "orbit_panel.c"
                       INCLUDE_DIRS "." REQUIRES usb esp_lcd driver esp_timer bt nvs_flash)
