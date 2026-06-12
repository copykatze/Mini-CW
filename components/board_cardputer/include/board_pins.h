#pragma once

#include "driver/gpio.h"

// M5Stack Cardputer (original) NS4168 I2S speaker pins.
// No I2C codec — NS4168 is driven directly via I2S.
//
// NS4168 BCLK  -> GPIO41   I2S bit clock
// NS4168 LRCK  -> GPIO43   I2S word select / LRCK
// NS4168 DIN   -> GPIO42   I2S data from ESP32 to speaker

#define BOARD_I2S_BCLK  GPIO_NUM_41
#define BOARD_I2S_WS    GPIO_NUM_43
#define BOARD_I2S_DOUT  GPIO_NUM_42
#define BOARD_I2S_MCLK  GPIO_NUM_NC

// I2C is not available: Port.A (GPIO1/GPIO2) is used by the paddle.
// These NC defines satisfy platform_hal log messages without enabling I2C.
#define BOARD_I2C_SDA   GPIO_NUM_NC
#define BOARD_I2C_SCL   GPIO_NUM_NC
