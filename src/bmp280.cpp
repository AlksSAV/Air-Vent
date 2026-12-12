#include "bmp280.h"

#include <Arduino.h>
#include <Wire.h>
#include <math.h>

// Register map from the Bosch BMP280 datasheet (BST-BMP280-DS001), section 8.
#define REG_DIG_START   0x88  // dig_T1..dig_T3, dig_P1..dig_P9, 24 bytes
#define REG_CHIP_ID     0xD0
#define REG_PRESS_MSB   0xF7  // 0xF7..0xF9 pressure, 0xFA..0xFC temperature
#define REG_CTRL_MEAS   0xF4
#define REG_CONFIG      0xF5

#define CHIP_ID_BMP280  0x58

// Trim registers are twelve 16-bit little-endian values laid out continuously
// from 0x88. dig_T1 and dig_P1 are unsigned and read back through (uint16_t).
enum {
  DIG_T1 = 0,
  DIG_T2,
  DIG_T3,
  DIG_P1,
  DIG_P2,
  DIG_P3,
  DIG_P4,
  DIG_P5,
  DIG_P6,
  DIG_P7,
  DIG_P8,
  DIG_P9,
  DIG_COUNT
};

static uint8_t s_addr = 0;
static int16_t s_dig[DIG_COUNT];
static int32_t s_t_fine = 0;
static bool s_ready = false;

// A short timeout is set on the bus by sensors_init(), so a stuck line ends in
// a failed transaction here rather than in a hung loop().
static bool read_block(uint8_t reg, uint8_t *buf, uint8_t len) {
  Wire.beginTransmission(s_addr);
  Wire.write(reg);
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom(s_addr, len) != len) return false;
  for (uint8_t i = 0; i < len; i++) buf[i] = Wire.read();
  return true;
}

static bool write_register(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(s_addr);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

// Compensation of the raw temperature, datasheet 8.1 in its int32 form: shifts
// and multiplies only, no division. The result is kept as t_fine because the
// pressure formula needs it, and the chip temperature is not used anywhere.
static void compensate_temperature(int32_t adc_t) {
  int32_t base = adc_t >> 4;
  int32_t var1 =
      ((((adc_t >> 3) - ((int32_t)(uint16_t)s_dig[DIG_T1] << 1)) *
        (int32_t)s_dig[DIG_T2]) >>
       11);
  int32_t var2 = (((((base - (int32_t)(uint16_t)s_dig[DIG_T1]) *
                     (base - (int32_t)(uint16_t)s_dig[DIG_T1])) >>
                    12) *
                   (int32_t)s_dig[DIG_T3]) >>
                  14);
  s_t_fine = var1 + var2;
}

// Compensation of the raw pressure, datasheet 8.2 in the int64 form the
// previous library used, copied term for term so the readings do not shift:
// the stand already logged 1015.6 hPa through this exact arithmetic. The float
// variant printed next to it in the same datasheet chapter is not equivalent,
// it drops the dig_P8 term, so it cannot be substituted here.
// Returns Pa.
static float compensate_pressure(int32_t adc_p) {
  int64_t var1 = (int64_t)s_t_fine - 128000;
  int64_t var2 = var1 * var1 * (int64_t)s_dig[DIG_P6];
  var2 = var2 + ((var1 * (int64_t)s_dig[DIG_P5]) << 17);
  var2 = var2 + (((int64_t)s_dig[DIG_P4]) << 35);
  var1 = ((var1 * var1 * (int64_t)s_dig[DIG_P3]) >> 8) +
         ((var1 * (int64_t)s_dig[DIG_P2]) << 12);
  var1 = (((((int64_t)1) << 47) + var1)) * ((int64_t)s_dig[DIG_P1]) >> 33;

  if (var1 == 0) return NAN;  // avoid the division by zero

  int64_t p = 1048576 - adc_p;
  p = (((p << 31) - var2) * 3125) / var1;
  var1 = (((int64_t)s_dig[DIG_P9]) * (p >> 13) * (p >> 13)) >> 25;
  var2 = (((int64_t)s_dig[DIG_P8]) * p) >> 19;

  p = ((p + var1 + var2) >> 8) + (((int64_t)s_dig[DIG_P7]) << 4);
  return (float)p / 256.0f;
}

bool bmp280_begin(uint8_t address) {
  s_addr = address;
  s_ready = false;

  // This is the only user of the bus, so the driver owns bringing it up.
  Wire.begin();

  uint8_t id = 0;
  if (!read_block(REG_CHIP_ID, &id, 1) || id != CHIP_ID_BMP280) return false;

  uint8_t trim[DIG_COUNT * 2];
  if (!read_block(REG_DIG_START, trim, sizeof(trim))) return false;
  for (uint8_t i = 0; i < DIG_COUNT; i++) {
    s_dig[i] = (int16_t)((uint16_t)trim[i * 2] |
                         ((uint16_t)trim[i * 2 + 1] << 8));
  }

  // 0.5 ms standby with no IIR filter, then oversampling x16 for both channels
  // in normal mode. These are the words the previous library wrote, so the
  // readings stay comparable with what was measured on the stand.
  if (!write_register(REG_CONFIG, 0x00)) return false;
  if (!write_register(REG_CTRL_MEAS, 0xB7)) return false;

  delay(100);
  s_ready = true;
  return true;
}

float bmp280_read_pressure_hpa() {
  if (!s_ready) return NAN;

  // Pressure and temperature sit back to back at 0xF7, so one burst read
  // feeds both halves of the compensation and costs a single transaction.
  uint8_t raw[6];
  if (!read_block(REG_PRESS_MSB, raw, sizeof(raw))) return NAN;

  int32_t adc_p =
      ((int32_t)raw[0] << 12) | ((int32_t)raw[1] << 4) | (raw[2] >> 4);
  int32_t adc_t =
      ((int32_t)raw[3] << 12) | ((int32_t)raw[4] << 4) | (raw[5] >> 4);

  compensate_temperature(adc_t);
  return compensate_pressure(adc_p) / 100.0f;
}
