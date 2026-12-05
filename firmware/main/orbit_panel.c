#include "orbit_panel.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lcd_panel_rgb.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

enum { LCD_RESET = 1 << 0, TOUCH_RESET = 1 << 1, LCD_CS = 1 << 2,
       EXPANDER_ADDRESS = 0x20, TOUCH_ADDRESS = 0x15 };

static esp_lcd_panel_handle_t panel;
static SemaphoreHandle_t scanout_finished;
static i2c_master_dev_handle_t touch;

static const struct {
    uint8_t command;
    uint8_t size;
    uint8_t data[16];
    uint16_t delay_ms;
} init_commands[] = {
    // ST7701S register values for the Waveshare 2.1-inch panel.
    { 0xFF, 5, { 0x77, 0x01, 0x00, 0x00, 0x10 }, 0 },
    { 0xC0, 2, { 0x3B, 0x00 }, 0 },
    { 0xC1, 2, { 0x0B, 0x02 }, 0 },
    { 0xC2, 2, { 0x07, 0x02 }, 0 },
    { 0xCC, 1, { 0x10 }, 0 },
    { 0xCD, 1, { 0x08 }, 0 },
    { 0xB0, 16, { 0x00, 0x11, 0x16, 0x0E, 0x11, 0x06, 0x05, 0x09, 0x08, 0x21, 0x06, 0x13, 0x10, 0x29, 0x31, 0x18 }, 0 },
    { 0xB1, 16, { 0x00, 0x11, 0x16, 0x0E, 0x11, 0x07, 0x05, 0x09, 0x09, 0x21, 0x05, 0x13, 0x11, 0x2A, 0x31, 0x18 }, 0 },
    { 0xFF, 5, { 0x77, 0x01, 0x00, 0x00, 0x11 }, 0 },
    { 0xB0, 1, { 0x6D }, 0 },
    { 0xB1, 1, { 0x37 }, 0 },
    { 0xB2, 1, { 0x81 }, 0 },
    { 0xB3, 1, { 0x80 }, 0 },
    { 0xB5, 1, { 0x43 }, 0 },
    { 0xB7, 1, { 0x85 }, 0 },
    { 0xB8, 1, { 0x20 }, 0 },
    { 0xC1, 1, { 0x78 }, 0 },
    { 0xC2, 1, { 0x78 }, 0 },
    { 0xD0, 1, { 0x88 }, 0 },
    { 0xE0, 3, { 0x00, 0x00, 0x02 }, 0 },
    { 0xE1, 11, { 0x03, 0xA0, 0x00, 0x00, 0x04, 0xA0, 0x00, 0x00, 0x00, 0x20, 0x20 }, 0 },
    { 0xE2, 13, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0 },
    { 0xE3, 4, { 0x00, 0x00, 0x11, 0x00 }, 0 },
    { 0xE4, 2, { 0x22, 0x00 }, 0 },
    { 0xE5, 16, { 0x05, 0xEC, 0xA0, 0xA0, 0x07, 0xEE, 0xA0, 0xA0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0 },
    { 0xE6, 4, { 0x00, 0x00, 0x11, 0x00 }, 0 },
    { 0xE7, 2, { 0x22, 0x00 }, 0 },
    { 0xE8, 16, { 0x06, 0xED, 0xA0, 0xA0, 0x08, 0xEF, 0xA0, 0xA0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, 0 },
    { 0xEB, 7, { 0x00, 0x00, 0x40, 0x40, 0x00, 0x00, 0x00 }, 0 },
    { 0xED, 16, { 0xFF, 0xFF, 0xFF, 0xBA, 0x0A, 0xBF, 0x45, 0xFF, 0xFF, 0x54, 0xFB, 0xA0, 0xAB, 0xFF, 0xFF, 0xFF }, 0 },
    { 0xEF, 6, { 0x10, 0x0D, 0x04, 0x08, 0x3F, 0x1F }, 0 },
    { 0xFF, 5, { 0x77, 0x01, 0x00, 0x00, 0x13 }, 0 },
    { 0xEF, 1, { 0x08 }, 0 },
    { 0xFF, 5, { 0x77, 0x01, 0x00, 0x00, 0x00 }, 0 },
    { 0x36, 1, { 0x00 }, 0 },
    { 0x3A, 1, { 0x66 }, 0 },
    { 0x11, 0, { 0 }, 480 },
    { 0x20, 0, { 0 }, 120 },
    { 0x29, 0, { 0 }, 0 },
};

static void expander_write(i2c_master_dev_handle_t expander, uint8_t reg, uint8_t value)
{
    const uint8_t payload[] = { reg, value };
    ESP_ERROR_CHECK(i2c_master_transmit(expander, payload, sizeof(payload), 250));
}

static void panel_registers_init(void)
{
    const i2c_master_bus_config_t i2c = {
        .i2c_port = I2C_NUM_0, .clk_source = I2C_CLK_SRC_DEFAULT,
        .sda_io_num = 15, .scl_io_num = 7, .glitch_ignore_cnt = 7,
    };
    const i2c_device_config_t expander_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = EXPANDER_ADDRESS, .scl_speed_hz = 400000,
    };
    i2c_master_bus_handle_t i2c_bus;
    i2c_master_dev_handle_t expander;
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c, &i2c_bus));
    ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c_bus, &expander_config, &expander));

    expander_write(expander, 1, 0xFF & ~(LCD_RESET | TOUCH_RESET));
    expander_write(expander, 3, 0xFF & ~(LCD_RESET | TOUCH_RESET | LCD_CS));
    vTaskDelay(pdMS_TO_TICKS(20));
    expander_write(expander, 1, 0xFF);
    vTaskDelay(pdMS_TO_TICKS(60));
    expander_write(expander, 1, 0xFF & ~LCD_CS);
    vTaskDelay(pdMS_TO_TICKS(60));

    const spi_bus_config_t bus = {
        .mosi_io_num = 1, .sclk_io_num = 2, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1,
        .data4_io_num = -1, .data5_io_num = -1, .data6_io_num = -1, .data7_io_num = -1,
    };
    const spi_device_interface_config_t device = {
        .command_bits = 1, .address_bits = 8, .clock_speed_hz = 4000000,
        .spics_io_num = -1, .queue_size = 1,
    };
    spi_device_handle_t spi;
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_DISABLED));
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &device, &spi));
    for (size_t i = 0; i < sizeof(init_commands) / sizeof(init_commands[0]); ++i) {
        spi_transaction_t transaction = { .addr = init_commands[i].command };
        ESP_ERROR_CHECK(spi_device_polling_transmit(spi, &transaction));
        for (unsigned j = 0; j < init_commands[i].size; ++j) {
            transaction.cmd = 1;
            transaction.addr = init_commands[i].data[j];
            ESP_ERROR_CHECK(spi_device_polling_transmit(spi, &transaction));
        }
        if (init_commands[i].delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(init_commands[i].delay_ms));
        }
    }
    expander_write(expander, 1, 0xFF);
    ESP_ERROR_CHECK(spi_bus_remove_device(spi));
    ESP_ERROR_CHECK(spi_bus_free(SPI2_HOST));
    ESP_ERROR_CHECK(i2c_master_bus_rm_device(expander));
    const i2c_device_config_t touch_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TOUCH_ADDRESS, .scl_speed_hz = 100000,
    };
    // The display can still be operated through MIDI Orbit or UART if touch is absent.
    if (i2c_master_probe(i2c_bus, TOUCH_ADDRESS, 20) == ESP_OK &&
        i2c_master_bus_add_device(i2c_bus, &touch_config, &touch) == ESP_OK) {
        const uint8_t keep_awake[] = {0xfe, 0xff};
        if (i2c_master_transmit(touch, keep_awake, sizeof(keep_awake), 20) == ESP_OK) return;
        i2c_master_bus_rm_device(touch);
        touch = NULL;
    }
    ESP_LOGW("orbit", "Touch controller unavailable");
    ESP_ERROR_CHECK(i2c_del_master_bus(i2c_bus));
}

static bool frame_end(esp_lcd_panel_handle_t handle,
                      const esp_lcd_rgb_panel_event_data_t *event, void *context)
{
    (void)handle;
    (void)event;
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(context, &wake);
    return wake == pdTRUE;
}

void orbit_panel_init(uint16_t *frames[2])
{
    ESP_ERROR_CHECK(gpio_set_direction(6, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_set_level(6, 0));
    panel_registers_init();

    const esp_lcd_rgb_panel_config_t config = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .data_width = 16, .dma_burst_size = 64, .num_fbs = 2,
        // Feed the LCD DMA from internal RAM while the renderer writes to PSRAM.
        .bounce_buffer_size_px = 10 * ORBIT_SIZE,
        .disp_gpio_num = -1, .pclk_gpio_num = 41, .vsync_gpio_num = 39,
        .hsync_gpio_num = 38, .de_gpio_num = 40,
        .data_gpio_nums = { 5, 45, 48, 47, 21, 14, 13, 12, 11, 10, 9, 46, 3, 8, 18, 17 },
        .timings = {
            .pclk_hz = 12000000, .h_res = ORBIT_SIZE, .v_res = ORBIT_SIZE,
            .hsync_back_porch = 10, .hsync_front_porch = 50, .hsync_pulse_width = 8,
            .vsync_back_porch = 8, .vsync_front_porch = 8, .vsync_pulse_width = 3,
        },
        .flags.fb_in_psram = true,
    };
    ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&config, &panel));
    scanout_finished = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(scanout_finished ? ESP_OK : ESP_ERR_NO_MEM);
    const esp_lcd_rgb_panel_event_callbacks_t callbacks = {
        .on_frame_buf_complete = frame_end,
    };
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(panel, &callbacks,
                                                              scanout_finished));
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_get_frame_buffer(panel, 2, (void **)&frames[0],
                                                      (void **)&frames[1]));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(gpio_set_level(6, 1));
}

void orbit_panel_show(const uint16_t *frame)
{
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel, 0, 0, ORBIT_SIZE, ORBIT_SIZE, frame));
    xSemaphoreTake(scanout_finished, 0);
    // Wait for the LCD driver to latch the new frame and finish reading it.
    xSemaphoreTake(scanout_finished, portMAX_DELAY);
    xSemaphoreTake(scanout_finished, portMAX_DELAY);
}


bool orbit_panel_has_touch(void)
{
    return touch != NULL;
}

bool orbit_panel_touch(int *x, int *y)
{
    if (!touch) return false;
    const uint8_t start = 2; // CST820 contact count followed by X and Y.
    uint8_t data[5];
    if (i2c_master_transmit(touch, &start, 1, 10) != ESP_OK ||
        i2c_master_receive(touch, data, sizeof(data), 10) != ESP_OK ||
        !(data[0] & 15) || (data[1] >> 6) == 1) return false;
    *x = ((data[1] & 15) << 8) | data[2];
    *y = ((data[3] & 15) << 8) | data[4];
    return *x < ORBIT_SIZE && *y < ORBIT_SIZE;
}
