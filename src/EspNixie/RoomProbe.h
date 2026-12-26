#pragma once
#include "Data.h"

// Discovery never depends on DallasTemperature's boot-time device count.
// Once found, address the same DS18B20 until an error requires rediscovery.
struct RoomProbe {
  static constexpr uint8_t pin = 16;
  enum State : uint8_t {
    Starting,
    Converting,
    Ready,
    LineLow,
    NoPresence,
    NoAddress,
    RomCrc,
    Family,
    ReadError,
    DataCrc,
    Range,
    PowerUp
  };
  State state = Starting;
  uint32_t errors = 0, since = 0;
  bool known = false, parasite = false, confirm85 = false;
  uint8_t address[8]{};

  void fail(State why, Reading &out) {
    known = false;
    confirm85 = why == PowerUp;
    state = why;
    ++errors;
    out.valid = false;
  }
  template <class Wire, class Sensor, class Idle>
  void tick(uint32_t now, Reading &out, Wire &wire, Sensor &sensor, Idle idleHigh) {
    if (state == Converting) {
      if (!due(now, since, 800))
        return;
      since = now;
      wire.depower();
      uint8_t data[9]{};
      if (!sensor.readScratchPad(address, data))
        return fail(ReadError, out);
      uint8_t any = 0;
      for (uint8_t v : data)
        any |= v;
      if (!any)
        return fail(ReadError, out);
      if (wire.crc8(data, 8) != data[8])
        return fail(DataCrc, out);
      int16_t raw = int16_t(uint16_t(data[0]) | (uint16_t(data[1]) << 8));
      const unsigned ignored = 3 - ((data[4] >> 5) & 3);
      raw &= ~((1 << ignored) - 1);
      const float value = raw / 16.f;
      if (value < -55 || value > 125)
        return fail(Range, out);
      if (value == 85 && !confirm85)
        return fail(PowerUp, out);
      confirm85 = false;
      state = Ready;
      out.set(value, now);
      return;
    }
    if (state != Starting && !due(now, since, state == Ready ? 60000 : 5000))
      return;
    since = now;
    if (!known) {
      // pinMode(INPUT) in begin() programs the ESP8266 RTC mux for GPIO16.
      wire.begin(pin);
      if (!idleHigh())
        return fail(LineLow, out);
      if (!wire.reset())
        return fail(NoPresence, out);
      wire.reset_search();
      if (!wire.search(address))
        return fail(NoAddress, out);
      if (!sensor.validAddress(address))
        return fail(RomCrc, out);
      if (address[0] != 0x28)
        return fail(Family, out);
      parasite = sensor.readPowerSupply(address);
      known = true;
    }
    if (!wire.reset())
      return fail(NoPresence, out);
    wire.select(address);
    wire.write(0x44, parasite); // Convert T, hold high only for parasite power.
    state = Converting;
  }
};
