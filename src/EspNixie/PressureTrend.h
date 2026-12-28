#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

struct PressureChange {
  // Magnitudes in tenths of mmHg. Keep the scale with the computed signal
  // so a settings change never reinterprets an old window while rendering.
  struct Scale {
    uint8_t onset, full;
  };
  static constexpr Scale scaleFor(unsigned hours) {
    return hours == 12 ? Scale{17, 70} : hours == 6 ? Scale{9, 38} : Scale{5, 20};
  }

  // Net change is independent of the current direction. A V-shaped
  // curve can have a net change of zero and a positive final slope.
  int16_t tenths = 0, signal = 0;
  uint16_t minutes = 0;
  uint8_t points = 0;
  enum Shape : uint8_t { Waiting, Flat, Rising, Falling, TurnUp, TurnDown, Level } shape = Waiting;
  Scale scale = scaleFor(3);
  bool visible() const { return abs(int(signal)) >= scale.onset; }

  void direction(int slope, bool turn) {
    signal = abs(slope) >= scale.onset ? slope : 0;
    if (!signal)
      shape = Flat;
    else if (turn)
      shape = signal > 0 ? TurnUp : TurnDown;
    else
      shape = signal > 0 ? Rising : Falling;
  }

  // LED 0 is the leftmost tube. Blend 40% at onset, then ramp to 100%.
  uint32_t color(uint32_t background, unsigned led) const {
    if (!visible())
      return background;
    const unsigned magnitude = abs(int(signal));
    const unsigned range = scale.full - scale.onset;
    const unsigned strength = magnitude >= scale.full
                                  ? 100
                                  : 40 + ((magnitude - scale.onset) * 60 + range / 2) / range;
    const unsigned weight = (signal > 0 ? led + 1 : 6 - led) * strength;
    const uint32_t target = signal > 0 ? 0x10ff42 : 0xff1608;
    auto mix = [&](unsigned shift) {
      unsigned a = (background >> shift) & 255, b = (target >> shift) & 255;
      return ((a * (600 - weight) + b * weight + 300) / 600) << shift;
    };
    return mix(16) | mix(8) | mix(0);
  }
};

// UTC measurements, not civil-hour averages or height-corrected values.
// 74 slots fit in the 256 RTC bytes between eboot and the boot marker.
struct PressureHistory {
  static constexpr unsigned slots = 74, sources = 6;
  static constexpr unsigned narodmon = 4, mqtt = 5;
  static constexpr uint16_t format = 0x4202;
  uint32_t latest = 0, keys[sources]{};
  uint16_t amount[slots]{}; // hundredths of mmHg above 300
  uint8_t mark[slots]{};    // upper nibble = source + 1, lower = minute within bin
  uint16_t version = format;
  uint32_t checksum = 0;

  template <class Digest> uint32_t digest(Digest crc) const {
    return crc(this, offsetof(PressureHistory, checksum));
  }
  template <class Digest> bool restore(Digest crc) {
    if (version == format && checksum == digest(crc))
      return true;
    *this = {};
    return false;
  }

  // Compare slopes fitted to all readings, the first two thirds, and the
  // final third. x = minutes before current, y = current minus past pressure.
  struct Fit {
    float x = 0, y = 0, xx = 0, xy = 0;
    int n = 0, first = 0, last = 0;
    void add(int t, int d) {
      if (!n++)
        first = t;
      last = t;
      x += t;
      y += d;
      xx += t * t;
      xy += t * d;
    }
    float change() const {
      if (n < 2 || last - first < 20)
        return 0;
      return (xy * n - x * y) * (last - first) / ((xx * n - x * x) * 10);
    }
  };

  PressureChange analyze(unsigned channel, uint32_t minute, int current, unsigned hours) const {
    PressureChange out;
    if (hours != 3 && hours != 6 && hours != 12)
      return out;
    out.scale = PressureChange::scaleFor(hours);
    Fit total, early, recent;
    total.add(0, 0);
    recent.add(0, 0);
    const int window = hours * 60, split = window / 3;
    int gap = 0, difference = 0;
    for (unsigned k = 1; k <= hours * 6 + 1; ++k) {
      const auto bin = minute / 10 - k, i = bin % slots;
      if (latest - bin >= slots || unsigned(mark[i] >> 4) != channel + 1)
        continue;
      const int t = int(minute - bin * 10) - (mark[i] & 15);
      if (t > window + 10 || (t > window && total.last >= window - 9))
        break;
      if (t - total.last > gap)
        gap = t - total.last;
      difference = current - amount[i];
      total.add(t, difference);
      if (t >= split - 5)
        early.add(t, difference);
      if (t <= split + 5)
        recent.add(t, difference);
    }
    out.points = total.n;
    out.minutes = total.last;
    if (total.last < window - 10 || gap > 75 || total.n < 4)
      return out;
    out.tenths = (difference + (difference < 0 ? -5 : 5)) / 10;
    const float firstDelta = early.change(), lastDelta = recent.change();
    const int overall = lroundf(total.change()), start = lroundf(firstDelta), end = lroundf(lastDelta);
    // Test a plateau before rounding. A uniform 0.7 mm change splits into
    // 0.467 and 0.233 mm, which would otherwise look like 0.5 followed by 0.2.
    constexpr int movement = 5, steady = 2;
    const bool turn = (start >= movement && end <= -movement) || (start <= -movement && end >= movement);
    if (turn) {
      out.direction(end, true);
    } else if (fabsf(firstDelta) >= movement && fabsf(lastDelta) <= steady && recent.last >= split - 15) {
      out.shape = PressureChange::Level;
    } else {
      const int slope = abs(end) >= movement && abs(start) < movement ? end : overall;
      const bool aligned = (slope > 0 && difference > 0) || (slope < 0 && difference < 0);
      out.direction(aligned ? slope : 0, false);
    }
    return out;
  }

  // One sample per ten-minute interval. Overlapping sources never share a
  // series. On slot reuse forget only the replaced station or MQTT channel.
  bool observe(uint32_t now, uint32_t at, unsigned channel, uint32_t id, float mm, unsigned hours,
               PressureChange &change) {
    change = {};
    if (channel >= sources || at < 1609459200 || at > now || !(mm >= 300 && mm <= 850))
      return false;
    const uint32_t minute = at / 60, bin = minute / 10;
    bool dirty = false;
    if (latest > now / 600 || (bin > latest && bin - latest >= slots)) {
      *this = {};
      dirty = true;
    }
    if (bin > latest) {
      if (latest)
        for (auto k = latest + 1; k <= bin; ++k)
          mark[k % slots] = 0;
      latest = bin;
      dirty = true;
    }
    if (latest - bin >= slots)
      return dirty;
    if (keys[channel] != id) {
      for (auto &tag : mark)
        if (unsigned(tag >> 4) == channel + 1)
          tag = 0;
      keys[channel] = id;
      dirty = true;
    }
    const auto i = bin % slots;
    const uint16_t value = lroundf((mm - 300) * 100);
    const uint8_t tag = ((channel + 1) << 4) | (minute % 10);
    if (!mark[i] || (mark[i] & 15u) < minute % 10 || (tag == mark[i] && value != amount[i])) {
      mark[i] = tag;
      amount[i] = value;
      dirty = true;
    }
    change = analyze(channel, minute, value, hours);
    return dirty;
  }
};
static_assert(sizeof(PressureHistory) == 256, "Unexpected pressure RTC layout");
