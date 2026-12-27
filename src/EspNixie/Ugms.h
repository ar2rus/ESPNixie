#pragma once
#include "Data.h"

#include <stdio.h>

namespace ugms {
constexpr uint32_t ttl = 90 * 60;
struct Reference {
  int id, wmo, height;
};
// Surveyed reference elevations. Other stations supply matched sea-level
// pressure, so adding a station does not require adding a firmware entry.
inline const Reference *reference(int id) {
  static const Reference known[] = {{54, 28900, 136}, {45, 28911, 37}};
  for (const auto &item : known)
    if (item.id == id)
      return &item;
  return nullptr;
}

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
inline float corrected(float pa, float kelvin, int elevation, int height) {
  float delta = height - elevation;
  float mm = pa * 0.0075006168f * expf(-9.80665f * delta / (287.05f * kelvin));
  return roundf(mm * 10) / 10;
}
struct Sample {
  uint32_t stamp = 0;
  float raw = 0;
};
struct Snapshot {
  Sample data[3];
  float sea = 0;
  // Both hourly and automatic measurements may be present, in arbitrary order.
  bool decode(JsonObjectConst fields, uint32_t epoch, uint32_t lifetime) {
    const char *keys[] = {"88", "87", "84", "18", "28"};
    const uint8_t types[] = {0, 1, 2, 0, 2};
    bool found = false;
    for (int i = 0; i < 5; ++i) {
      auto row = fields[keys[i]];
      int t = types[i];
      uint32_t stamp = utcStamp(row["point_at"] | "");
      float v;
      if (!stamp || stamp > epoch || epoch - stamp >= lifetime || stamp <= data[t].stamp ||
          !jsonNumber(row["value"], v))
        continue;
      if ((t == 0 && (v < 183 || v > 333)) || (t == 1 && (v < 0 || v > 100)) ||
          (t == 2 && (v < 80000 || v > 110000)))
        continue;
      data[t] = {stamp, v};
      if (t == 2) {
        auto other = fields[i == 2 ? "85" : "30"];
        float p;
        sea = utcStamp(other["point_at"] | "") == stamp && jsonNumber(other["value"], p) && p >= 85000 &&
                      p <= 110000
                  ? p
                  : 0;
      }
      found = true;
    }
    return found;
  }
  template <class Reader> int parse(Reader &input, int station, uint32_t epoch, uint32_t lifetime = ttl) {
    // Streaming filter: keep at most seven pairs of timestamp and value.
    char key[12];
    snprintf(key, sizeof key, "%d", station);
    JsonDocument filter, doc;
    auto st = filter["data"]["station"][key].to<JsonObject>();
    st["id"] = true;
    st["number"] = true;
    auto fields = st["data_last"].to<JsonObject>();
    for (const char *id : {"18", "28", "84", "87", "88", "30", "85"}) {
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
    const auto *ref = reference(station);
    if ((result["id"] | 0) != station || (ref && (result["number"] | 0) != ref->wmo))
      return -2;
    return decode(result["data_last"], epoch, lifetime) ? 0 : -3;
  }
};
struct Site {
  int16_t id = 0;
  Snapshot saved;
  Reading readings[3];
  uint32_t started = 0, duration = 0, bytes = 0, peak = 0, late = 0;
  int http = 0, error = 0;
  bool polled = false;
  void pressureAt(int height) {
    if (!readings[2].valid)
      return;
    float kelvin = readings[0].valid ? saved.data[0].raw : 288.15f;
    if (auto ref = reference(id))
      readings[2].value = corrected(saved.data[2].raw, kelvin, ref->height, height);
    else if (saved.sea)
      readings[2].value = corrected(saved.sea, kelvin, 0, height);
    else
      readings[2].value = roundf(saved.data[2].raw * 0.075006168f) / 10;
  }
  void merge(const Snapshot &next, int height, uint32_t now, uint32_t epoch, uint32_t lifetime = ttl) {
    for (int t = 0; t < 3; ++t) {
      auto sample = next.data[t];
      if (sample.stamp <= saved.data[t].stamp || sample.stamp > epoch || epoch - sample.stamp >= lifetime)
        continue;
      saved.data[t] = sample;
      if (t == 2)
        saved.sea = next.sea;
      float v = sample.raw;
      if (!t)
        v = roundf((v - 273.15f) * 10) / 10;
      readings[t].set(v, now, epoch - sample.stamp, sample.stamp);
    }
    pressureAt(height);
  }
  void expire(uint32_t now, uint32_t epoch, uint32_t lifetime = ttl) {
    for (int t = 0; t < 3; ++t) {
      auto &r = readings[t];
      r.expire(now, lifetime);
      // Also handle a manual/NTP clock step, including a future high-water mark.
      if (validTime(epoch) && saved.data[t].stamp > epoch) {
        saved.data[t] = {};
        r.valid = false;
      } else if (epoch - saved.data[t].stamp >= lifetime)
        r.valid = false;
    }
  }
};
struct Stations {
  Site sites[WeatherOrder::maxSites];
  int index(int id) const {
    for (int i = 0; i < WeatherOrder::maxSites; ++i)
      if (sites[i].id == id)
        return i;
    return -1;
  }
  void configure(const Settings &s) {
    for (auto &site : sites)
      if (site.id && !s.order.has(site.id))
        site = {};
    for (int id : s.order.ids) {
      if (id <= 0)
        continue;
      int i = index(id);
      if (i < 0)
        i = index(0);
      if (i >= 0) {
        sites[i].id = id;
        sites[i].pressureAt(s.ugmsHeight);
      }
    }
  }
  int pending(const Settings &s, uint32_t now, bool narodmonDue = false) const {
    for (int id : s.order.ids) {
      if (id == WeatherOrder::narodmon && narodmonDue)
        break;
      if (id <= 0)
        continue;
      int i = index(id);
      if (i < 0)
        continue;
      const auto &site = sites[i];
      uint32_t interval = s.ugmsPoll * 60000UL;
      if (site.http == 429 && interval < 900000UL)
        interval = 900000UL;
      if (!site.polled || due(now, site.started, interval))
        return i;
    }
    return -1;
  }
};
} // namespace ugms
