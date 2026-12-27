#pragma once
#include <ArduinoJson.h>
#include <stdint.h>
#include <stddef.h>
#include <type_traits>
#include <string.h>
#include <math.h>

constexpr int topics = 4, channels = 4 + topics, profiles = 3;
struct Feed {
  char name[33]{}, topic[97]{}, field[41]{};
  uint16_t ttl = 300;
  uint8_t decimals = 0;
};
struct Profile {
  char name[33]{};
  uint8_t legacySeconds[1 + channels]{7, 3, 0, 3, 0, 0, 0, 0, 0};
  uint32_t color = 0xffbb77, minus = 0x0000ff;
  uint8_t brightness = 40;
  bool light = false, blink = true;
};
constexpr int maxSteps = 16;
struct Step {
  uint8_t source, seconds;
  bool enabled;
};
struct Sequence {
  uint8_t count = 0;
  Step steps[maxSteps]{};
  void fromLegacy(const Profile &p) {
    *this = Sequence{};
    const auto &sec = p.legacySeconds;
    for (int id = 1; id <= channels; id++)
      if (sec[id]) {
        steps[count++] = {0, sec[0], true};
        steps[count++] = {uint8_t(id), sec[id], true};
      }
    if (!count)
      steps[count++] = {0, sec[0], true};
  }
  template <class Available> int next(int current, Available available) const {
    for (int n = 0; n < count; n++) {
      current = (current + 1) % count;
      const auto &step = steps[current];
      if (step.enabled && available(step.source))
        return current;
    }
    return -1;
  }
};
static_assert(maxSteps >= 2 * channels, "legacy sequence capacity");
enum TemperatureMode : uint8_t { Nearest, SecondMinimum, Mean, TrimmedMean };
// Narodmon sensor type IDs, with 0 for the original three-type query.
enum StationFilter : uint8_t { AnyWeatherSensor, RequireTemperature, RequireHumidity, RequirePressure };
constexpr uint32_t firstVersion = 0x45534e01, sequenceVersion = 0x45534e02, alarmVersion = 0x45534e03,
                   currentVersion = 0x45534e04;
struct Settings {
  uint32_t version = currentVersion;
  char ssid[33]{}, pass[64]{}, admin[49]{}, ota[49]{};
  char ip[16]{}, gateway[16]{}, mask[16] = "255.255.255.0", dns[16]{};
  bool dhcp = true;
  char ntp[65] = "pool.ntp.org";
  int16_t utc = 240;
  uint8_t zone = 4;
  bool weather = false;
  char key[65]{};
  float lat = 0, lon = 0;
  uint8_t radius = 10, limit = 20;
  uint16_t poll = 150;
  uint8_t temperatureMode = SecondMinimum;
  uint32_t pin[3]{};
  bool mqtt = false, controlEnabled = false, remoteReboot = false;
  char base[65]{};
  char host[65]{}, user[49]{}, password[65]{};
  uint16_t port = 1883;
  Feed feeds[topics];
  uint8_t active = 0;
  Profile modes[profiles];
  // Keep the entire v1 prefix, including the previous duration tables.
  alignas(4) Sequence sequences[profiles];
  alignas(4) bool adminEnabled = false;
  bool alarmEnabled = false;
  uint8_t alarmHour = 7, alarmMinute = 0;
  // The v3 checksum used to start here. Keep the v3 prefix byte-for-byte.
  uint8_t requiredSensor = RequireTemperature;
  // Reserved (zeroed) in the first v4 firmware. Keep the v4 CRC and OTA rollback compatible.
  uint8_t ugmsMode = 0, ugmsHeight = 0, ugmsPoll = 10;
  uint32_t checksum = 0;
  void importDurations() {
    for (int i = 0; i < profiles; i++)
      sequences[i].fromLegacy(modes[i]);
  }
  Settings() {
    strcpy(modes[0].name, "Основной");
    strcpy(modes[1].name, "Только часы");
    strcpy(modes[2].name, "Все данные");
    for (int i = 1; i <= channels; ++i) {
      modes[1].legacySeconds[i] = 0;
      modes[2].legacySeconds[i] = 3;
    }
    importDurations();
  }
};
static_assert(offsetof(Settings, requiredSensor) == 1704, "v3 EEPROM layout changed");
static_assert(offsetof(Settings, checksum) == 1708, "v4 EEPROM layout changed");
static_assert(sizeof(Settings) <= 4096, "EEPROM sector overflow");
static_assert(std::is_trivially_copyable<Settings>::value, "Settings must have a stable byte representation");

template <class Digest> bool restoreSettings(Settings &out, const uint8_t *src, size_t size, Digest digest) {
  if (!src || size < sizeof(uint32_t))
    return false;
  uint32_t version, checksum;
  memcpy(&version, src, sizeof version);
  const bool legacy = version == firstVersion;
  if (version < firstVersion || version > currentVersion)
    return false;
  size_t length = legacy                       ? offsetof(Settings, sequences)
                  : version == sequenceVersion ? offsetof(Settings, adminEnabled)
                  : version == alarmVersion    ? offsetof(Settings, requiredSensor)
                                               : offsetof(Settings, checksum);
  if (size < length + sizeof checksum)
    return false;
  memcpy(&checksum, src + length, sizeof checksum);
  if (checksum != digest(src, length))
    return false;
  memcpy(&out, src, length);
  out.version = currentVersion;
  if (legacy)
    out.importDurations();
  if (version < alarmVersion) {
    out.adminEnabled = *out.admin != 0;
    out.alarmEnabled = false;
    out.alarmHour = 7;
    out.alarmMinute = 0;
  }
  if (version < currentVersion)
    out.requiredSensor = RequireTemperature;
  if (version < currentVersion || !out.ugmsPoll) {
    out.ugmsMode = out.ugmsHeight = 0;
    out.ugmsPoll = 10;
  }
  out.checksum = version != currentVersion ? 0 : checksum;
  return true;
}

inline bool hostnameValid(const char *s) {
  return *s && strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_") == strlen(s);
}
inline bool ipv4(const char *s, uint32_t &out) {
  out = 0;
  for (int i = 0; i < 4; i++) {
    int a = 0, n = 0;
    while (*s >= '0' && *s <= '9') {
      a = a * 10 + (*s++ - '0');
      if (++n > 3 || a > 255)
        return false;
    }
    if (!n || (i < 3 && *s++ != '.'))
      return false;
    out = (out << 8) | a;
  }
  return !*s;
}
inline bool networkValid(const Settings &s) {
  uint32_t ip, gw, mask, dns;
  if (s.dhcp)
    return true;
  if (!ipv4(s.ip, ip) || !ipv4(s.gateway, gw) || !ipv4(s.mask, mask) || !ipv4(s.dns, dns))
    return false;
  auto usable = [mask](uint32_t a) { return (a & ~mask) && (a & ~mask) != ~mask; };
  return mask && !(~mask & (~mask + 1)) && (ip & mask) == (gw & mask) && ip != gw && usable(ip) &&
         usable(gw) && dns && dns != UINT32_MAX;
}

struct Fields {
  bool write;
  bool ok = true;
  template <class T> void num(JsonVariant v, T &dst, int lo, int hi) {
    if (write) {
      v.set(dst);
      return;
    }
    if (!v.is<T>() || v.as<double>() < lo || v.as<double>() > hi || !isfinite(v.as<double>()))
      ok = false;
    else
      dst = v.as<T>();
  }
  template <size_t N> void str(JsonVariant v, char (&dst)[N], bool secret = false) {
    if (write) {
      v.set(secret ? "" : dst);
      return;
    }
    if (!v.is<const char *>()) {
      ok = false;
      return;
    }
    const char *s = v.as<const char *>();
    size_t n = strlen(s);
    if (n >= N || v.as<JsonString>().size() != n || strpbrk(s, "\r\n")) {
      ok = false;
      return;
    }
    if (n || !secret) {
      memset(dst, 0, N);
      memcpy(dst, s, n);
    }
  }
};

// JSON is a complete form. Empty secret inputs retain the stored value.
// Load only into a candidate copy, never directly into live settings.
inline bool settingsJson(JsonDocument &doc, Settings &s, bool write) {
  Fields f{write};
  JsonObject root = write ? doc.to<JsonObject>() : doc.as<JsonObject>();
  if (!root)
    return false;
  auto obj = [write](JsonVariant v) { return write ? v.to<JsonObject>() : v.as<JsonObject>(); };
  auto arr = [write](JsonVariant v) { return write ? v.to<JsonArray>() : v.as<JsonArray>(); };
  // Subscript proxies must create a member before conversion to JsonVariant.
  auto field = [write](JsonObject o, const char *k) -> JsonVariant {
    if (write)
      o[k] = nullptr;
    return o[k].as<JsonVariant>();
  };
  auto item = [write](JsonArray a, int i) -> JsonVariant {
    return write ? a.add<JsonVariant>() : a[i].as<JsonVariant>();
  };
#define STR(k) f.str(field(root, #k), s.k)
#define NUM(k, a, b) f.num(field(root, #k), s.k, a, b)
#define SECRET(k) f.str(field(root, #k), s.k, true)
  STR(ssid);
  SECRET(pass);
  SECRET(admin);
  NUM(adminEnabled, 0, 1);
  NUM(alarmEnabled, 0, 1);
  NUM(alarmHour, 0, 23);
  NUM(alarmMinute, 0, 59);
  SECRET(ota);
  STR(ip);
  STR(mask);
  STR(gateway);
  STR(dns);
  NUM(dhcp, 0, 1);
  STR(ntp);
  NUM(utc, -720, 840);
  NUM(zone, 0, 19);
  NUM(weather, 0, 1);
  SECRET(key);
  NUM(lat, -90, 90);
  NUM(lon, -180, 180);
  NUM(radius, 1, 111);
  NUM(limit, 1, 20);
  NUM(poll, 60, 3600);
  NUM(temperatureMode, Nearest, TrimmedMean);
  // A pre-v4 client may omit the field. Keep the current selection on save.
  if (write || root["requiredSensor"].is<JsonVariant>())
    NUM(requiredSensor, AnyWeatherSensor, RequirePressure);
  if (write || root["ugmsMode"].is<JsonVariant>())
    NUM(ugmsMode, 0, 3);
  if (write || root["ugmsHeight"].is<JsonVariant>())
    NUM(ugmsHeight, 0, 255);
  if (write || root["ugmsPoll"].is<JsonVariant>())
    NUM(ugmsPoll, 5, 30);
  NUM(mqtt, 0, 1);
  NUM(controlEnabled, 0, 1);
  NUM(remoteReboot, 0, 1);
  STR(base);
  STR(host);
  STR(user);
  SECRET(password);
  NUM(port, 1, 65535);
  NUM(active, 0, profiles - 1);
#undef STR
#undef NUM
#undef SECRET
  JsonArray pins = arr(field(root, "pin")), feeds = arr(field(root, "feeds")),
            modes = arr(field(root, "modes"));
  for (int i = 0; i < 3; i++)
    f.num(item(pins, i), s.pin[i], 0, 2147483647);
  for (int i = 0; i < topics; i++) {
    JsonObject o = obj(item(feeds, i));
    auto &v = s.feeds[i];
    f.str(field(o, "name"), v.name);
    f.str(field(o, "topic"), v.topic);
    f.str(field(o, "field"), v.field);
    f.num(field(o, "ttl"), v.ttl, 5, 65535);
    f.num(field(o, "decimals"), v.decimals, 0, 3);
    if (strpbrk(v.topic, "+#"))
      f.ok = false;
  }
  for (int i = 0; i < profiles; i++) {
    JsonObject o = obj(item(modes, i));
    auto &v = s.modes[i];
    f.str(field(o, "name"), v.name);
    f.num(field(o, "color"), v.color, 0, 0xffffff);
    f.num(field(o, "minus"), v.minus, 1, 0xffffff);
    f.num(field(o, "brightness"), v.brightness, 0, 255);
    f.num(field(o, "light"), v.light, 0, 1);
    f.num(field(o, "blink"), v.blink, 0, 1);
    auto steps = arr(field(o, "steps"));
    auto &sequence = s.sequences[i];
    if (!write) {
      if (steps.isNull() || steps.size() > maxSteps)
        return false;
      sequence = Sequence{};
      sequence.count = steps.size();
    }
    for (int j = 0; j < sequence.count; j++) {
      JsonObject row = obj(item(steps, j));
      auto &step = sequence.steps[j];
      f.num(field(row, "source"), step.source, 0, channels);
      f.num(field(row, "seconds"), step.seconds, 1, 240);
      f.num(field(row, "enabled"), step.enabled, 0, 1);
    }
    if (!*v.name)
      f.ok = false;
  }
  if (write) {
    root["hasKey"] = bool(*s.key);
    root["hasPass"] = bool(*s.pass);
    root["hasAdmin"] = bool(*s.admin);
    root["hasOta"] = bool(*s.ota);
    root["hasPassword"] = bool(*s.password);
    return !doc.overflowed();
  }
  if (root["clearPass"] == true)
    memset(s.pass, 0, sizeof s.pass);
  if (root["clearPassword"] == true)
    memset(s.password, 0, sizeof s.password);
  if (root["clearKey"] == true)
    memset(s.key, 0, sizeof s.key);
  if (root["clearOta"] == true)
    memset(s.ota, 0, sizeof s.ota);
  return f.ok && !doc.overflowed() && *s.ssid && (!*s.pass || strlen(s.pass) >= 8) &&
         (!s.adminEnabled || strlen(s.admin) >= 8) && (!*s.admin || strlen(s.admin) >= 8) &&
         (!*s.ota || strlen(s.ota) >= 8) && hostnameValid(s.ntp) && (!s.mqtt || hostnameValid(s.host)) &&
         (!s.controlEnabled || (*s.base && !strpbrk(s.base, "+# ") && s.base[strlen(s.base) - 1] != '/')) &&
         (!s.weather || *s.key) && networkValid(s);
}
