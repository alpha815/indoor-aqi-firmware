#pragma once
// LOLIN D32 pin map, indoor node.

// Sensor bus: SPS30, SCD41 and BME680 share one I2C bus. 100 kHz is the SPS30's maximum.
#define BOARD_I2C_SDA 21
#define BOARD_I2C_SCL 22
#define BOARD_I2C_HZ 100000

#define BOARD_SPS30_ADDR 0x69
#define BOARD_SCD41_ADDR 0x62
#define BOARD_BME680_ADDR 0x77     // probed first
#define BOARD_BME680_ADDR_ALT 0x76 // probed if nothing answers at BOARD_BME680_ADDR

// Supply of all three sensors (one switched rail)
#define BOARD_POWER_EN 4 // HIGH = power on, LOW = power off

// Battery: VBAT -> 100k/100k divider -> GPIO35 (ADC1, works with Wi-Fi on)
#define BOARD_VBAT_PIN 35
#define BOARD_VBAT_DIVIDER 2.0f

// Activity status LED (on-board LED of the LOLIN D32)
#define BOARD_LED_STATUS 5
#define BOARD_LED_ACTIVE_LOW 1 // 1: LED lights when the pin is LOW
