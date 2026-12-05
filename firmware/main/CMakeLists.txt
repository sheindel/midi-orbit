idf_component_register(SRCS "midi_dump.c" "light_pattern.c" "midi_engine.c" "midi_songs.c" "midi_stream.c" "midi_ble.c" "orbit.c" "orbit_visuals.c" "orbit_panel.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES esp_lcd esp_driver_gpio esp_driver_i2c
                                     esp_driver_spi esp_driver_uart esp_timer bt nvs_flash)
