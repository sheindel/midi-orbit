#include "midi_engine.h"

#include <stdatomic.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "midi_ble.h"
#include "midi_songs.h"
#include "midi_stream.h"
#include "orbit.h"

enum { LIVE, PLAYBACK, SOURCES, CHANNELS = 16, NOTES = 128, RX_CAPACITY = 128 };
enum { FIRST_PIXEL_NOTE = 36, PIXEL_COUNT = 49, STRESS_PHASE_US = 10000000 };

#include "demo_song.h"

typedef struct {
    int64_t at_us;
    unsigned generation;
    uint8_t packet[4];
    bool transport;
} live_event_t;

typedef struct {
    uint8_t down[NOTES];
    uint8_t sounding[NOTES];
    bool sustain;
} channel_t;

typedef struct {
    unsigned live_events;
    unsigned song_events;
    unsigned song_note_offs;
    unsigned rx_peak;
    unsigned tx_drops;
    unsigned led_frames;
    unsigned max_live_us;
    unsigned max_song_us;
} stats_t;

static const char *TAG = "midi_engine";
static QueueHandle_t incoming, looper_commands;
static TaskHandle_t engine_task;
static esp_timer_handle_t wake_timer;
static atomic_uint generation;
static atomic_uint dropped;
static atomic_uint requested_scene;
static channel_t channels[SOURCES][CHANNELS];
static uint8_t sounding[NOTES];
static uint8_t track_notes[SOURCES][NOTES];
static midi_ble_controls_t controls = {
    .bend_high = 64, .live_level = 255, .song_level = 255, .master_level = 255,
    .live_filter = 255, .song_filter = 255,
    .extra = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255},
};
static uint8_t simulated_pixels[PIXEL_COUNT];
static stats_t stats;
static bool report_pending;
static bool static_screen, animate_playback, looping_take;
static unsigned stress_phase;
static bool repeat_song;
static bool stream_playing;
static int64_t stress_deadline;
static int64_t song_start;
static size_t song_index, song_count;
static uint32_t song_duration;
static const song_event_t *song_events;
static uint16_t song_channels;

static void wake(void *arg)
{
    (void)arg;
    xTaskNotifyGive(engine_task);
}

void midi_engine_input(const uint8_t packet[4], bool launchkey)
{
    unsigned cable = packet[0] >> 4;
    if (!cable && packet[0] == 0x0f && packet[1] == 0xf8) {
        orbit_clock(esp_timer_get_time());
        return;
    }
    // Transport may arrive on the performance or InControl cable.
    bool transport = launchkey && cable <= 1 && packet[1] >> 4 == 11 &&
                     packet[2] >= 114 && packet[2] <= 117;
    if ((packet[0] & 15) != (packet[1] >> 4) ||
        packet[1] < 0x80 || packet[1] >= 0xf0 || packet[2] >= 128 || packet[3] >= 128) {
        return;
    }
    if (!cable || (launchkey && cable == 1)) {
        orbit_surface_input(packet[1], packet[2], packet[3]);
    }
    if (cable && !transport) return;
    live_event_t event = {
        .at_us = esp_timer_get_time(), .generation = atomic_load(&generation), .transport = transport
    };
    memcpy(event.packet, packet, 4);
    if (xQueueSend(incoming, &event, 0) != pdTRUE) {
        atomic_fetch_add(&dropped, 1);
        atomic_fetch_add(&generation, 1);
    }
    wake(NULL);
}

void midi_engine_disconnect(void)
{
    orbit_surface_clear();
    atomic_fetch_add(&generation, 1);
    wake(NULL);
}

static void refresh_note(unsigned note, unsigned strike, bool live, int64_t at_us)
{
    uint8_t velocity = 0;
    for (unsigned source = 0; source < SOURCES; ++source) {
        uint8_t peak = 0;
        for (unsigned channel = 0; channel < CHANNELS; ++channel) {
            uint8_t value = channels[source][channel].sounding[note];
            if (value > peak) {
                peak = value;
            }
        }
        track_notes[source][note] = peak;
        if (peak > velocity) {
            velocity = peak;
        }
    }
    if (strike || sounding[note] != velocity) {
        orbit_note(note, velocity, strike, live, at_us);
    }
    sounding[note] = velocity;
}

static void refresh_all(void)
{
    int64_t now = esp_timer_get_time();
    for (unsigned note = 0; note < NOTES; ++note) {
        refresh_note(note, 0, false, now);
    }
}

static void live_control(unsigned kind, unsigned number, unsigned value)
{
    if (kind == 14) {
        controls.bend_low = number;
        controls.bend_high = value;
    } else if (kind == 11) {
        if (number >= 43 && number <= 48) {
            controls.extra[number - 43] = value;
        } else if (number >= 23 && number <= 28) {
            controls.extra[6 + number - 23] = value;
        }
        switch (number) {
        case 1: controls.modulation = value; break;
        case 7: controls.master_level = value; break;
        case 21: controls.live_filter = value; break;
        case 22: controls.song_filter = value; break;
        case 41: controls.live_level = value; break;
        case 42: controls.song_level = value; break;
        case 121:
            controls.bend_low = 0;
            controls.bend_high = 64;
            controls.modulation = 0;
            break;
        }
    }
}

static void route(unsigned source, const uint8_t message[3], int64_t at_us)
{
    unsigned kind = message[0] >> 4;
    unsigned number = message[1];
    unsigned value = message[2];
    channel_t *channel = &channels[source][message[0] & 15];

    if (source == LIVE) {
        live_control(kind, number, value);
        if (kind == 14 || (kind == 11 && (number == 1 || number == 121))) {
            orbit_controls((controls.bend_high << 7 | controls.bend_low) - 8192, controls.modulation);
        }
    }
    if (kind == 9 && value) {
        channel->down[number] = value;
        channel->sounding[number] = value;
        refresh_note(number, value, source == LIVE, at_us);
    } else if (kind == 8 || kind == 9) {
        channel->down[number] = 0;
        if (!channel->sustain) {
            channel->sounding[number] = 0;
            refresh_note(number, 0, source == LIVE, at_us);
        }
    } else if (kind == 11 && number == 120) {
        memset(channel->down, 0, sizeof(channel->down));
        memset(channel->sounding, 0, sizeof(channel->sounding));
        refresh_all();
    } else if (kind == 11 && (number == 64 || number == 121 || number == 123)) {
        if (number == 123) {
            memset(channel->down, 0, sizeof(channel->down));
        } else {
            channel->sustain = number == 64 && value >= 64;
        }
        if (!channel->sustain) {
            memcpy(channel->sounding, channel->down, sizeof(channel->down));
            refresh_all();
        }
    }
}

static void release_playback_notes(void)
{
    memset(channels[PLAYBACK], 0, sizeof(channels[PLAYBACK]));
    refresh_all();
    if (song_channels && midi_usb_available()) {
        for (unsigned channel = 0; channel < CHANNELS; ++channel) {
            if (!(song_channels & (1u << channel))) {
                continue;
            }
            const uint8_t pedal[] = { 0xb0 | channel, 64, 0 };
            const uint8_t notes[] = { 0xb0 | channel, 123, 0 };
            if (!midi_usb_enqueue(pedal) || !midi_usb_enqueue(notes)) {
                ++stats.tx_drops;
                midi_usb_panic();
                break;
            }
        }
    }
    song_channels = 0;
}

static void stop_song(void)
{
    song_start = 0;
    stream_playing = looping_take = false;
    song_index = 0;
    midi_songs_release();
    release_playback_notes();
    orbit_set_mode(static_screen, false);
}

static void play_song(int64_t start)
{
    song_count = sizeof(demo_song) / sizeof(demo_song[0]);
    song_duration = DEMO_DURATION_US;
    song_events = midi_songs_play(&song_count, &song_duration);
    if (!song_events) song_events = demo_song;
    song_start = start;
    song_index = 0;
    orbit_set_mode(static_screen, true);
}

static void start_demo(int64_t now)
{
    stress_phase = 0;
    midi_stream_cancel();
    stop_song();
    static_screen = !animate_playback;
    play_song(now);
}

static void update_looper(unsigned command, int64_t now)
{
    take_status_t status = midi_songs_take_status();
    if (command == SONG_RECORD || status == TAKE_EMPTY) {
        if (status != TAKE_RECORDING) {
            if (status == TAKE_LOOPING) stop_song();
            midi_songs_write((const uint8_t[]){SONG_RECORD}, 1);
        }
    } else if (status == TAKE_LOOPING) {
        stop_song();
    } else {
        if (status == TAKE_RECORDING) midi_songs_write((const uint8_t[]){SONG_FINISH}, 1);
        if (midi_songs_take_status() != TAKE_READY) return;
        stress_phase = 0;
        midi_stream_cancel();
        stop_song();
        song_events = midi_songs_loop(&song_count, &song_duration);
        if (!song_events) return;
        looping_take = true;
        song_start = now;
        orbit_set_mode(static_screen, true);
    }
}

static void select_scene(orbit_scene_t scene)
{
    static_screen = scene == ORBIT_STATUS;
    animate_playback = !static_screen;
    orbit_select(scene);
    orbit_set_mode(static_screen, song_start != 0 || stream_playing);
    ESP_LOGI(TAG, "Display: %s", orbit_scene_name(scene));
}

static void transport_button(unsigned control, int64_t now)
{
    switch (control) {
    case 114:
        stress_phase = 0;
        midi_stream_cancel();
        stop_song();
        break;
    case 115:
        start_demo(now);
        break;
    case 116:
        repeat_song = !repeat_song;
        ESP_LOGI(TAG, "Song repeat %s", repeat_song ? "on" : "off");
        break;
    case 117:
        midi_songs_toggle_recording();
        break;
    }
}

static bool dispatch_song_event(const song_event_t *event, unsigned late)
{
    if (late > stats.max_song_us) stats.max_song_us = late;
    midi_songs_timing(late);
    ++stats.song_events;
    unsigned kind = event->message[0] >> 4;
    stats.song_note_offs += kind == 8 || (kind == 9 && !event->message[2]);
    route(PLAYBACK, event->message, esp_timer_get_time());
    if (midi_usb_available()) {
        if (!midi_usb_enqueue(event->message)) {
            ++stats.tx_drops;
            midi_usb_panic();
            return false;
        }
        song_channels |= 1u << (event->message[0] & 15);
    }
    return true;
}

static int64_t update_stream(int64_t now)
{
    int64_t deadline = INT64_MAX;
    song_event_t event;
    for (;;) {
        switch (midi_stream_step(now, &event, &deadline)) {
        case STREAM_WAIT:
            return deadline;
        case STREAM_STARTED:
            stress_phase = 0;
            stop_song();
            static_screen = !animate_playback;
            stream_playing = true;
            orbit_set_mode(static_screen, true);
            break;
        case STREAM_RELEASE:
            stop_song();
            break;
        case STREAM_EVENT:
            if (!dispatch_song_event(&event, 0)) {
                midi_stream_cancel();
                stop_song();
                return deadline;
            }
            break;
        }
        now = esp_timer_get_time();
    }
}

static void update_song(int64_t now)
{
    if (!song_start) {
        return;
    }
    while (song_index < song_count) {
        const song_event_t *event = &song_events[song_index];
        int64_t due = song_start + event->at_us;
        if (now < due) {
            break;
        }
        if (!dispatch_song_event(event, now - due)) {
            stop_song();
            return;
        }
        ++song_index;
    }
    if (now >= song_start + song_duration) {
        int64_t next = song_start + song_duration;
        if (looping_take) {
            release_playback_notes();
            song_start = next;
            song_index = 0;
        } else {
            stop_song();
            if (stress_phase || repeat_song) play_song(next);
        }
    }
}

static void report(void)
{
    midi_usb_stats_t usb = midi_usb_metrics(false);
    ESP_LOGI(TAG, "%s: live=%u song=%u simulated_frames=%u rx_peak=%u rx_dropped=%u "
             "tx_peak=%u tx_sent=%u tx_note_offs=%u/%u tx_dropped=%u tx_errors=%u "
             "max_live_us=%u max_song_late_us=%u",
             static_screen ? "STATIC" : "ORBIT", stats.live_events, stats.song_events,
             stats.led_frames, stats.rx_peak, atomic_load(&dropped),
             usb.peak, usb.sent, usb.note_offs, stats.song_note_offs, stats.tx_drops,
             usb.errors, stats.max_live_us, stats.max_song_us);
}

static void reset_metrics(void)
{
    memset(&stats, 0, sizeof(stats));
    atomic_exchange(&dropped, 0);
    midi_usb_metrics(true);
}

static void update_stress(int64_t now)
{
    if (!stress_phase || now < stress_deadline) {
        return;
    }
    report_pending = true;
    stop_song();
    if (stress_phase == 1) {
        report();
        report_pending = false;
        reset_metrics();
        static_screen = true;
        stress_phase = 2;
        stress_deadline = now + STRESS_PHASE_US;
        play_song(now);
    } else {
        stress_phase = 0;
    }
}

static void console(int64_t now)
{
    uint8_t key;
    while (uart_read_bytes(UART_NUM_0, &key, 1, 0) == 1) {
        switch (key) {
        case 'p':
            start_demo(now);
            break;
        case 's':
            transport_button(114, now);
            break;
        case 'v':
            select_scene(static_screen ? orbit_selected() : ORBIT_STATUS);
            break;
        case ']':
            select_scene(orbit_selected() == ORBIT_LOOPER ? ORBIT_KEYBOARD :
                         (orbit_selected() + 1) % ORBIT_SCENE_COUNT);
            break;
        case '[':
            select_scene(orbit_selected() == ORBIT_KEYBOARD ? ORBIT_LOOPER :
                         (orbit_selected() + ORBIT_SCENE_COUNT - 1) % ORBIT_SCENE_COUNT);
            break;
        case 'c':
            orbit_reset_view();
            break;
        case 'l':
            update_looper(SONG_PLAY, now);
            break;
        case 'r':
            update_looper(SONG_RECORD, now);
            break;
        case 'b':
            midi_stream_cancel();
            stop_song();
            reset_metrics();
            static_screen = false;
            orbit_select(ORBIT_DIAL);
            stress_phase = 1;
            stress_deadline = now + STRESS_PHASE_US;
            play_song(now);
            ESP_LOGI(TAG, "Benchmark started: 10 s Orbit, then 10 s static");
            break;
        case 'm':
            report_pending = true;
            ESP_LOG_BUFFER_HEX_LEVEL("sim_pixels", simulated_pixels, sizeof(simulated_pixels), ESP_LOG_INFO);
            break;
        }
    }
}

static void engine(void *arg)
{
    (void)arg;
    unsigned observed_generation = 0;
    int64_t next_console = 0;
    while (true) {
        int64_t now = esp_timer_get_time();
        unsigned current = atomic_load(&generation);
        if (current != observed_generation) {
            memset(channels[LIVE], 0, sizeof(channels[LIVE]));
            observed_generation = current;
            controls.bend_low = 0;
            controls.bend_high = 64;
            controls.modulation = 0;
            orbit_controls(0, 0);
            orbit_clear_clock();
            refresh_all();
        }
        unsigned waiting = uxQueueMessagesWaiting(incoming);
        if (waiting > stats.rx_peak) {
            stats.rx_peak = waiting;
        }
        live_event_t event;
        for (unsigned i = 0; i < RX_CAPACITY && xQueueReceive(incoming, &event, 0) == pdTRUE; ++i) {
            if (event.generation != observed_generation || event.generation != atomic_load(&generation)) {
                continue;
            }
            unsigned latency = esp_timer_get_time() - event.at_us;
            if (latency > stats.max_live_us) {
                stats.max_live_us = latency;
            }
            ++stats.live_events;
            if (event.transport) {
                if (event.packet[3] == 127) {
                    transport_button(event.packet[2], esp_timer_get_time());
                }
            } else {
                midi_songs_record(&event.packet[1], event.at_us);
                route(LIVE, &event.packet[1], event.at_us);
            }
        }
        now = esp_timer_get_time();
        if (now >= next_console) {
            console(now);
            next_console = now + 10000;
        }
        unsigned display = atomic_exchange(&requested_scene, 0);
        if (display) select_scene(display - 1);
        uint8_t loop;
        if (xQueueReceive(looper_commands, &loop, 0) == pdTRUE) update_looper(loop, now);
        unsigned command = midi_songs_command();
        if (command == SONG_PLAY) start_demo(now);
        if (command == SONG_STOP) transport_button(114, now);
        update_stress(now);
        update_song(now);
        int64_t stream_deadline = update_stream(esp_timer_get_time());
        if (memcmp(simulated_pixels, &sounding[FIRST_PIXEL_NOTE], PIXEL_COUNT)) {
            memcpy(simulated_pixels, &sounding[FIRST_PIXEL_NOTE], PIXEL_COUNT);
            ++stats.led_frames;
        }
        // Offer changes immediately after routing. Periodic wakes also refresh the link.
        midi_ble_controls(&controls);
        midi_ble_publish(LIVE, track_notes[LIVE]);
        midi_ble_publish(PLAYBACK, track_notes[PLAYBACK]);
        midi_ble_flush_trace();
        if (report_pending) {
            report();
            report_pending = false;
        }
        int64_t deadline = next_console < stream_deadline ? next_console : stream_deadline;
        if (song_start) {
            int64_t due = song_start + (song_index < song_count
                                        ? song_events[song_index].at_us : song_duration);
            if (due < deadline) {
                deadline = due;
            }
        }
        int64_t delay = deadline - esp_timer_get_time();
        if (delay > 0) {
            ESP_ERROR_CHECK(esp_timer_start_once(wake_timer, delay));
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            esp_timer_stop(wake_timer);
        }
    }
}

void midi_engine_wake(void)
{
    if (engine_task) wake(NULL);
}

bool midi_engine_display(unsigned scene)
{
    if (scene >= ORBIT_SCENE_COUNT) return false;
    atomic_store(&requested_scene, scene + 1);
    midi_engine_wake();
    return true;
}

bool midi_engine_looper(bool record)
{
    uint8_t command = record ? SONG_RECORD : SONG_PLAY;
    if (!looper_commands || xQueueSend(looper_commands, &command, 0) != pdTRUE) return false;
    midi_engine_wake();
    return true;
}

void midi_engine_start(void)
{
    incoming = xQueueCreate(RX_CAPACITY, sizeof(live_event_t));
    looper_commands = xQueueCreate(4, sizeof(uint8_t));
    ESP_ERROR_CHECK(incoming && looper_commands ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0));
    const esp_timer_create_args_t timer = { .callback = wake, .name = "midi_clock" };
    ESP_ERROR_CHECK(esp_timer_create(&timer, &wake_timer));
    ESP_ERROR_CHECK(xTaskCreate(engine, "midi_engine", 4096, NULL, 6, &engine_task)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "UART keys: p play, s stop, v status, [/] displays, c clear, l loop, r record, b benchmark, m metrics");
}
