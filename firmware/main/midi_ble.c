#include "midi_ble.h"
#include "midi_engine.h"
#include "midi_songs.h"
#include "midi_stream.h"
#include "orbit.h"

#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "midi_ble";
static ble_uuid128_t service = BLE_UUID128_INIT(
    0x01, 0x00, 0xae, 0x5c, 0xa5, 0x10, 0x2b, 0xa1, 0xc5, 0x4b, 0x10, 0xd3, 0x62, 0x46, 0x4d, 0x9f);
static const ble_uuid128_t notes = BLE_UUID128_INIT(
    0x02, 0x00, 0xae, 0x5c, 0xa5, 0x10, 0x2b, 0xa1, 0xc5, 0x4b, 0x10, 0xd3, 0x62, 0x46, 0x4d, 0x9f);

static const ble_uuid128_t raw = BLE_UUID128_INIT(
    0x03, 0x00, 0xae, 0x5c, 0xa5, 0x10, 0x2b, 0xa1, 0xc5, 0x4b, 0x10, 0xd3, 0x62, 0x46, 0x4d, 0x9f);

static const ble_uuid128_t songs = BLE_UUID128_INIT(
    0x04, 0x00, 0xae, 0x5c, 0xa5, 0x10, 0x2b, 0xa1, 0xc5, 0x4b, 0x10, 0xd3, 0x62, 0x46, 0x4d, 0x9f);

static const ble_uuid128_t stream = BLE_UUID128_INIT(
    0x05, 0x00, 0xae, 0x5c, 0xa5, 0x10, 0x2b, 0xa1, 0xc5, 0x4b, 0x10, 0xd3, 0x62, 0x46, 0x4d, 0x9f);

enum { NO_CONNECTION = BLE_HS_CONN_HANDLE_NONE, ATT_PAYLOAD = 20, FINAL_FRAGMENT = 0x80 };
static atomic_uint subscription = NO_CONNECTION;
static uint16_t note_handle, raw_handle;
static atomic_uint trace_subscription = NO_CONNECTION;
static QueueHandle_t trace_queue;

enum { TRACE_BYTES = 10, TRACE_CAPACITY = 128 };
typedef struct {
    unsigned subscription;
    uint8_t bytes[TRACE_BYTES];
} trace_record_t;
static uint8_t own_addr_type;

typedef struct {
    uint8_t active[128];
    unsigned subscription, next_note, fragment;
    uint8_t sequence;
    int64_t sent_at;
} snapshot_t;

static bool notify(unsigned connection, uint16_t handle, const uint8_t *packet, unsigned size)
{
    struct os_mbuf *buffer = ble_hs_mbuf_from_flat(packet, size);
    return buffer && !ble_gatts_notify_custom((uint16_t)connection, handle, buffer);
}

// Only the USB client task produces trace records. Never wait for a BLE reader.
void midi_ble_trace(bool output, const uint8_t packet[4])
{
    static uint8_t sequence;
    unsigned current = atomic_load(&trace_subscription);
    if ((uint16_t)current == NO_CONNECTION) {
        return;
    }
    uint32_t us = (uint32_t)esp_timer_get_time();
    trace_record_t record = {
        .subscription = current,
        .bytes = { sequence++, output, us, us >> 8, us >> 16, us >> 24,
                   packet[0], packet[1], packet[2], packet[3] },
    };
    xQueueSend(trace_queue, &record, 0);
}

void midi_ble_flush_trace(void)
{
    static int64_t last_send;
    unsigned current = atomic_load(&trace_subscription);
    int64_t now = esp_timer_get_time();
    if ((uint16_t)current == NO_CONNECTION || now - last_send < 5000) {
        return;
    }

    uint8_t packet[ATT_PAYLOAD];
    unsigned length = 0;
    trace_record_t record;
    while (length + TRACE_BYTES <= sizeof(packet) && xQueueReceive(trace_queue, &record, 0) == pdTRUE) {
        if (record.subscription == current) {
            memcpy(packet + length, record.bytes, TRACE_BYTES);
            length += TRACE_BYTES;
        }
    }
    if (length) {
        last_send = now;
        notify(current, raw_handle, packet, length);
    }
}

// Independent snapshots let the browser recover a missing update for either track.
void midi_ble_publish(unsigned track, const uint8_t notes[128])
{
    static snapshot_t snapshots[2];
    snapshot_t *state = &snapshots[track];
    unsigned current = atomic_load(&subscription);
    if ((uint16_t)current == NO_CONNECTION) {
        return;
    }
    if (current != state->subscription) {
        state->subscription = current;
        state->next_note = state->fragment = 0;
        state->sent_at = 0;
    }
    int64_t now = esp_timer_get_time();
    if (!state->fragment) {
        if (state->sent_at && now - state->sent_at < 250000 &&
            !memcmp(state->active, notes, sizeof(state->active))) {
            return;
        }
        memcpy(state->active, notes, sizeof(state->active));
        ++state->sequence;
    }

    do {
        uint8_t packet[ATT_PAYLOAD] = { state->sequence, state->fragment | (track << 6) };
        unsigned note = state->next_note;
        unsigned size = 2;
        for (; note < sizeof(state->active); ++note) {
            if (!state->active[note]) {
                continue;
            }
            if (size == sizeof(packet)) {
                break;
            }
            packet[size++] = note;
            packet[size++] = state->active[note];
        }
        if (note == sizeof(state->active)) {
            packet[1] |= FINAL_FRAGMENT;
        }
        if (!notify(current, note_handle, packet, size)) {
            return;
        }
        state->next_note = note;
        ++state->fragment;
    } while (state->next_note < sizeof(state->active));

    state->next_note = state->fragment = 0;
    state->sent_at = now;
}

void midi_ble_controls(const midi_ble_controls_t *controls)
{
    static unsigned previous_subscription;
    static midi_ble_controls_t previous;
    static int64_t sent_at;
    unsigned current = atomic_load(&subscription);
    if ((uint16_t)current == NO_CONNECTION) {
        return;
    }
    int64_t now = esp_timer_get_time();
    if (current == previous_subscription && now - sent_at < 250000 &&
        !memcmp(controls, &previous, sizeof(previous))) {
        return;
    }
    // Control snapshots have odd length. Note snapshots always have even length.
    uint8_t packet[9] = { 1, controls->bend_low, controls->bend_high, controls->modulation,
                          controls->live_level, controls->song_level, controls->master_level,
                          controls->live_filter, controls->song_filter };
    uint8_t extra[13] = { 2 };
    memcpy(&extra[1], controls->extra, sizeof(controls->extra));
    bool refresh = current != previous_subscription || now - sent_at >= 250000;
    bool base_sent = (!refresh && !memcmp(controls, &previous, offsetof(midi_ble_controls_t, extra))) ||
                     notify(current, note_handle, packet, sizeof(packet));
    bool extra_sent = (!refresh && !memcmp(controls->extra, previous.extra, sizeof(controls->extra))) ||
                      notify(current, note_handle, extra, sizeof(extra));
    if (base_sent && extra_sent) {
        previous = *controls;
        previous_subscription = current;
        sent_at = now;
    }
}

static int access_note(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    (void)ctxt;
    (void)arg;
    return BLE_ATT_ERR_READ_NOT_PERMITTED;
}

static int access_songs(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    uint8_t data[20];
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        unsigned length = midi_songs_read(data);
        return os_mbuf_append(ctxt->om, data, length) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    unsigned length = OS_MBUF_PKTLEN(ctxt->om);
    if (length > sizeof(data) || os_mbuf_copydata(ctxt->om, 0, length, data)) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    // Keep the existing GATT layout so clients with cached discovery can run the test.
    if (length && data[0] == 9) {
        return length == 2 && midi_usb_test_led(data[1]) ? 0 : BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    if (length && data[0] == 10) {
        return length == 5 && midi_usb_rgb(data[1], data[2], data[3], data[4])
               ? 0 : BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    if (length && data[0] == 11) {
        return length == 2 && midi_usb_light_mode(data[1]) ? 0 : BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    if (length && data[0] == 12) {
        return length == 2 && midi_engine_display(data[1]) ? 0 : BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    if (length && data[0] == 13) {
        if (length != 2 || data[1] > 1) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        return midi_engine_looper(data[1] != 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (length && data[0] == 14) {
        if (length != 1) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        orbit_reset_view();
        return 0;
    }
    if (!midi_songs_write(data, length)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    midi_engine_wake();
    return 0;
}

static int access_stream(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t status[STREAM_STATUS_BYTES];
        midi_stream_status(status);
        return os_mbuf_append(ctxt->om, status, sizeof(status)) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    uint8_t data[STREAM_WRITE_BYTES];
    unsigned length = OS_MBUF_PKTLEN(ctxt->om);
    if (length > sizeof(data) || os_mbuf_copydata(ctxt->om, 0, length, data)) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    if (!midi_stream_write(data, length)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    midi_engine_wake();
    return 0;
}

static const struct ble_gatt_chr_def characteristics[] = {
    { .uuid = &notes.u, .access_cb = access_note, .flags = BLE_GATT_CHR_F_NOTIFY,
      .val_handle = &note_handle },
    { .uuid = &raw.u, .access_cb = access_note, .flags = BLE_GATT_CHR_F_NOTIFY,
      .val_handle = &raw_handle },
    { .uuid = &songs.u, .access_cb = access_songs, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE },
    { .uuid = &stream.u, .access_cb = access_stream, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE },
    { 0 }
};

static const struct ble_gatt_svc_def services[] = {
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service.u, .characteristics = characteristics },
    { 0 }
};

static void advertise(void);

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status) {
            advertise();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        atomic_store(&subscription, NO_CONNECTION);
        atomic_store(&trace_subscription, NO_CONNECTION);
        midi_stream_disconnect();
        midi_engine_wake();
        advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == note_handle) {
            static unsigned generation;
            atomic_store(&subscription, event->subscribe.cur_notify
                         ? (++generation << 16) | event->subscribe.conn_handle : NO_CONNECTION);
            ESP_LOGI(TAG, "Browser notifications %s",
                     event->subscribe.cur_notify ? "enabled" : "disabled");
        } else if (event->subscribe.attr_handle == raw_handle) {
            static unsigned trace_generation;
            atomic_store(&trace_subscription, event->subscribe.cur_notify
                         ? (++trace_generation << 16) | event->subscribe.conn_handle : NO_CONNECTION);
        }
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    }
    return 0;
}

static void advertise(void)
{
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = &service, .num_uuids128 = 1, .uuids128_is_complete = 1
    };
    int result = ble_gap_adv_set_fields(&fields);
    if (!result) {
        const uint8_t name[] = "MIDI Orbit";
        struct ble_hs_adv_fields response = {
            .name = name, .name_len = sizeof(name) - 1, .name_is_complete = 1
        };
        result = ble_gap_adv_rsp_set_fields(&response);
    }
    if (!result) {
        const struct ble_gap_adv_params parameters = {
            .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN
        };
        result = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER, &parameters, gap_event, NULL);
    }
    if (result) {
        ESP_LOGW(TAG, "BLE advertising error %d", result);
    } else {
        ESP_LOGI(TAG, "Advertising MIDI Orbit");
    }
}

static void synchronized(void)
{
    if (ble_hs_util_ensure_addr(0) == 0 && ble_hs_id_infer_auto(0, &own_addr_type) == 0) {
        advertise();
    }
}

static void host(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void midi_ble_start(void)
{
    esp_err_t result = nvs_flash_init();
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "BLE unavailable: NVS %s", esp_err_to_name(result));
        return;
    }
    if (nimble_port_init() != ESP_OK) {
        ESP_LOGW(TAG, "BLE controller initialization failed");
        return;
    }
    trace_queue = xQueueCreate(TRACE_CAPACITY, sizeof(trace_record_t));
    if (!trace_queue) {
        ESP_LOGW(TAG, "BLE trace queue allocation failed");
        return;
    }
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_svc_gap_device_name_set("MIDI Orbit") || ble_gatts_count_cfg(services) ||
        ble_gatts_add_svcs(services)) {
        ESP_LOGW(TAG, "BLE service initialization failed");
        return;
    }
    ble_hs_cfg.sync_cb = synchronized;
    nimble_port_freertos_init(host);
}
