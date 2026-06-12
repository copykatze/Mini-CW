#include "board_i2c.h"

#include "esp_log.h"

static const char* TAG = "BOARD_I2C";

/*
 * I2C is not available on the original Cardputer when the paddle occupies
 * Port.A (GPIO1/GPIO2). These stubs let callers fail gracefully (e.g. the
 * RTC probe in platform_hal) without crashing.
 */

esp_err_t board_i2c_init(void)
{
    ESP_LOGW(TAG, "I2C not available: Port.A pins used for paddle (G1/G2)");
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t board_i2c_get_bus(i2c_master_bus_handle_t* out_bus)
{
    if (!out_bus) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_bus = nullptr;
    ESP_LOGW(TAG, "I2C bus not available: Port.A pins used for paddle (G1/G2)");
    return ESP_ERR_NOT_SUPPORTED;
}
