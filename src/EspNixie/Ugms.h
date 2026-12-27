#pragma once
#include "Data.h"

// Privolzhskoye UGMS, Samara. The two stations report *station* pressure in Pa.
// Keys 30 and 85 are sea-level pressure and must never enter this calculation.
namespace ugms {
constexpr uint32_t ttl = 90 * 60;
constexpr uint8_t ids[] = {54, 45};
inline bool enabled(int i, uint8_t mode) { return mode == 1 || mode == i + 2; }

// Only parse point_at (UTC). Local timestamps from this API also end in 'Z'.
// created_at changes even on re-publication of an old observation.
inline uint32_t utcStamp(const char *s) {
  if (!s || strlen(s) != 20)
    return 0;
  const char *shape = "0000-00-00T00:00:00Z";
  for (int i = 0; i < 20; ++i)
    if (shape[i] == '0' ? (s[i] < '0' || s[i] > '9') : s[i] != shape[i])
      return 0;
  auto pair = [s](int offset) { return 10 * (s[offset] - '0') + s[offset + 1] - '0'; };
  int y = pair(2), m = pair(5), d = pair(8), h = pair(11), min = pair(14), sec = pair(17);
  if (pair(0) != 20 || y < 21 || m < 1 || m > 12 || h > 23 || min > 59 || sec > 59)
    return 0;
  const uint16_t start[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365};
  bool leap = y % 4 == 0;
  if (d < 1 || d > start[m] - start[m - 1] + (m == 2 && leap))
    return 0;
  uint32_t days = 10957 + y * 365 + (y + 3) / 4 + start[m - 1] + (m > 2 && leap) + d - 1;
  return days * 86400U + h * 3600 + min * 60 + sec;
}
inline float corrected(float pa, float kelvin, int station, int height) {
  float delta = height - (station == 0 ? 136 : 37);
  float mm = pa * 0.0075006168f * expf(-9.80665f * delta / (287.05f * kelvin));
  return roundf(mm * 10) / 10;
}
struct Sample {
  uint32_t stamp = 0;
  float raw = 0;
};
struct Snapshot {
  Sample data[3];
  // Both hourly and automatic measurements may be present, in arbitrary order.
  bool decode(JsonObjectConst fields, uint32_t epoch) {
    const char *keys[] = {"88", "87", "84", "18", "28"};
    const uint8_t types[] = {0, 1, 2, 0, 2};
    bool found = false;
    for (int i = 0; i < 5; ++i) {
      auto row = fields[keys[i]];
      int t = types[i];
      uint32_t stamp = utcStamp(row["point_at"] | "");
      float v;
      if (!stamp || stamp > epoch || epoch - stamp >= ttl || stamp <= data[t].stamp ||
          !jsonNumber(row["value"], v))
        continue;
      if ((t == 0 && (v < 183 || v > 333)) || (t == 1 && (v < 0 || v > 100)) ||
          (t == 2 && (v < 80000 || v > 110000)))
        continue;
      data[t] = {stamp, v};
      found = true;
    }
    return found;
  }
  template <class Reader> int parse(Reader &input, int station, uint32_t epoch) {
    // Streaming filter: keep at most five pairs of timestamp and value.
    const char *key = station == 0 ? "54" : "45";
    JsonDocument filter, doc;
    auto st = filter["data"]["station"][key].to<JsonObject>();
    st["number"] = true;
    auto fields = st["data_last"].to<JsonObject>();
    for (const char *id : {"18", "28", "84", "87", "88"}) {
      auto sample = fields[id].to<JsonObject>();
      sample["point_at"] = true;
      sample["value"] = true;
    }
    if (filter.overflowed() ||
        deserializeJson(doc, input, DeserializationOption::Filter(filter),
                        DeserializationOption::NestingLimit(9)) ||
        doc.overflowed())
      return -1;
    auto result = doc["data"]["station"][key].as<JsonObjectConst>();
    if ((result["number"] | 0) != (station == 0 ? 28900 : 28911))
      return -2;
    return decode(result["data_last"], epoch) ? 0 : -3;
  }
};
struct Site {
  Snapshot saved;
  Reading readings[3];
  uint32_t started = 0, duration = 0, bytes = 0, peak = 0, late = 0;
  int http = 0, error = 0;
  bool polled = false;
  void pressureAt(int i, int height) {
    if (!readings[2].valid)
      return;
    float kelvin = readings[0].valid ? saved.data[0].raw : 288.15f;
    readings[2].value = corrected(saved.data[2].raw, kelvin, i, height);
  }
  void merge(const Snapshot &next, int i, int height, uint32_t now, uint32_t epoch) {
    for (int t = 0; t < 3; ++t) {
      auto sample = next.data[t];
      if (sample.stamp <= saved.data[t].stamp || sample.stamp > epoch || epoch - sample.stamp >= ttl)
        continue;
      saved.data[t] = sample;
      float v = sample.raw;
      if (!t)
        v = roundf((v - 273.15f) * 10) / 10;
      readings[t].set(v, now, epoch - sample.stamp);
    }
    pressureAt(i, height);
  }
  void expire(uint32_t now, uint32_t epoch) {
    for (int t = 0; t < 3; ++t) {
      auto &r = readings[t];
      r.expire(now, ttl);
      // Also handle a manual/NTP clock step, including a future high-water mark.
      if (validTime(epoch) && saved.data[t].stamp > epoch) {
        saved.data[t] = {};
        r.valid = false;
      } else if (epoch - saved.data[t].stamp >= ttl)
        r.valid = false;
    }
  }
};
struct Stations {
  Site sites[2];
  int pick(int t, uint8_t mode, uint32_t now) const {
    int best = -1;
    for (int i = 0; i < 2; i++)
      if (enabled(i, mode) && sites[i].readings[t].fresh(now, ttl) &&
          (best < 0 || sites[i].saved.data[t].stamp > sites[best].saved.data[t].stamp))
        best = i;
    return best;
  }
  int pending(const Settings &s, uint32_t now) const {
    for (int i = 0; i < 2; i++) {
      const auto &site = sites[i];
      uint32_t interval = s.ugmsPoll * 60000UL;
      if (site.http == 429 && interval < 900000UL)
        interval = 900000UL;
      if (enabled(i, s.ugmsMode) && (!site.polled || due(now, site.started, interval)))
        return i;
    }
    return -1;
  }
};
} // namespace ugms
