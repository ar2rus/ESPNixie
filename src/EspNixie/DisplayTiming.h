#pragma once
#include "Settings.h"

// WS2812 has no acknowledgement. Repeat transitions once, then refresh
// occasionally so a missed update cannot leave a stale colour indefinitely.
struct StripRefresh {
  uint32_t sent = 0;
  bool repeat = false;
  bool ready(uint32_t now, bool changed) {
    if (!changed && now - sent < (repeat ? 100u : 1000u))
      return false;
    sent = now;
    repeat = changed;
    return true;
  }
};

struct GradientTiming {
  uint32_t started = 0, longest = 0;
  bool active = false;
  void update(uint32_t now, bool automaticGradient) {
    if (!active && automaticGradient)
      started = now;
    if (active && !automaticGradient && now - started > longest)
      longest = now - started;
    active = automaticGradient;
  }
};

// Only the clock has frames queued in the display ISR during HTTPS.
// Prefer it to holding a reading or its gradient through a slow response.
// Profiles without a clock and unusually long steps must still get data.
inline bool pollOnStep(const Sequence &seq, int cursor, uint32_t elapsed) {
  if (cursor < 0)
    return true; // No eligible screen yet. Fetch the first readings.
  if (elapsed < 100)
    return false; // Let the ISR adopt the new frame before starting HTTPS.
  if (!seq.steps[cursor].source || elapsed >= 30000)
    return true;
  for (int i = 0; i < seq.count; ++i)
    if (seq.steps[i].enabled && !seq.steps[i].source)
      return false;
  return true;
}
