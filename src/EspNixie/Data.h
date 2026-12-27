#pragma once
#include "Settings.h"
#include "Display.h"
#include <stdlib.h>

inline bool validTime(int64_t epoch) { return epoch >= 1609459200; }
inline bool due(uint32_t now, uint32_t start, uint32_t interval) { return now - start >= interval; }

// "wall" is a calendar reading encoded as if it were UTC. Try the offsets
// on both sides of a DST transition. Reject gaps and prefer the earlier fold.
template <class Offset> uint32_t wallToUtc(uint32_t wall, Offset offset) {
  if (!validTime(wall) || wall > 4102444799U)
    return 0;
  for (int side : {-86400, 86400}) {
    int delta = offset(wall + side);
    int64_t epoch = int64_t(wall) - delta * 60;
    if (validTime(epoch) && epoch <= 4102444799LL && offset(uint32_t(epoch)) == delta)
      return uint32_t(epoch);
  }
  return 0;
}

struct Reading {
  float value = 0;
  uint32_t received = 0, lag = 0, measured = 0;
  bool valid = false;
  uint32_t age(uint32_t now) const { return lag + (now - received) / 1000; }
  void set(float v, uint32_t now, uint32_t secondsOld = 0, uint32_t at = 0) {
    value = v;
    received = now;
    lag = secondsOld;
    measured = at;
    valid = true;
  }
  bool fresh(uint32_t now, uint32_t ttl) const { return valid && age(now) < ttl; }
  void expire(uint32_t now, uint32_t ttl) {
    if (!fresh(now, ttl))
      valid = false;
  }
};

inline tubes::Frame readingFrame(const Settings &settings, int source, float value) {
  if (source < 1 || source > channels)
    return {};
  if (source <= 4)
    return tubes::number(value, source == 2 ? 0 : 1, true);
  const auto &feed = settings.feeds[source - 5];
  // Match the final JSON key so e.g. room.temperature lines up with Narodmon and DS18B20.
  const char *dot = strrchr(feed.field, '.');
  const bool temperature = !strcmp(dot ? dot + 1 : feed.field, "temperature");
  return tubes::number(value, feed.decimals, temperature);
}

// Diagnostic copy only. Always keep feeding the streaming parser past capacity.
struct ResponsePreview {
  static constexpr size_t capacity = 16384;
  // MMU 3216 dedicates one unmanaged bank to us. ESP8266 requires aligned
  // 32-bit IRAM accesses, including for the last, potentially partial word.
#ifdef ESP8266
#if !defined(MMU_SEC_HEAP) || defined(MMU_IRAM_HEAP) || MMU_IRAM_SIZE != 0x8000
#error "Select mmu=3216 (16KB cache + 32KB IRAM + 16KB unshared) as in scripts/build.sh"
#endif
  static_assert(capacity == MMU_SEC_HEAP_SIZE, "Unexpected MMU layout");
  volatile uint32_t *const words = reinterpret_cast<volatile uint32_t *>(MMU_SEC_HEAP);
#else
  volatile uint32_t words[capacity / 4]{};
#endif
  size_t used = 0;
  bool truncated = false, hidden = false;
  void reset() {
    used = 0;
    truncated = hidden = false;
  }
  void append(uint8_t c) {
    if (used == capacity) {
      truncated = true;
      return;
    }
    const size_t index = used / 4;
    const unsigned shift = 8 * (used % 4);
    words[index] = (shift ? words[index] : 0U) | (uint32_t(c) << shift);
    ++used;
  }
  uint8_t byteAt(size_t pos) const { return uint8_t(words[pos / 4] >> (8 * (pos % 4))); }
  size_t copy(char *out, size_t offset, size_t length) const {
    size_t i = 0;
    while (i < length && offset < used)
      out[i++] = char(byteAt(offset++));
    return i;
  }
  void finish(const char *secret, bool incomplete) {
    truncated |= incomplete;
    const size_t n = strlen(secret);
    if (!n)
      return;
    for (size_t i = 0; i < used; i++) {
      size_t j = 0;
      while (j < n && i + j < used && byteAt(i + j) == uint8_t(secret[j]))
        j++;
      if (j == n || (truncated && i + j == used && j >= 4)) {
        used = 0;
        hidden = true;
        break;
      }
    }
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
struct MqttSample {
  float value = 0;
  uint32_t at = 0;
  // Zigbee2MQTT sends last_seen in milliseconds when last_seen=epoch.
  static uint32_t stamp(JsonVariantConst field) {
    uint64_t t = field.as<uint64_t>();
    if (t >= 1609459200000ULL)
      t /= 1000;
    return t >= 1609459200 && t <= 4102444799U ? uint32_t(t) : 0;
  }
  bool parse(const char *text, const Feed &feed) {
    at = 0;
    if (!*feed.field)
      return parseNumber(text, value) && tubes::fits(value, feed.decimals);
    JsonDocument d;
    if (deserializeJson(d, text, DeserializationOption::NestingLimit(6)))
      return false;
    at = stamp(d["timestamp"]);
    if (!at)
      at = stamp(d["last_seen"]);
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
    return jsonNumber(field, value) && tubes::fits(value, feed.decimals);
  }
  // Replaying the same retained message must not renew its lifetime.
  bool deliver(Reading &r, const Feed &feed, uint32_t now, uint32_t epoch) const {
    if (at && (!validTime(epoch) || at > epoch + 60))
      return false;
    const uint32_t age = at && epoch > at ? epoch - at : 0;
    const uint32_t measured = validTime(epoch) ? epoch - age : 0;
    if (r.measured > measured && r.measured <= epoch)
      return false;
    // Keep the most recent expired packet in RAM for diagnostics and TTL edits.
    // It must never displace a still-current measurement.
    if (age >= feed.ttl && r.fresh(now, feed.ttl))
      return false;
    r.set(value, now, age, measured);
    r.valid = age < feed.ttl;
    return r.valid;
  }
  static void applyLifetime(Reading &r, uint32_t ttl, uint32_t now, uint32_t epoch) {
    if (r.valid) {
      r.expire(now, ttl);
      return;
    }
    // Both clocks must agree that a cached reading is fresh. This also guards
    // against a backwards wall-clock adjustment and a full millis() rollover.
    if (!validTime(r.measured) || epoch < r.measured)
      return;
    const uint32_t age = r.age(now), elapsed = epoch - r.measured;
    if (elapsed < ttl && age < ttl) {
      if (elapsed > age)
        r.lag += elapsed - age;
      r.valid = true;
    }
  }
};

// A retained message can reach the subscription before the first NTP reply.
// Keep it out of the display and pressure history until its age is known.
struct MqttInbox {
  MqttSample pending;
  bool receive(const MqttSample &s, Reading &r, const Feed &feed, uint32_t now, uint32_t epoch) {
    if (s.at && !validTime(epoch)) {
      if (s.at >= pending.at)
        pending = s;
      return false;
    }
    if (!s.deliver(r, feed, now, epoch))
      return false;
    if (!s.at || s.at >= pending.at)
      pending = {};
    return true;
  }
  bool sync(Reading &r, const Feed &feed, uint32_t now, uint32_t epoch) {
    if (!validTime(epoch))
      return false;
    if (r.valid && !r.measured)
      r.measured = epoch - r.age(now);
    if (!pending.at)
      return false;
    const bool fresh = pending.deliver(r, feed, now, epoch);
    pending = {};
    return fresh;
  }
};

// Filter stations at the API before the public station limit is applied.
// Other readings on the returned stations are still useful.
inline void weatherTypes(JsonArray types, uint8_t requiredSensor) {
  if (requiredSensor != AnyWeatherSensor)
    types.add(requiredSensor);
  else
    for (int type = RequireTemperature; type <= RequirePressure; ++type)
      types.add(type);
}

constexpr uint32_t weatherTtl[3] = {1800, 600, 3600};
struct Station {
  uint32_t id = 0;
  float lat = NAN, lon = NAN, distance = 0;
  char name[37]{};
  Reading values[3];
};
struct Weather {
  static constexpr int aggregate = -2;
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
    if (type == 0 && !s.pin[0] && s.temperatureMode != Nearest) {
      int32_t total = 0;
      int used = 0;
      int16_t high = INT16_MIN;
      uint16_t lag = 0;
      for (int i = 0; i < sampleCount; ++i) {
        const auto &v = samples[i];
        if ((now - received) / 1000 + v.lag >= weatherTtl[0])
          continue;
        ++used;
        total += v.tenths;
        if (v.tenths > high)
          high = v.tenths;
        if (v.lag > lag)
          lag = v.lag;
        if (best < 0 || v.tenths < samples[best].tenths) {
          second = best;
          best = i;
        } else if (second < 0 || v.tenths < samples[second].tenths)
          second = i;
      }
      if (used && s.temperatureMode >= Mean) {
        if (s.temperatureMode == TrimmedMean && used >= 3) {
          total -= samples[best].tenths + high;
          used -= 2;
        }
        if (result)
          result->set(roundf(float(total) / used) / 10.f, received, lag);
        return aggregate;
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
    st.lon = obj["lng"] | (obj["lon"] | NAN);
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
        target.set(v, now, lag, measured);
    }
    ++count;
    return true;
  }
};

// A successful temperature query can omit all barometers. Retain one pressure
// with its original measurement age, independently of the primary station list.
struct PressureCache {
  Reading reading;
  uint32_t station = 0;
  bool separate = false;

  bool usable(const Settings &s, uint32_t now) const {
    return s.weather && (!s.pin[2] || s.pin[2] == station) && reading.fresh(now, weatherTtl[2]);
  }
  void remember(const Weather &response, const Settings &s, uint32_t now, bool lookup) {
    int index = response.pick(2, s, now);
    if (index < 0)
      return;
    const auto &st = response.list[index];
    if (station == st.id && usable(s, now) && reading.age(now) < st.values[2].age(now))
      return;
    reading = st.values[2];
    station = st.id;
    separate = lookup;
  }
  bool shouldSearch(const Weather &primary, const Settings &s, uint32_t now, bool previousLookup) const {
    // Spend a normal poll slot. Always return to the primary filter next time.
    if (!s.weather || previousLookup || !primary.count || s.requiredSensor == RequirePressure ||
        primary.pick(2, s, now) >= 0 || (usable(s, now) && reading.age(now) < 900))
      return false;
    const Sequence &seq = s.sequences[s.active];
    for (int i = 0; i < seq.count; ++i)
      if (seq.steps[i].enabled && seq.steps[i].source == 3)
        return true;
    return false;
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
