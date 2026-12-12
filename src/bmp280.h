#ifndef BMP280_H
#define BMP280_H

#include <stdint.h>

// Bare BMP280 driver: I2C only, pressure only. Adafruit_BMP280 also linked
// Adafruit BusIO, Adafruit_SPIDevice and the SPI library for one register
// read, which the release image has no room for.
bool bmp280_begin(uint8_t address);

// Pressure in hPa. NAN means the chip did not answer, so the caller keeps the
// previous value the same way it does for any other rejected reading.
float bmp280_read_pressure_hpa();

#endif  // BMP280_H
