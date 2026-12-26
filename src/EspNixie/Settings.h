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
  uint8_t seconds[1 + channels]{7, 3, 0, 3, 0, 0, 0, 0, 0};
  uint32_t color = 0xffbb77, minus = 0x0000ff;
  uint8_t brightness = 40;
  bool light = false, blink = true;
};
struct Settings {
  uint32_t version = 0x45534e01;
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
  bool secondMin = true;
  uint32_t pin[3]{};
  bool mqtt = false, controlEnabled = false, remoteReboot = false;
  char base[65]{};
  char host[65]{}, user[49]{}, password[65]{};
  uint16_t port = 1883;
  Feed feeds[topics];
  uint8_t active = 0;
  Profile modes[profiles];
  uint32_t checksum = 0;
  Settings() {
    strcpy(modes[0].name, "Основной");
    strcpy(modes[1].name, "Только часы");
    strcpy(modes[2].name, "Все данные");
    for (int i = 1; i <= channels; ++i) {
      modes[1].seconds[i] = 0;
      modes[2].seconds[i] = 3;
    }
  }
};
static_assert(sizeof(Settings) <= 4096, "EEPROM sector overflow");
static_assert(std::is_trivially_copyable<Settings>::value, "Settings must have a stable byte representation");

template <class Digest> bool restoreSettings(Settings &out, const uint8_t *src, size_t size, Digest digest) {
  constexpr size_t length = offsetof(Settings, checksum);
  if (!src || size != sizeof(Settings))
    return false;
  uint32_t version, checksum;
  memcpy(&version, src, sizeof version);
  memcpy(&checksum, src + length, sizeof checksum);
  if (version != out.version || checksum != digest(src, length))
    return false;
  memcpy(&out, src, sizeof out);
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
  NUM(secondMin, 0, 1);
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
    auto seconds = arr(field(o, "seconds"));
    for (int j = 0; j <= channels; j++)
      f.num(item(seconds, j), v.seconds[j], j ? 0 : 1, 240);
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
  return f.ok && !doc.overflowed() && *s.ssid && (!*s.pass || strlen(s.pass) >= 8) && strlen(s.admin) >= 8 &&
         (!*s.ota || strlen(s.ota) >= 8) && hostnameValid(s.ntp) && (!s.mqtt || hostnameValid(s.host)) &&
         (!s.controlEnabled || (*s.base && !strpbrk(s.base, "+# ") && s.base[strlen(s.base) - 1] != '/')) &&
         (!s.weather || *s.key) && networkValid(s);
}
