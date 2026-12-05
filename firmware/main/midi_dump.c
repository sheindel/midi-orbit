#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "usb/usb_host.h"
#include "midi_engine.h"
#include "light_pattern.h"
#include "midi_ble.h"
#include "midi_songs.h"
#include "midi_stream.h"
#include "orbit.h"

static const char *TAG = "midi";
static usb_host_client_handle_t client;
static usb_device_handle_t device;
static usb_transfer_t *input;
static usb_transfer_t *output;
static int claimed_interface = -1;
static bool input_pending;
static bool output_pending;
static bool disconnected;
static bool launchkey_mkii;
static uint8_t wanted_button;
static uint8_t lit_button;
static bool rgb_in_flight;
static uint16_t custom_pads;
static int64_t button_off_at;
// The USB task owns the LED state. BLE posts the latest requested button here.
enum { LED_TEST_UNAVAILABLE, LED_TEST_IDLE, INCONTROL_STATUS_NOTE = 11, RGB_REQUEST = 1u << 24, PATTERN_REQUEST = 1u << 25 };
static atomic_uint led_test_request;
static QueueHandle_t transmit_queue;
static atomic_bool transmit_available;
static atomic_bool panic_requested;
static atomic_uint transmit_peak;
static atomic_uint transmit_errors;
static atomic_uint transmit_sent;
static atomic_uint transmit_note_offs;
static unsigned max_packets;
static uint16_t active_channels;
static uint16_t cleanup_channels;
static bool cleanup_reset_controllers;
static unsigned in_flight_messages;

typedef struct {
    uint8_t bytes[3];
} midi_message_t;

// Launchkey MkII: InControl is USB cable 1, and channel 16 gives solid LEDs.
enum { PAD_FIRST = 36, PAD_COUNT = 16, PAD_GREEN = 64, KEY_TRAIL_US = 180000 };
// Physical pad order, left to right on the top row and then the bottom row.
static const uint8_t pad_notes[PAD_COUNT] = {
    40, 41, 42, 43, 48, 49, 50, 51, 36, 37, 38, 39, 44, 45, 46, 47
};
static uint8_t held_keys[128];
static light_mode_t light_mode;
static light_pattern_t light_pattern;
static struct {
    light_color_t color;
    uint8_t sent_color;
    int64_t accent_until;
    int64_t off_at;
} key_lights[PAD_COUNT];

static void update_key_light(unsigned note, uint8_t velocity)
{
    held_keys[note] = velocity;
    unsigned position = (note + PAD_COUNT - PAD_FIRST % PAD_COUNT) % PAD_COUNT;
    unsigned pad = pad_notes[position] - PAD_FIRST;
    int64_t now = esp_timer_get_time();
    light_pattern_key(&light_pattern, position, note, velocity, now);
    if (velocity) {
        key_lights[pad].color = light_octave_color(note);
        key_lights[pad].accent_until = velocity >= 110 ? now + 65000 : 0;
        key_lights[pad].off_at = 0;
        return;
    }
    // Multiple octaves can share a pad. Keep it lit while any mapped key is held.
    for (unsigned key = note % PAD_COUNT; key < sizeof(held_keys); key += PAD_COUNT) {
        if (held_keys[key]) {
            key_lights[pad].color = light_octave_color(key);
            key_lights[pad].off_at = 0;
            return;
        }
    }
    if (key_lights[pad].color && !key_lights[pad].off_at) {
        key_lights[pad].off_at = now + KEY_TRAIL_US;
    }
}

static void close_device(void)
{
    if (input) {
        ESP_ERROR_CHECK(usb_host_transfer_free(input));
        input = NULL;
    }
    if (output) {
        ESP_ERROR_CHECK(usb_host_transfer_free(output));
        output = NULL;
    }
    if (claimed_interface >= 0) {
        ESP_ERROR_CHECK(usb_host_interface_release(client, device, claimed_interface));
        claimed_interface = -1;
    }
    ESP_ERROR_CHECK(usb_host_device_close(client, device));
    device = NULL;
    disconnected = false;
}

static void submit_input(void)
{
    esp_err_t result = usb_host_transfer_submit(input);
    input_pending = result == ESP_OK;
    if (!input_pending) {
        ESP_LOGW(TAG, "USB read submit: %s", esp_err_to_name(result));
    }
}

static void sent(usb_transfer_t *transfer)
{
    output_pending = false;
    bool rgb = rgb_in_flight;
    rgb_in_flight = false;
    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED ||
        transfer->actual_num_bytes != transfer->num_bytes) {
        if (!disconnected) {
            ESP_LOGW(TAG, "USB MIDI write ended with status %d (%d bytes)",
                     transfer->status, transfer->actual_num_bytes);
            if (in_flight_messages) {
                atomic_fetch_add(&transmit_errors, in_flight_messages);
                atomic_store(&panic_requested, true);
            }
        }
        return;
    }
    const uint8_t *packet = transfer->data_buffer;
    for (int offset = 0; offset + 4 <= transfer->actual_num_bytes; offset += 4) {
        midi_ble_trace(true, packet + offset);
    }
    if (rgb) {
        uint8_t number = packet[2];
        if (number >= PAD_FIRST && number < PAD_FIRST + PAD_COUNT) {
            custom_pads |= 1u << (number - PAD_FIRST);
        } else {
            if (lit_button == number) lit_button = 0;
            if (wanted_button == number) wanted_button = 0;
        }
    } else if (packet[0] == 0x1b) {
        lit_button = packet[3] ? packet[2] : 0;
    } else if (packet[0] >> 4) {
        for (int offset = 0; offset < transfer->actual_num_bytes; offset += 4) {
            const uint8_t *event = packet + offset;
            if (event[2] >= PAD_FIRST && event[2] < PAD_FIRST + PAD_COUNT) {
                key_lights[event[2] - PAD_FIRST].sent_color = event[3];
            }
        }
    } else {
        unsigned note_offs = 0;
        for (unsigned i = 0; i < in_flight_messages; ++i, packet += 4) {
            unsigned kind = packet[1] >> 4;
            note_offs += kind == 8 || (kind == 9 && !packet[3]);
        }
        atomic_fetch_add(&transmit_sent, in_flight_messages);
        atomic_fetch_add(&transmit_note_offs, note_offs);
    }
}

static void encode(uint8_t *packet, uint8_t cable, uint8_t status, uint8_t data1, uint8_t data2)
{
    packet[0] = (cable << 4) | (status >> 4);
    packet[1] = status;
    packet[2] = data1;
    packet[3] = data2;
}

static esp_err_t submit_output(unsigned packets)
{
    output->num_bytes = packets * 4;
    esp_err_t result = usb_host_transfer_submit(output);
    output_pending = result == ESP_OK;
    return result;
}

bool midi_usb_available(void)
{
    return atomic_load(&transmit_available);
}

bool midi_usb_enqueue(const uint8_t message[3])
{
    midi_message_t item = { { message[0], message[1], message[2] } };
    if (!midi_usb_available() || atomic_load(&panic_requested) ||
        xQueueSend(transmit_queue, &item, 0) != pdTRUE) {
        return false;
    }
    unsigned depth = uxQueueMessagesWaiting(transmit_queue);
    if (depth > atomic_load(&transmit_peak)) {
        atomic_store(&transmit_peak, depth);
    }
    usb_host_client_unblock(client);
    return true;
}

static bool request_led(unsigned request)
{
    unsigned pending = LED_TEST_IDLE;
    if (!atomic_compare_exchange_strong(&led_test_request, &pending, request)) {
        return false;
    }
    usb_host_client_unblock(client);
    return true;
}

bool midi_usb_test_led(uint8_t button)
{
    return (button == 59 || button == 104 || button == 105 ||
            button == INCONTROL_STATUS_NOTE) && request_led(button);
}

bool midi_usb_rgb(uint8_t number, uint8_t effect, uint8_t color, uint8_t base)
{
    bool square = number >= PAD_FIRST && number < PAD_FIRST + PAD_COUNT;
    if ((!square && number != 104 && number != 105) ||
        effect > 3 || color > 127 || base > 127) {
        return false;
    }
    return request_led(RGB_REQUEST | number | (effect << 7) | (color << 9) | (base << 16));
}

bool midi_usb_light_mode(uint8_t mode)
{
    return mode < LIGHT_MODE_COUNT && request_led(PATTERN_REQUEST | mode);
}

void midi_usb_panic(void)
{
    atomic_store(&panic_requested, true);
    usb_host_client_unblock(client);
}

midi_usb_stats_t midi_usb_metrics(bool reset)
{
    if (reset) {
        atomic_store(&transmit_peak, 0);
        atomic_store(&transmit_errors, 0);
        atomic_store(&transmit_sent, 0);
        atomic_store(&transmit_note_offs, 0);
    }
    return (midi_usb_stats_t) {
        .peak = atomic_load(&transmit_peak),
        .errors = atomic_load(&transmit_errors),
        .sent = atomic_load(&transmit_sent),
        .note_offs = atomic_load(&transmit_note_offs)
    };
}

static bool send_playback(void)
{
    if (!output || output_pending || disconnected) {
        return false;
    }
    if (atomic_exchange(&panic_requested, false)) {
        xQueueReset(transmit_queue);
        cleanup_channels |= active_channels;
        active_channels = 0;
        cleanup_reset_controllers = false;
    }
    unsigned count = 0;
    while (count < max_packets) {
        uint8_t *packet = &output->data_buffer[count * 4];
        if (cleanup_channels) {
            unsigned channel = __builtin_ctz(cleanup_channels);
            encode(packet, 0, 0xb0 | channel, cleanup_reset_controllers ? 121 : 120, 0);
            if (cleanup_reset_controllers) {
                cleanup_channels &= ~(1u << channel);
            }
            cleanup_reset_controllers = !cleanup_reset_controllers;
        } else {
            midi_message_t message;
            if (xQueueReceive(transmit_queue, &message, 0) != pdTRUE) {
                break;
            }
            encode(packet, 0, message.bytes[0], message.bytes[1], message.bytes[2]);
        }
        active_channels |= 1u << (packet[1] & 15);
        ++count;
    }
    if (!count) {
        return false;
    }
    in_flight_messages = count;
    esp_err_t result = submit_output(count);
    if (result != ESP_OK) {
        atomic_fetch_add(&transmit_errors, count);
        atomic_store(&panic_requested, true);
        // Retry on the next USB event or timeout, with the queue reset.
        ESP_LOGW(TAG, "Playback USB write: %s", esp_err_to_name(result));
    }
    return true;
}

static bool send_rgb(unsigned request)
{
    uint8_t number = request & 127;
    unsigned effect = (request >> 7) & 3;
    uint8_t color = (request >> 9) & 127;
    uint8_t base = (request >> 16) & 127;
    uint8_t status = number >= 104 ? 0xb0 : 0x90;
    // Solid, flash, pulse, and off use channels 16, 2, 3, and 16.
    const uint8_t channels[] = { 15, 1, 2, 15 };
    unsigned count = 0;
    if (effect == 1) {
        if (max_packets < 2) return false;
        encode(output->data_buffer, 1, status | 15, number, base);
        ++count;
    }
    encode(output->data_buffer + count * 4, 1, status | channels[effect], number,
           effect == 3 ? 0 : color);
    in_flight_messages = 0;
    esp_err_t result = submit_output(count + 1);
    if (result != ESP_OK) ESP_LOGW(TAG, "RGB LED write submit: %s", esp_err_to_name(result));
    rgb_in_flight = result == ESP_OK;
    return rgb_in_flight;
}

static bool update_test_led(void)
{
    unsigned request = atomic_load(&led_test_request);
    if (request == LED_TEST_UNAVAILABLE) {
        return false;
    }
    if (output_pending) return false;
    if (request != LED_TEST_IDLE) {
        request = atomic_exchange(&led_test_request, LED_TEST_IDLE);
        if (request & RGB_REQUEST) return send_rgb(request);
        if (request & PATTERN_REQUEST) {
            light_mode = request & 127;
            memset(&light_pattern, 0, sizeof(light_pattern));
            light_pattern.sequence_start = esp_timer_get_time();
            return false;
        }
        if (request == INCONTROL_STATUS_NOTE) {
            encode(output->data_buffer, 1, 0x9f, INCONTROL_STATUS_NOTE, 0);
            in_flight_messages = 0;
            esp_err_t result = submit_output(1);
            if (result != ESP_OK) ESP_LOGW(TAG, "InControl status write: %s", esp_err_to_name(result));
            return result == ESP_OK;
        }
        wanted_button = request;
        button_off_at = esp_timer_get_time() + 2000000;
    }
    if (esp_timer_get_time() >= button_off_at) {
        wanted_button = 0;
    }
    if (wanted_button == lit_button) {
        return false;
    }
    uint8_t button = lit_button ? lit_button : wanted_button;
    uint8_t value = lit_button ? 0 : button == 59 ? 127 : PAD_GREEN;
    encode(output->data_buffer, 1, 0xbf, button, value);
    in_flight_messages = 0;
    esp_err_t result = submit_output(1);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Button LED write submit: %s", esp_err_to_name(result));
    }
    return result == ESP_OK;
}

static void send_key_lights(void)
{
    if (!launchkey_mkii || !output || output_pending || disconnected) return;

    int64_t now = esp_timer_get_time();
    const uint8_t palette[] = { 0, 5, PAD_GREEN, 45, 3, 6, 22, 46, 6, 23, 47 };
    uint8_t screen_colors[12] = {0};
    if (light_mode == LIGHT_SCREEN) orbit_pad_colors(screen_colors);
    unsigned count = 0;
    for (unsigned position = 0; position < PAD_COUNT && count < max_packets; ++position) {
        unsigned pad = pad_notes[position] - PAD_FIRST;
        if (custom_pads & (1u << pad)) continue;
        if (key_lights[pad].off_at && now >= key_lights[pad].off_at) {
            key_lights[pad].off_at = 0;
            key_lights[pad].color = LIGHT_OFF;
        }
        light_color_t color = light_pattern_pixel(&light_pattern, light_mode, position, PAD_COUNT, now);
        if (light_mode == LIGHT_OCTAVES) {
            color = now < key_lights[pad].accent_until ? LIGHT_WHITE : key_lights[pad].color;
        }
        uint8_t value = light_mode == LIGHT_SCREEN ?
                        (position < sizeof(screen_colors) ? screen_colors[position] : 0) : palette[color];
        if (value == key_lights[pad].sent_color) continue;
        encode(output->data_buffer + count * 4, 1, 0x9f, pad_notes[position], value);
        ++count;
    }
    if (!count) return;

    in_flight_messages = 0;
    esp_err_t result = submit_output(count);
    if (result != ESP_OK) ESP_LOGW(TAG, "Key lighting write: %s", esp_err_to_name(result));
}

static void received(usb_transfer_t *transfer)
{
    input_pending = false;
    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) {
        ESP_LOGW(TAG, "USB read ended with status %d", transfer->status);
        return;
    }

    for (int offset = 0; offset + 4 <= transfer->actual_num_bytes; offset += 4) {
        const uint8_t *packet = &transfer->data_buffer[offset];
        ESP_LOGD(TAG, "USB-MIDI %02X %02X %02X %02X", packet[0], packet[1], packet[2], packet[3]);
        midi_ble_trace(false, packet);
        midi_engine_input(packet, launchkey_mkii);
        if (launchkey_mkii && light_mode == LIGHT_SEQUENCER &&
            packet[0] == 0x09 && packet[1] == 0x99 && packet[3] > 0 && packet[3] < 128) {
            for (unsigned step = 0; step < PAD_COUNT; ++step) {
                if (packet[2] == pad_notes[step]) {
                    light_pattern_toggle_step(&light_pattern, step);
                    break;
                }
            }
        }
        bool note_on = packet[0] == 0x09 && packet[1] == 0x90;
        bool note_off = packet[0] == 0x08 && packet[1] == 0x80;
        if (launchkey_mkii && (note_on || note_off) && packet[2] < 128 && packet[3] < 128) {
            update_key_light(packet[2], note_on ? packet[3] : 0);
        }
    }
    if (!disconnected) {
        submit_input();
    }
}

static esp_err_t start_midi(void)
{
    const usb_device_desc_t *identity;
    ESP_RETURN_ON_ERROR(usb_host_get_device_descriptor(device, &identity),
                        TAG, "read USB identity");
    ESP_LOGI(TAG, "USB ID %04x:%04x", identity->idVendor, identity->idProduct);
    launchkey_mkii = identity->idVendor == 0x1235 &&
                     (identity->idProduct == 0x007c || identity->idProduct == 0x7c7a);
    memset(held_keys, 0, sizeof(held_keys));
    memset(key_lights, 0, sizeof(key_lights));
    memset(&light_pattern, 0, sizeof(light_pattern));
    custom_pads = 0;
    wanted_button = lit_button = 0;

    const usb_config_desc_t *config;
    ESP_RETURN_ON_ERROR(usb_host_get_active_config_descriptor(device, &config),
                        TAG, "read USB configuration");

    const uint8_t *bytes = (const uint8_t *)config;
    int midi_interface = -1;
    const uint8_t *in_desc = NULL;
    const uint8_t *out_desc = NULL;
    for (size_t offset = 0; offset + 2 <= config->wTotalLength;) {
        const uint8_t *desc = bytes + offset;
        unsigned length = desc[0];
        if (length < 2 || offset + length > config->wTotalLength) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (desc[1] == 4 && length >= 9) {
            ESP_LOGI(TAG, "Interface %u alt %u class %02X/%02X/%02X",
                     desc[2], desc[3], desc[5], desc[6], desc[7]);
        } else if (desc[1] == 5 && length >= 7) {
            ESP_LOGI(TAG, "Endpoint 0x%02X attributes 0x%02X", desc[2], desc[3]);
        }
        // Audio class, MIDIStreaming subclass, default alternate setting.
        if (desc[1] == 4 && length >= 9) {
            if (in_desc) {
                break;
            }
            midi_interface = desc[3] == 0 && desc[5] == 1 && desc[6] == 3
                             && desc[7] == 0 ? desc[2] : -1;
            out_desc = NULL;
        }
        // MIDIStreaming devices can expose bulk or interrupt endpoints.
        if (midi_interface >= 0 && desc[1] == 5 && length >= 7 &&
            ((desc[3] & 3) == 2 || (desc[3] & 3) == 3)) {
            if (desc[2] & 0x80) {
                if (!in_desc) {
                    in_desc = desc;
                }
            } else if (!out_desc) {
                out_desc = desc;
            }
        }
        offset += length;
    }
    if (!in_desc) {
        ESP_LOGW(TAG, "No USB-MIDI bulk or interrupt IN endpoint found");
        return ESP_ERR_NOT_FOUND;
    }
    int packet_size = in_desc[4] | ((in_desc[5] & 7) << 8);
    if (packet_size == 0) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    ESP_RETURN_ON_ERROR(usb_host_interface_claim(client, device, midi_interface, 0),
                        TAG, "claim MIDI interface");
    claimed_interface = midi_interface;
    ESP_RETURN_ON_ERROR(usb_host_transfer_alloc(packet_size, 0, &input),
                        TAG, "allocate MIDI read");
    input->device_handle = device;
    input->bEndpointAddress = in_desc[2];
    input->callback = received;
    input->num_bytes = packet_size;

    max_packets = out_desc ? (out_desc[4] | ((out_desc[5] & 7) << 8)) / 4 : 0;
    if (max_packets) {
        esp_err_t result = usb_host_transfer_alloc(max_packets * 4, 0, &output);
        if (result == ESP_OK) {
            output->device_handle = device;
            output->bEndpointAddress = out_desc[2];
            output->callback = sent;
            output->num_bytes = 4;
            ESP_LOGI(TAG, "MIDI OUT ready on endpoint 0x%02X", out_desc[2]);
            if (launchkey_mkii) {
                ESP_LOGI(TAG, "Launchkey 49 MkII pad feedback on InControl");
            }
        } else {
            ESP_LOGW(TAG, "Allocate MIDI write: %s", esp_err_to_name(result));
        }
    } else if (launchkey_mkii) {
        ESP_LOGW(TAG, "No USB MIDI OUT endpoint for Launchkey pad feedback");
    }
    ESP_LOGI(TAG, "MIDI ready. Play a note or turn a knob.");
    submit_input();
    if (input_pending && output) {
        xQueueReset(transmit_queue);
        atomic_store(&panic_requested, false);
        active_channels = cleanup_channels = 0;
        cleanup_reset_controllers = false;
        atomic_store(&transmit_available, true);
        if (launchkey_mkii) atomic_store(&led_test_request, LED_TEST_IDLE);
    }
    return input_pending ? ESP_OK : ESP_FAIL;
}

static void cancel_transfer(usb_transfer_t *transfer)
{
    usb_host_endpoint_halt(device, transfer->bEndpointAddress);
    usb_host_endpoint_flush(device, transfer->bEndpointAddress);
}

static void device_event(const usb_host_client_event_msg_t *event, void *arg)
{
    (void)arg;
    if (event->event == USB_HOST_CLIENT_EVENT_NEW_DEV && !device) {
        uint8_t address = event->new_dev.address;
        ESP_LOGI(TAG, "USB device enumerated at address %u", (unsigned)address);
        esp_err_t result = usb_host_device_open(client, address, &device);
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "USB open: %s", esp_err_to_name(result));
        } else if (start_midi() != ESP_OK) {
            close_device();
        }
    } else if (event->event == USB_HOST_CLIENT_EVENT_DEV_GONE &&
               event->dev_gone.dev_hdl == device) {
        ESP_LOGI(TAG, "Keyboard disconnected");
        disconnected = true;
        atomic_store(&transmit_available, false);
        atomic_store(&led_test_request, LED_TEST_UNAVAILABLE);
        midi_engine_disconnect();
        if (input_pending) {
            cancel_transfer(input);
        }
        if (output_pending) {
            cancel_transfer(output);
        }
    }
}

static void host_events(void *arg)
{
    (void)arg;
    while (true) {
        ESP_ERROR_CHECK(usb_host_lib_handle_events(portMAX_DELAY, NULL));
    }
}

void app_main(void)
{
    orbit_start();
    const usb_host_config_t host_config = { .intr_flags = ESP_INTR_FLAG_LEVEL1 };
    ESP_ERROR_CHECK(usb_host_install(&host_config));
    const usb_host_client_config_t client_config = {
        .max_num_event_msg = 8,
        .async = { .client_event_callback = device_event },
    };
    ESP_ERROR_CHECK(usb_host_client_register(&client_config, &client));
    transmit_queue = xQueueCreate(128, sizeof(midi_message_t));
    ESP_ERROR_CHECK(transmit_queue ? ESP_OK : ESP_ERR_NO_MEM);
    midi_songs_init();
    midi_stream_init();
    midi_ble_start();
    midi_engine_start();
    ESP_ERROR_CHECK(xTaskCreate(host_events, "usb_host", 4096, NULL, 5, NULL)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "Waiting for USB keyboard on the OTG port");
    while (true) {
        esp_err_t result = usb_host_client_handle_events(client, pdMS_TO_TICKS(20));
        if (result != ESP_ERR_TIMEOUT) {
            ESP_ERROR_CHECK(result);
        }
        if (disconnected && !input_pending && !output_pending) {
            close_device();
        }
        if (!update_test_led() && !send_playback()) {
            send_key_lights();
        }
    }
}
