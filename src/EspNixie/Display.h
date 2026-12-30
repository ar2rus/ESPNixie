#pragma once
#include <stdint.h>
#include <math.h>

namespace tubes {
struct Frame {
  uint16_t slot[3]{};
};
constexpr uint8_t on = 0x80, dot = 0x40;

// Same PCB and wire order as the original: units first, then tens, etc.
// The two decoder groups are strobed together, across three anode pairs.
inline uint8_t encode(uint8_t d, uint8_t slot, bool high) {
  if (!(d & on))
    return 0;
  static const uint8_t anodeH[] = {64, 32, 1}, anodeL[] = {1, 2, 4};
  uint8_t bcd = (d & 1 ? 16 : 0) | (d & 2 ? 4 : 0) | (d & 4 ? 2 : 0) | (d & 8 ? 8 : 0);
  return high ? (anodeH[slot] | bcd | (d & dot ? 128 : 0)) : (anodeL[slot] | (bcd << 3) | (d & dot ? 8 : 0));
}

inline Frame digits(uint32_t value, uint8_t width, uint8_t offset = 0, uint8_t points = 0) {
  Frame frame;
  uint8_t d[6]{};
  for (uint8_t i = offset; i < 6 && (width || value); i++) {
    d[i] = on | (value % 10) | ((points & (1u << i)) ? dot : 0);
    value /= 10;
    if (width)
      --width;
  }
  for (uint8_t i = 0; i < 3; i++)
    frame.slot[i] = encode(d[i], i, true) | (uint16_t(encode(d[i + 3], i, false)) << 8);
  return frame;
}

inline uint8_t occupied(const Frame &f) {
  uint8_t mask = 0;
  for (unsigned i = 0; i < 3; i++) {
    if (f.slot[i] & 0x00ff)
      mask |= 1u << i;
    if (f.slot[i] & 0xff00)
      mask |= 1u << (i + 3);
  }
  return mask;
}

inline bool fits(float value, unsigned decimals) {
  return decimals <= 3 && isfinite(value) &&
         fabsf(value) * (decimals == 0   ? 1
                         : decimals == 1 ? 10
                         : decimals == 2 ? 100
                                         : 1000) <
             999999.5f;
}

inline Frame number(float value, uint8_t decimals, bool weather = false) {
  if (!fits(value, decimals))
    return {};
  const unsigned scale[] = {1, 10, 100, 1000};
  uint32_t v = lroundf(fabsf(value) * scale[decimals]);
  uint8_t offset = weather && decimals <= 2 ? 2 - decimals : 0;
  if (v >= 10000u * scale[decimals])
    offset = 0;
  return digits(v, decimals + 1, offset, decimals ? 1u << (offset + decimals) : 0);
}
void begin();
struct Snapshot {
  Frame frame;
  int8_t screen = -1;
  uint8_t negative = 0;
};
inline uint8_t decode(const Frame &f, char (&text)[7]) {
  uint8_t points = 0;
  for (unsigned i = 0; i < 6; ++i) {
    uint8_t raw = f.slot[i % 3] >> (i < 3 ? 0 : 8);
    bool point = raw & (i < 3 ? 128 : 8);
    if (point)
      points |= 1u << (5 - i);
    text[5 - i] = ' ';
    for (unsigned n = 0; raw && n < 10; ++n)
      if (raw == encode(on | n | (point ? dot : 0), i % 3, i < 3)) {
        text[5 - i] = '0' + n;
        break;
      }
  }
  text[6] = 0;
  return points;
}
Snapshot snapshot();
void show(Frame frame, int8_t screen = -1, uint8_t negative = 0);
void clock(uint32_t daySeconds, uint32_t microsRemaining, bool blink);
uint32_t peakUs();
uint32_t lateCount();
uint32_t timeoutCount();
void resetPeak();
} // namespace tubes
