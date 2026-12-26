#pragma once
#include "Settings.h"
#include "Display.h"
#include <stdlib.h>

inline bool validTime(int64_t epoch) { return epoch >= 1609459200; }
inline bool due(uint32_t now, uint32_t start, uint32_t interval) { return now - start >= interval; }

struct Reading {
  float value = 0;
  uint32_t received = 0, lag = 0;
  bool valid = false;
  uint32_t age(uint32_t now) const { return lag + (now - received) / 1000; }
  void set(float v, uint32_t now, uint32_t secondsOld = 0) {
    value = v;
    received = now;
    lag = secondsOld;
    valid = true;
  }
  bool fresh(uint32_t now, uint32_t ttl) const { return valid && age(now) < ttl; }
  void expire(uint32_t now, uint32_t ttl) {
    if (!fresh(now, ttl))
      valid = false;
  }
};

struct Packet {
  char data[513]{};
  size_t used = 0;
  bool append(const char *part, size_t n, size_t offset, size_t total) {
    if (!offset)
      used = 0;
    if (!total || total >= sizeof(data) || offset != used || n > total - offset || memchr(part, 0, n)) {
      used = sizeof(data);
      return false;
    }
    memcpy(data + offset, part, n);
    used += n;
    if (used != total)
      return false;
    data[used] = 0;
    return true;
  }
};
inline bool parseNumber(const char *s, float &v) {
  if (!s || !*s || strspn(s, "0123456789-+.eE \t\r\n") != strlen(s))
    return false;
  char *end = nullptr;
  v = strtof(s, &end);
  if (end == s || !isfinite(v))
    return false;
  return !end[strspn(end, " \t\r\n")];
}
inline bool jsonNumber(JsonVariantConst v, float &out) {
  if (v.is<const char *>())
    return parseNumber(v.as<const char *>(), out);
  if (!v.is<float>())
    return false;
  out = v.as<float>();
  return isfinite(out);
}
inline bool extract(const char *text, const Feed &feed, float &v, uint32_t epoch, uint32_t &lag) {
  lag = 0;
  if (!*feed.field)
    return parseNumber(text, v) && tubes::fits(v, feed.decimals);
  JsonDocument d;
  if (deserializeJson(d, text, DeserializationOption::NestingLimit(6)))
    return false;
  if (d["timestamp"].is<uint32_t>() && validTime(epoch)) {
    uint32_t sent = d["timestamp"];
    if (validTime(sent) && epoch > sent)
      lag = epoch - sent;
  }
  JsonVariantConst field = d.as<JsonVariantConst>();
  char key[sizeof feed.field];
  strcpy(key, feed.field);
  for (char *p = key; p;) {
    char *dot = strchr(p, '.');
    if (dot)
      *dot++ = 0;
    if (!*p)
      return false;
    field = field[p];
    p = dot;
  }
  return lag < feed.ttl && jsonNumber(field, v) && tubes::fits(v, feed.decimals);
}

constexpr uint32_t weatherTtl[3] = {1800, 600, 3600};
struct Station {
  uint32_t id = 0;
  float lat = NAN, lon = NAN, distance = 0;
  char name[37]{};
  Reading values[3];
};
struct Weather {
  Station list[20];
  uint8_t count = 0;
  uint32_t received = 0;
  // Multiple temperature sensors can belong to the same station. Keep both
  // minima across readings rather than ranking stations by one chosen sensor.
  struct Temperature {
    int16_t tenths;
    uint16_t lag;
    uint8_t station;
  };
  Temperature samples[60]{};
  uint8_t sampleCount = 0;
  int pick(int type, const Settings &s, uint32_t now, Reading *result = nullptr) const {
    int best = -1, second = -1;
    if (type == 0 && !s.pin[0] && s.secondMin) {
      for (int i = 0; i < sampleCount; ++i) {
        const auto &v = samples[i];
        if ((now - received) / 1000 + v.lag >= weatherTtl[0])
          continue;
        if (best < 0 || v.tenths < samples[best].tenths) {
          second = best;
          best = i;
        } else if (second < 0 || v.tenths < samples[second].tenths)
          second = i;
      }
      int index = second < 0 ? best : second;
      if (index < 0)
        return -1;
      const auto &v = samples[index];
      if (result)
        result->set(v.tenths / 10.f, received, v.lag);
      return v.station;
    }
    for (int i = 0; i < count; i++) {
      const auto &st = list[i];
      if (!st.values[type].fresh(now, weatherTtl[type]))
        continue;
      if (s.pin[type] && st.id != s.pin[type])
        continue;
      if (best < 0 || st.distance < list[best].distance)
        best = i;
    }
    if (best >= 0 && result)
      *result = list[best].values[type];
    return best;
  }
  bool add(JsonObjectConst obj, uint32_t now, uint32_t epoch) {
    if (!obj || count >= 20)
      return false;
    Station &st = list[count];
    st.id = obj["id"] | 0u;
    if (!st.id || !jsonNumber(obj["distance"], st.distance) || st.distance < 0)
      return true;
    st.lat = obj["lat"] | NAN;
    st.lon = obj["lon"] | NAN;
    const char *name = obj["name"] | "";
    size_t n = strlen(name);
    if (n >= sizeof(st.name)) {
      n = sizeof(st.name) - 1;
      while (n && (name[n] & 0xc0) == 0x80)
        --n;
    }
    memcpy(st.name, name, n);
    st.name[n] = 0;
    for (JsonObjectConst sensor : obj["sensors"].as<JsonArrayConst>()) {
      int type = sensor["type"] | 0;
      float v;
      if (type < 1 || type > 3 || !jsonNumber(sensor["value"], v))
        continue;
      const char *unit = sensor["unit"] | "";
      if (type == 3 && (!strcmp(unit, "hPa") || !strcmp(unit, "гПа")))
        v *= 0.75006168f;
      if ((type == 1 && fabsf(v) > 100) || (type == 2 && (v < 0 || v > 100)) ||
          (type == 3 && (v < 300 || v > 850)))
        continue;
      uint32_t measured = sensor["time"] | 0u;
      if (!validTime(measured) || measured > epoch + 300)
        continue;
      uint32_t lag = epoch > measured ? epoch - measured : 0;
      if (lag >= weatherTtl[type - 1])
        continue;
      if (type == 1) {
        if (sampleCount >= 60)
          return false;
        samples[sampleCount++] = {int16_t(lroundf(v * 10)), uint16_t(lag), count};
      }
      auto &target = st.values[type - 1];
      if (!target.valid || lag < target.lag)
        target.set(v, now, lag);
    }
    ++count;
    return true;
  }
};

// Read one complete station at a time. Never feed HTTP headers to the JSON decoder.
// Reader must stop at EOF, a byte limit or a deadline.
template <class Reader> struct WeatherReader {
  Reader &in;
  int first = -1;
  int read() {
    if (first < 0)
      return in.read();
    int c = first;
    first = -1;
    return c;
  }
  int token() {
    int c;
    do
      c = read();
    while (c == ' ' || c == '\n' || c == '\r' || c == '\t');
    return c;
  }
  int parse(Weather &result, uint32_t now, uint32_t epoch) {
    if (token() != '{')
      return -1;
    bool found = false;
    for (int k = 0; k < 16; k++) {
      char key[40]{};
      if (token() != '"')
        return -1;
      int i = 0, c;
      while ((c = read()) != '"') {
        if (c < 32 || c == '\\' || i >= 39)
          return -1;
        key[i++] = char(c);
      }
      if (token() != ':')
        return -1;
      if (!strcmp(key, "devices")) {
        if (found || token() != '[')
          return -1;
        found = true;
        c = token();
        if (c != ']') {
          while (true) {
            if (c != '{' || result.count >= 20)
              return -1;
            first = c;
            JsonDocument d;
            if (deserializeJson(d, *this, DeserializationOption::NestingLimit(6)) ||
                !result.add(d.as<JsonObjectConst>(), now, epoch))
              return -1;
            c = token();
            if (c == ']')
              break;
            if (c != ',')
              return -1;
            c = token();
          }
        }
      } else {
        // Metadata and API errors are scalar, normally strings or integers.
        c = token();
        if (c == '"') {
          do {
            c = read();
            if (c < 0)
              return -1;
            if (c == '\\') {
              if (read() < 0)
                return -1;
              c = 0;
            }
          } while (c != '"');
        } else {
          int code = 0;
          if (c < '0' || c > '9')
            return -1;
          while (c >= '0' && c <= '9') {
            if (code < 100000000)
              code = code * 10 + c - '0';
            c = read();
          }
          if (!strcmp(key, "errno") && code)
            return code;
          first = c;
        }
      }
      c = token();
      if (c == '}') {
        result.received = now;
        return found ? 0 : -1;
      }
      if (c != ',')
        return -1;
    }
    return -1;
  }
};
