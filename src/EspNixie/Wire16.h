#pragma once
#include <Arduino.h>
#include <OneWire.h>

// Dedicated single-drop DS18B20. GPIO16 is on the RTC peripheral. Release
// DQ instead of driving it high during ordinary slots. The external pull-up
// restores idle. Only parasite-powered conversion needs a sustained high.
class Wire16 {
  static inline void low() {
    GP16O &= ~1U;
    GP16E |= 1U;
  }
  static inline void release() { GP16E &= ~1U; }
  static inline bool high() { return GP16I & 1U; }
  static void IRAM_ATTR slot(bool one, bool power) {
    noInterrupts();
    low();
    delayMicroseconds(one ? 6 : 62);
    if (power)
      GP16O |= 1U;
    else
      release();
    interrupts();
    delayMicroseconds(one ? 64 : 8);
  }
  static bool IRAM_ATTR sample() {
    noInterrupts();
    low();
    delayMicroseconds(2);
    release();
    delayMicroseconds(9);
    bool b = high();
    interrupts();
    delayMicroseconds(58);
    return b;
  }
  static uint8_t readByte() {
    uint8_t v = 0;
    for (int i = 0; i < 8; i++)
      if (sample())
        v |= 1u << i;
    return v;
  }

public:
  bool rises = false, presence = false;
  int family = -1;
  static uint8_t crc8(uint8_t *data, int n) { return OneWire::crc8(data, n); }
  void begin(int pin) {
    pinMode(pin, INPUT);
    GP16O &= ~1U;
    family = -1;
  }
  void depower() {
    release();
    delayMicroseconds(10);
  }
  bool IRAM_ATTR reset() {
    low();
    delayMicroseconds(490);
    noInterrupts();
    release();
    delayMicroseconds(10);
    rises = high();
    delayMicroseconds(60);
    presence = !high();
    interrupts();
    delayMicroseconds(415);
    return presence && high();
  }
  static void write(uint8_t v, bool power = false) {
    for (int i = 0; i < 8; i++)
      slot(v & (1u << i), power && i == 7);
  }
  bool readRom(uint8_t *addr) {
    // READ ROM is valid with exactly one sensor on the board.
    write(0x33);
    uint8_t all = 255, any = 0;
    for (int i = 0; i < 8; i++) {
      uint8_t v = addr[i] = readByte();
      all &= v;
      any |= v;
    }
    family = addr[0];
    return all != 255 && any != 0;
  }
  bool readPowerSupply() {
    if (!reset())
      return false;
    write(0xcc);
    write(0xb4);
    return !sample();
  }
  bool readScratchPad(uint8_t *data) {
    if (!reset())
      return false;
    write(0xcc);
    write(0xbe);
    for (int i = 0; i < 9; i++)
      data[i] = readByte();
    return true;
  }
};
