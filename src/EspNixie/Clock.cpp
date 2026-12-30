#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ArduinoOTA.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <Adafruit_NeoPixel.h>
#include <coredecls.h>
#include <sys/time.h>
#include <TZ.h>
#include "Clock.h"
#include "Connection.h"
#include "DisplayTiming.h"
#include "WebTransfer.h"
#include "Signal.h"
extern "C" {
#include <user_interface.h>
}
#include "Control.h"
#include "Sources.h"
#include "HistoryObservation.h"
#include "PressureTrend.h"
#include "Ui.generated.h"

// Locate EEPROM and the OTA staging area using the flash JEDEC capacity.
// The UI is built into the image, so no filesystem partition is required.
#if FLASH_MAP_SUPPORT
FLASH_MAP_SETUP_CONFIG(FLASH_MAP_NO_FS)
#endif

Settings config;
namespace {
ESP8266WebServer web(80);
DNSServer dnsServer;
Adafruit_NeoPixel strip(6, 5, NEO_GRB + NEO_KHZ800);
HistoryObservation history;
Connection wifi;
WiFiEventHandler disconnectEvent;
uint8_t lastDisconnect;
uint32_t apCode, saveAt;
char apName[24];
bool restartPending, otaRunning, recovery, pendingBoot;
// Keep the eboot command area (RTC words 0..31) untouched.
constexpr uint32_t bootWord = 96, bootMagic = 0x45534b00;
constexpr uint32_t requestWord = bootWord + 1;
static_assert(requestWord < 128, "RTC request marker out of range");
uint32_t resetDuring;
int8_t pollScreen = -1;
constexpr uint32_t trendWord = 32;
PressureHistory trend;
static_assert(WeatherOrder::maxSites == PressureHistory::narodmon, "Overlapping pressure sources");
static_assert(sizeof(trend) % 4 == 0 && trendWord + sizeof(trend) / 4 <= bootWord, "RTC overlap");
PressureChange change;
bool trendRtc = true;
uint32_t trendCrc(const void *p, size_t size) { return crc32(p, size); }
void observePressure() {
  const auto &r = readings[2];
  if (!r.valid || !validTime(r.measured)) {
    change = {};
    return;
  }
  const uint32_t now = time(nullptr);
  const int from = weatherSource[2];
  float mm = r.value;
  unsigned source;
  uint32_t key;
  if (from > 0) {
    key = from;
    // Keep temperature and the user-adjustable height out of the trend.
    const int index = stationsUgms.index(from);
    if (index < 0) {
      change = {};
      return;
    }
    source = index;
    mm = stationsUgms.sites[index].saved.data[2].raw * 0.0075006168f;
  } else if (from == WeatherOrder::narodmon) {
    source = PressureHistory::narodmon;
    key = selected[2] >= 0 ? weather.list[selected[2]].id : pressure.station;
  } else if (from == WeatherOrder::mqtt && config.order.channels[2]) {
    source = PressureHistory::mqtt;
    const auto &feed = config.feeds[config.order.channels[2] - 1];
    key = crc32(config.host, sizeof config.host);
    key = crc32(&config.port, sizeof config.port, key);
    key = crc32(feed.topic, sizeof feed.topic, key);
    key = crc32(feed.field, sizeof feed.field, key);
  } else {
    change = {};
    return;
  }
  // Rendering runs at 20 Hz. A repeated observation must not weight the fit.
  static uint32_t lastAt, lastKey;
  static unsigned lastSource, lastHours;
  static float previous;
  if ((change.points || !config.pressureHours) && lastAt == r.measured && lastKey == key &&
      lastSource == source && lastHours == config.pressureHours && previous == mm && r.measured <= now)
    return;
  lastAt = r.measured;
  lastKey = key;
  lastSource = source;
  lastHours = config.pressureHours;
  previous = mm;
  if (trend.observe(now, r.measured, source, key, mm, config.pressureHours, change)) {
    trend.checksum = trend.digest(trendCrc);
    trendRtc = ESP.rtcUserMemoryWrite(trendWord, reinterpret_cast<uint32_t *>(&trend), sizeof trend);
  }
}
void markBoot() {
  const int reason = ESP.getResetInfoPtr()->reason;
  if (reason == REASON_WDT_RST || reason == REASON_SOFT_WDT_RST || reason == REASON_EXCEPTION_RST)
    ESP.rtcUserMemoryRead(requestWord, &resetDuring, sizeof resetDuring);
  markRequest(Request::Idle);
  uint32_t previous = 0;
  ESP.rtcUserMemoryRead(bootWord, &previous, sizeof previous);
  if ((previous & 0xffffff00) != bootMagic)
    previous = bootMagic;
  recovery = previous >= bootMagic + 2 && *config.ssid && *config.ota;
  uint32_t marker = recovery ? 0 : previous + 1;
  pendingBoot = !recovery && ESP.rtcUserMemoryWrite(bootWord, &marker, sizeof marker);
}
void readyBoot() {
  uint32_t zero = 0;
  if (pendingBoot && ESP.rtcUserMemoryWrite(bootWord, &zero, sizeof zero))
    pendingBoot = false;
}
uint32_t lastSync, dirtyAt;
const char *timeSource = "waiting";
bool dirty, saveFailed;
void changed() {
  publishChanges();
  dirty = true;
  dirtyAt = millis();
}
const char *zoneRule() {
  switch (config.zone) {
  case 14:
    return TZ_Europe_London;
  case 15:
    return TZ_Europe_Berlin;
  case 16:
    return TZ_America_New_York;
  case 17:
    return TZ_America_Chicago;
  case 18:
    return TZ_America_Denver;
  case 19:
    return TZ_America_Los_Angeles;
  default:
    return TZ_Etc_UTC;
  }
}
int offsetMinutes(time_t now) {
  if (!config.zone)
    return config.utc;
  if (config.zone < 14)
    return config.zone == 1 ? 0 : 60 * config.zone;
  tm local{}, utc{};
  localtime_r(&now, &local);
  gmtime_r(&now, &utc);
  int delta = (local.tm_hour - utc.tm_hour) * 60 + local.tm_min - utc.tm_min;
  if (delta > 720)
    delta -= 1440;
  if (delta < -720)
    delta += 1440;
  return delta;
}
uint32_t localEpoch() {
  time_t now = time(nullptr);
  return uint32_t(now + offsetMinutes(now) * 60);
}

uint32_t checksum(const Settings &s) { return crc32(&s, offsetof(Settings, checksum)); }
bool loadSector(EEPROMClass &storage) {
  storage.begin(sizeof config);
  bool ok = restoreSettings(config, storage.getConstDataPtr(), sizeof config,
                            [](const uint8_t *data, size_t n) { return crc32(data, n); });
  storage.end();
  return ok;
}
bool persist(Settings &s) {
  s.checksum = checksum(s);
  s.orderChecksum = crc32(&s, offsetof(Settings, orderChecksum));
  s.trendChecksum = crc32(&s, offsetof(Settings, trendChecksum));
  EEPROM.begin(sizeof s);
  EEPROM.put(0, s);
  return EEPROM.end();
}
bool flushState() {
  if (!dirty)
    return true;
  saveFailed = !persist(config);
  dirty = saveFailed;
  dirtyAt = millis();
  return !saveFailed;
}
void startPortal() {
  if (!wifi.configured)
    WiFi.mode(WIFI_AP);
  apCode = 100000 + os_random() % 900000;
  char password[10];
  snprintf(password, sizeof password, "NX%06u", apCode);
  snprintf(apName, sizeof apName, "ESPNixie-%06X", ESP.getChipId());
  WiFi.softAP(apName, password);
  dnsServer.start(53, "*", WiFi.softAPIP());
}
bool join() {
  if (!*config.ssid)
    return false;
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.hostname("esp-nixie");
  if (config.dhcp)
    WiFi.config(0U, 0U, 0U);
  else {
    IPAddress ip, gw, mask, dns;
    ip.fromString(config.ip);
    gw.fromString(config.gateway);
    mask.fromString(config.mask);
    dns.fromString(config.dns);
    if (!WiFi.config(ip, gw, mask, dns))
      return false;
  }
  WiFi.begin(config.ssid, config.pass);
  return true;
}
void networkTick() {
  bool portal = wifi.state == Connection::Portal;
  if (portal)
    dnsServer.processNextRequest();
  if (restartPending)
    return;
  switch (wifi.tick(millis(), WiFi.status() == WL_CONNECTED, portal && WiFi.softAPgetStationNum())) {
    case Connection::OpenPortal:
      startPortal();
      web.begin();
      break;
    case Connection::Arrived:
      if (portal) {
        dnsServer.stop();
        WiFi.enableAP(false);
      }
      web.begin();
      configTime(zoneRule(), config.ntp, "time.google.com", "time.cloudflare.com");
      if (*config.ota) {
        ArduinoOTA.begin();
        otaRunning = true;
      }
      break;
    case Connection::Lost:
      web.stop();
      if (otaRunning) {
        ArduinoOTA.end();
        otaRunning = false;
      }
      break;
    case Connection::Retry:
      // reconnect() in core 3.1.2 skips connect if disconnect failed.
      if (!WiFi.reconnect())
        WiFi.begin();
      break;
    case Connection::RestartStation:
      WiFi.disconnect(true, false);
      join();
      break;
    case Connection::None:
      break;
  }
}

struct Watch {
  bool running = false, paused = false;
  uint32_t start = 0, held = 0;
  uint32_t elapsed(uint32_t now) const { return paused ? held : now - start; }
  void toggle(uint32_t now) {
    if (paused)
      start = now - held;
    else
      held = elapsed(now);
    paused = !paused;
  }
} watch;
enum Action { Automatic = -1, Number = channels + 1, Alarm, Stopwatch, Countdown };
int manual = Automatic, screen = 0, cursor = -1;
uint32_t since, manualSince, duration, number;
uint32_t previewSince, tints[6];
bool testingTrend, gradient, pollWindow;
StripRefresh stripRefresh;
GradientTiming gradientTiming;
uint8_t width;
void command(int what, uint32_t ms) {
  testingTrend = false;
  publishChanges();
  manual = what;
  duration = ms;
  manualSince = millis();
  if (what != Stopwatch)
    watch.running = false;
  if (what == Automatic) {
    cursor = -1;
    screen = 0;
    since = manualSince;
  }
}
void backlight(const Profile &p, uint8_t negative, bool alarm, uint32_t now, PressureChange delta = {}) {
  static uint32_t prev[6];
  uint32_t color = p.light ? p.color : 0;
  if (alarm)
    color = strip.ColorHSV(uint16_t(now * 18));
  gradient = !alarm && !negative && p.light && p.brightness && delta.visible();
  gradientTiming.update(now, gradient && manual == Automatic && !testingTrend);
  bool refresh = false;
  for (unsigned i = 0; i < 6; i++) {
    bool sign = (negative & (1 << i)) != 0;
    const unsigned led = 5 - i;
    uint32_t rgb = sign ? p.minus : gradient ? delta.color(color, led) : color;
    tints[led] = rgb;
    uint32_t level = sign || alarm ? max(40, int(p.brightness)) : p.brightness;
    auto scale = [level](uint32_t c) { return ((c & 255) * level + 127) / 255; };
    uint32_t result = (scale(rgb >> 16) << 16) | (scale(rgb >> 8) << 8) | scale(rgb);
    if (prev[i] != result) {
      prev[i] = result;
      strip.setPixelColor(led, result);
      refresh = true;
    }
  }
  if (stripRefresh.ready(now, refresh))
    strip.show();
}
bool dailySignal;
uint32_t signalSince;
void dailyTick(uint32_t now) {
  static int lastDay = -1;
  if (dailySignal && (due(now, signalSince, 15000) || !config.alarmEnabled))
    dailySignal = false;
  time_t t = time(nullptr);
  if (!config.alarmEnabled || !validTime(t))
    return;
  if (control::alarmDue(config, uint32_t(t), offsetMinutes(t), lastDay)) {
    signalSince = now;
    dailySignal = true;
  }
}
void render() {
  static uint32_t last;
  uint32_t now = millis();
  if (!due(now, last, 50))
    return;
  last = now;
  dailyTick(now);
  observePressure();
  const auto &p = config.modes[config.active];
  if (testingTrend && (due(now, previewSince, 6000) || dailySignal || !p.light || !p.brightness ||
                       !readings[2].valid || wifi.state == Connection::Portal))
    testingTrend = false;
  bool clockOK = validTime(time(nullptr));
  if (wifi.showCode(clockOK)) {
    pollWindow = false;
    tubes::show(tubes::digits(apCode, 6), -2);
    backlight(p, false, false, now);
    return;
  }
  if (manual != Automatic && duration && due(now, manualSince, duration)) {
    if (manual == Countdown)
      command(Alarm, 15000);
    else
      command(Automatic, 0);
  }
  auto available = [clockOK](int id) { return id ? readings[id - 1].valid : clockOK; };
  if (manual == Automatic) {
    const Sequence &seq = config.sequences[config.active];
    if (cursor < 0 || cursor >= seq.count || !available(screen) ||
        due(now, since, seq.steps[cursor].seconds * 1000UL)) {
      cursor = seq.next(cursor, available);
      screen = cursor < 0 ? 0 : seq.steps[cursor].source;
      since = now;
    }
    pollWindow = pollOnStep(seq, cursor, now - since);
  } else
    pollWindow = !duration || (manual == Countdown && duration - (now - manualSince) > 30000);
  int id = testingTrend ? 3 : manual == Automatic ? screen : manual;
  uint8_t negative = 0;
  if (id == Number)
    tubes::show(tubes::digits(number, width), id);
  else if (id == Countdown) {
    unsigned sec = (duration - (now - manualSince) + 999) / 1000;
    tubes::show(tubes::digits((sec / 3600) * 10000 + (sec / 60 % 60) * 100 + sec % 60, 6, 0, 0x14), id);
  } else if (id == Stopwatch) {
    uint32_t ms = watch.elapsed(now);
    tubes::show(tubes::digits((ms / 60000 % 100) * 1000 + (ms / 1000 % 60) * 10 + ms / 100 % 10, 5, 1, 0x14),
                id);
  } else if (id >= 1 && id <= channels && available(id)) {
    float v = readings[id - 1].value;
    auto frame = readingFrame(config, id, v);
    if (v < 0)
      negative = tubes::occupied(frame);
    tubes::show(frame, id, negative);
  } else if (clockOK) {
    timeval tv;
    gettimeofday(&tv, nullptr);
    tubes::clock((tv.tv_sec + offsetMinutes(tv.tv_sec) * 60) % 86400, 1000000 - tv.tv_usec, p.blink);
  } else
    tubes::show({});
  PressureChange delta = id == 3 && available(3) ? change : PressureChange{};
  if (testingTrend)
    delta.signal = due(now, previewSince, 3000) ? -delta.scale.full : delta.scale.full;
  backlight(p, negative, dailySignal || id == Alarm, now, delta);
}

uint32_t shortTransfers, uiTransfers, uiCached, lastUiMs;
uint32_t uiActivity;
bool loadingUi;
void deferWeather() {
  uiActivity = millis();
  loadingUi = true;
}
template <class Copy> bool sendBody(const char *type, size_t len, Copy copy) {
  web.setContentLength(len);
  web.send(200, type, "");
  auto &client = web.client();
  bool ok = transferBody(
      client, len, copy, []() { return uint32_t(millis()); },
      []() {
        if (!recovery)
          render();
        delay(1);
      });
  if (!ok) {
    ++shortTransfers;
    // Never let a browser reuse a socket after an incomplete HTTP body.
    client.abort();
  }
  return ok;
}
void json(JsonDocument &doc) {
  String out;
  size_t len = measureJson(doc);
  if (doc.overflowed() || !out.reserve(len + 1) || serializeJson(doc, out) != len) {
    web.send(503);
    return;
  }
  if (len <= 512)
    web.send(200, "application/json", out);
  else
    sendBody("application/json", len,
             [&](uint8_t *b, size_t pos, size_t n) { memcpy(b, out.c_str() + pos, n); });
}
void displayStatus() {
  auto frame = tubes::snapshot();
  JsonDocument d;
  char digits[7] = "      ";
  d["dots"] = frame.screen >= 0 ? tubes::decode(frame.frame, digits) : 0;
  d["digits"] = digits;
  d["screen"] = int(frame.screen);
  d["negative"] = frame.negative != 0;
  if (gradient && frame.screen == 3) {
    auto colors = d["gradient"].to<JsonArray>();
    for (auto color : tints)
      colors.add(color);
    if (testingTrend)
      d["preview"] = due(millis(), previewSince, 3000) ? -1 : 1;
  }
  d["mode"] = control::mode(manual);
  d["paused"] = watch.paused;
  d["running"] = watch.running;
  d["signal"] = dailySignal || manual == Alarm;
  d["alarmEnabled"] = config.alarmEnabled;
  d["alarmHour"] = config.alarmHour;
  d["alarmMinute"] = config.alarmMinute;
  json(d);
}
void status() {
  uint32_t now = millis();
  JsonDocument d;
  d["recovery"] = recovery;
  d["resetReason"] = ESP.getResetReason();
  if (resetDuring == uint32_t(Request::Ugms) || resetDuring == uint32_t(Request::Narodmon))
    d["resetDuring"] = resetDuring == uint32_t(Request::Ugms) ? "UGMS" : "Narodmon";
  const bool portal = wifi.state == Connection::Portal;
  d["network"] = portal ? "ap" : wifi.state == Connection::Online ? "online" : "joining";
  d["ip"] = (portal ? WiFi.softAPIP() : WiFi.localIP()).toString();
  d["wifiDrops"] = wifi.drops;
  d["wifiGap"] = wifi.lastGap / 1000;
  d["wifiReason"] = lastDisconnect;
  d["wifiRestarts"] = wifi.restarts;
  d["rssi"] = WiFi.RSSI();
  d["channel"] = WiFi.channel();
  d["uiTransfers"] = uiTransfers;
  d["uiCached"] = uiCached;
  d["uiMs"] = lastUiMs;
  d["shortTransfers"] = shortTransfers;
  d["heap"] = ESP.getFreeHeap();
  d["block"] = ESP.getMaxFreeBlockSize();
  d["uptime"] = now / 1000;
  d["epoch"] = validTime(time(nullptr)) ? time(nullptr) : 0;
  d["utc"] = offsetMinutes(time(nullptr));
  d["sync"] = lastSync;
  d["timeSource"] = timeSource;
  d["flash"] = ESP.getFlashChipRealSize();
  d["flashId"] = ESP.getFlashChipId();
  d["chip"] = ESP.getChipId();
  d["cpu"] = ESP.getCpuFreqMHz();
  d["sketch"] = ESP.getSketchSize();
  d["otaSpace"] = ESP.getFreeSketchSpace();
  d["peak"] = tubes::peakUs();
  d["late"] = tubes::lateCount();
  d["spiTimeouts"] = tubes::timeoutCount();
  d["gradientHold"] = gradientTiming.longest;
  if (pollScreen >= 0)
    d["pollScreen"] = int(pollScreen);
  d["dirty"] = dirty;
  d["saveError"] = saveFailed;
  const auto &activeProfile = config.modes[config.active];
  d["light"] = activeProfile.light;
  d["brightness"] = activeProfile.brightness;
  d["color"] = activeProfile.color;
  d["minus"] = activeProfile.minus;
  d["pressureHours"] = config.pressureHours;
  d["trendRtc"] = trendRtc;
  d["zone"] = config.zone;
  d["active"] = config.active;
  d["screen"] = testingTrend ? 3 : manual == Automatic ? screen : manual;
  d["probe"] = readings[3].valid;
  d["probeState"] = int(room.state);
  d["probeErrors"] = room.errors;
  lineStatus(d);
  if (room.known)
    d["parasite"] = room.parasite;
  d["broker"] = brokerConnected;
  d["reason"] = brokerCode;
  d["invalid"] = invalidMessages;
  d["subErrors"] = badSubscriptions;
  d["http"] = httpCode;
  d["api"] = apiCode;
  d["duration"] = pollDuration;
  d["headerMs"] = headerMs;
  d["bodyMs"] = bodyMs;
  d["bytes"] = pollBytes;
  d["pollPeak"] = pollGap;
  d["pollLate"] = pollLate;
  if (polled)
    d["pollAge"] = (now - lastPoll) / 1000;
  if (gotWeather)
    d["goodAge"] = (now - lastGood) / 1000;
  d["stations"] = weather.count;
  d["pressureLookup"] = pressureLookup;
  d["pressureNext"] = pressure.shouldSearch(weather, config, now, pressureLookup);
  d["weatherAt"] = gotWeather ? lastGood : 0;
  if (config.weather && wifi.state == Connection::Online && validTime(time(nullptr)))
    d["pollIn"] = (pollWaitMs(now) + 999) / 1000;
  ugmsStatus(d, now);
  auto list = d["values"].to<JsonArray>();
  for (int i = 0; i < channels; i++) {
    auto o = list.add<JsonObject>();
    if (readings[i].valid) {
      o["v"] = readings[i].value;
      o["age"] = readings[i].age(now);
      if (i == 2 && config.pressureHours) {
        o["points"] = change.points;
        o["span"] = change.minutes;
        o["trend"] = int(change.shape);
        if (change.shape != PressureChange::Waiting)
          o["delta"] = change.tenths / 10.f;
      }
    } else if (i >= 4 && readings[i].measured) {
      o["lastAt"] = readings[i].measured;
    }
    if (i < 3 && weatherSource[i] > 0) {
      o["ugms"] = weatherSource[i];
      continue;
    }
    if (i < 3 && weatherSource[i] == WeatherOrder::mqtt) {
      o["mqtt"] = config.order.channels[i];
      continue;
    }
    if (i < 3 && selected[i] >= 0)
      o["station"] = weather.list[selected[i]].id;
    if (i == 2 && selected[i] < 0 && readings[i].valid) {
      o["station"] = pressure.station;
      o["pressureSource"] = pressure.separate ? "lookup" : "previous";
    }
    if (i == 0 && selected[i] == Weather::aggregate)
      o["temperatureMode"] = config.temperatureMode;
  }
  json(d);
}
void stations() {
  JsonDocument d;
  auto arr = d.to<JsonArray>();
  for (int i = 0; i < weather.count; i++) {
    const auto &st = weather.list[i];
    auto o = arr.add<JsonObject>();
    o["id"] = st.id;
    o["name"] = st.name;
    o["lat"] = st.lat;
    o["lon"] = st.lon;
    o["km"] = st.distance;
    auto values = o["values"].to<JsonArray>();
    for (int type = 0; type < 3; type++) {
      const auto &reading = selected[type] == i ? readings[type] : st.values[type];
      auto v = values.add<JsonObject>();
      if (reading.valid) {
        v["v"] = reading.value;
        v["age"] = reading.age(millis());
      }
    }
  }
  json(d);
}
void lighting() {
  JsonDocument d;
  if (restartPending || web.arg("plain").length() > 160 || deserializeJson(d, web.arg("plain")) ||
      !d["active"].is<uint8_t>() || d["active"].as<int>() >= profiles || !d["brightness"].is<uint8_t>() ||
      !d["light"].is<bool>() || !d["minus"].is<uint32_t>() || !d["minus"].as<uint32_t>() ||
      d["minus"].as<uint32_t>() > 0xffffff || !d["color"].is<uint32_t>() ||
      d["color"].as<uint32_t>() > 0xffffff ||
      (d["pressureHours"].is<JsonVariant>() &&
       (!d["pressureHours"].is<uint32_t>() || !validPressureHours(d["pressureHours"].as<uint32_t>())))) {
    web.send(400);
    return;
  }
  if (config.active != d["active"].as<int>())
    command(Automatic, 0);
  config.active = d["active"];
  config.pressureHours = d["pressureHours"] | config.pressureHours;
  auto &p = config.modes[config.active];
  p.light = d["light"];
  p.color = d["color"];
  p.minus = d["minus"];
  p.brightness = d["brightness"];
  changed();
  web.send(200, "application/json", "{}");
}
void save() {
  if (restartPending) {
    web.send(409);
    return;
  }
  if (web.arg("plain").length() > 6144 || ESP.getFreeHeap() < 14500) {
    web.send(413);
    return;
  }
  JsonDocument d;
  std::unique_ptr<Settings> next(new (std::nothrow) Settings(config));
  if (!next || deserializeJson(d, web.arg("plain"), DeserializationOption::NestingLimit(6)) ||
      !settingsJson(d, *next, false)) {
    web.send(400);
    return;
  }
  bool reboot = reconnectRequired(config, *next);
  bool weatherQueryChanged = config.lat != next->lat || config.lon != next->lon ||
                             config.radius != next->radius || config.limit != next->limit ||
                             config.requiredSensor != next->requiredSensor || strcmp(config.key, next->key);
  if (!persist(*next)) {
    web.send(500);
    return;
  }
  dirty = saveFailed = false;
  if (reboot) {
    restartPending = true;
    saveAt = millis();
  } else {
    if (config.pin[2] != next->pin[2])
      pressure = {};
    for (int i = 0; i < topics; ++i) {
      if (config.feeds[i].ttl != next->feeds[i].ttl) {
        MqttSample::applyLifetime(readings[4 + i], next->feeds[i].ttl, millis(), time(nullptr));
        publishChanges();
      }
    }
    config = *next;
    stationsUgms.configure(config);
    setTZ(zoneRule());
    if (weatherQueryChanged || !config.weather)
      clearWeather();
    selectWeather(millis());
    command(Automatic, 0);
  }
  web.send(200, "application/json", reboot ? "{\"restart\":true}" : "{\"restart\":false}");
}
bool integer(const String &s, unsigned limit, unsigned &v) {
  v = 0;
  if (!s.length() || s.length() > 8)
    return false;
  for (char c : s) {
    if (c < '0' || c > '9')
      return false;
    v = v * 10 + c - '0';
    if (v > limit)
      return false;
  }
  return true;
}
void legacy(const String &uri) {
  unsigned n;
  auto &p = config.modes[config.active];
  if (uri == "/clock")
    command(0, 10000);
  else if (uri == "/alarm")
    command(Alarm, 15000);
  else if (uri == "/reboot") {
    if (!flushState()) {
      web.send(500);
      return;
    }
    restartPending = true;
    saveAt = millis();
  } else if (uri == "/number") {
    String value = web.arg("v");
    if (value.length() > 6)
      value = value.substring(value.length() - 6);
    if (!integer(value, 999999, n)) {
      web.send(400);
      return;
    }
    number = n;
    width = value.length();
    command(Number, 5000);
  } else if (uri == "/tz") {
    String tz = web.arg("tz");
    bool minus = tz.startsWith("-");
    if (!integer(minus ? tz.substring(1) : tz, minus ? 12 : 14, n)) {
      web.send(400);
      return;
    }
    config.zone = 0;
    setTZ(zoneRule());
    config.utc = (minus ? -60 : 60) * int(n);
    changed();
  } else if (uri == "/led") {
    if (!web.args())
      p.light = !p.light;
    else {
      if (web.hasArg("up"))
        p.brightness = min(255, int(p.brightness) + 10);
      else if (web.hasArg("down"))
        p.brightness = max(0, int(p.brightness) - 10);
      else if (integer(web.arg("brightness"), 255, n))
        p.brightness = n;
      else {
        web.send(400);
        return;
      }
      p.light = true;
    }
    changed();
  } else if (uri == "/stopwatch") {
    if (!web.args() || web.hasArg("start")) {
      watch = {true, false, millis(), 0};
      command(Stopwatch, 0);
    } else if (watch.running && web.hasArg("pause"))
      watch.toggle(millis());
    else if (watch.running && web.hasArg("stop")) {
      if (!watch.paused)
        watch.toggle(millis());
      watch.running = false;
      command(Stopwatch, 5000);
    } else {
      web.send(400);
      return;
    }
  } else {
    web.send(404);
    return;
  }
  web.send(200);
}
void setClock() {
  if (restartPending) {
    web.send(409);
    return;
  }
  JsonDocument d;
  if (web.arg("plain").length() > 160 || deserializeJson(d, web.arg("plain")) || !d["zone"].is<uint8_t>() ||
      d["zone"].as<int>() > 19 || !d["utc"].is<int16_t>() || d["utc"].as<int>() < -720 ||
      d["utc"].as<int>() > 840 || d["epoch"].is<uint32_t>() == d["local"].is<uint32_t>()) {
    web.send(400);
    return;
  }
  const uint8_t beforeZone = config.zone;
  const int16_t beforeUtc = config.utc;
  config.zone = d["zone"];
  config.utc = d["utc"];
  setTZ(zoneRule());
  const bool local = d["local"].is<uint32_t>();
  const uint32_t epoch =
      local ? wallToUtc(d["local"].as<uint32_t>(), offsetMinutes) : d["epoch"].as<uint32_t>();
  timeval tv{time_t(epoch), 0};
  if (!validTime(epoch) || epoch > 4102444799U || int64_t(tv.tv_sec) != epoch ||
      settimeofday(&tv, nullptr) != 0) {
    config.zone = beforeZone;
    config.utc = beforeUtc;
    setTZ(zoneRule());
    web.send(422);
    return;
  }
  timeSource = local ? "manual" : "browser";
  lastSync = 0;
  if (beforeZone != config.zone || beforeUtc != config.utc)
    changed();
  publishChanges();
  web.send(200, "application/json", "{}");
}

void lastResponse() {
  String head;
  if (httpCode <= 0)
    head = (httpCode || apiCode) ? String("No HTTP response. Network code ") + httpCode + ", API " + apiCode
                                 : String("No response yet.");
  else {
    head = String("HTTP ") + httpCode + "\r\n" + responseHeaders + "\r\n";
  }
  const char *note = preview.hidden      ? "[body hidden: API key in response]"
                     : preview.truncated ? "\r\n\r\n[partial body: 16384-byte limit or incomplete transfer]"
                                         : "";
  web.sendHeader("X-Content-Type-Options", "nosniff");
  sendBody("text/plain; charset=utf-8", head.length() + preview.used + strlen(note),
           [&](uint8_t *b, size_t pos, size_t n) {
             for (size_t i = 0; i < n; ++i, ++pos) {
               if (pos < head.length())
                 b[i] = head[pos];
               else if (pos - head.length() < preview.used)
                 b[i] = preview.byteAt(pos - head.length());
               else
                 b[i] = note[pos - head.length() - preview.used];
             }
           });
}
// Do not change association, station settings or the EEPROM. In the SDK
// callback use only fixed storage and discard unrelated beacons immediately.
struct SignalCheck {
  enum Stage { Idle, Queued, Measuring, Done, Failed };
  volatile Stage stage = Idle;
  char requested[33]{};
  uint8_t associated[6]{};
  uint32_t started = 0, id = 0;
  int connectedDbm = 0;
  uint8_t connectedChannel = 0;
  bool beacon = false;
  SignalMatch match;
  bool busy() const { return stage == Queued || stage == Measuring; }
} signalCheck;

void signalDone(void *result, STATUS status) {
  auto &s = signalCheck;
  if (s.stage != SignalCheck::Measuring)
    return;
  if (status != OK) {
    s.stage = SignalCheck::Failed;
    return;
  }
  for (auto *ap = static_cast<bss_info *>(result); ap; ap = STAILQ_NEXT(ap, next)) {
    if (!memcmp(ap->bssid, s.associated, 6) && ap->rssi < 0 && ap->rssi > -127) {
      s.connectedDbm = ap->rssi;
      s.connectedChannel = ap->channel;
      s.beacon = true;
    }
    s.match.consider(s.requested, ap->ssid, ap->ssid_len, ap->rssi, ap->channel);
  }
  s.stage = SignalCheck::Done;
}

void signalTick() {
  auto &s = signalCheck;
  if (s.stage != SignalCheck::Queued || !due(millis(), s.started, 250))
    return;
  if (wifi.state != Connection::Online || WiFi.status() != WL_CONNECTED || restartPending || recovery) {
    s.stage = SignalCheck::Failed;
    return;
  }
  memcpy(s.associated, WiFi.BSSID(), 6);
  s.connectedChannel = WiFi.channel();
  s.connectedDbm = WiFi.RSSI();
  scan_config options{};
  options.scan_type = WIFI_SCAN_TYPE_PASSIVE;
  options.scan_time.passive = 160;
  s.stage = SignalCheck::Measuring;
  if (!wifi_station_scan(&options, signalDone))
    s.stage = SignalCheck::Failed;
}

void signalReport() {
  const auto &s = signalCheck;
  JsonDocument d;
  d["id"] = s.id;
  d["state"] = s.stage == SignalCheck::Idle   ? "idle"
               : s.busy()                     ? (due(millis(), s.started, 15000) ? "timeout" : "running")
               : s.stage == SignalCheck::Done ? "done"
                                              : "failed";
  if (s.stage == SignalCheck::Done) {
    d["age"] = (millis() - s.started) / 1000;
    d["current"] = config.ssid;
    d["rssi"] = s.connectedDbm;
    d["channel"] = s.connectedChannel;
    d["beacon"] = s.beacon;
    d["found"] = s.match.channel != 0;
    if (s.match.channel) {
      d["ssid"] = s.match.name;
      d["targetRssi"] = s.match.dbm;
      d["targetChannel"] = s.match.channel;
    }
  }
  json(d);
}

void measureSignal() {
  auto &s = signalCheck;
  if (restartPending || recovery || wifi.state != Connection::Online || WiFi.status() != WL_CONNECTED ||
      ESP.getFreeHeap() < 17000) {
    web.send(503);
    return;
  }
  if (s.busy() || (s.id && !due(millis(), s.started, 10000))) {
    web.send(429);
    return;
  }
  JsonDocument d;
  if (web.arg("plain").length() > 224 || deserializeJson(d, web.arg("plain")) ||
      !d["ssid"].is<const char *>()) {
    web.send(400);
    return;
  }
  JsonString name = d["ssid"].as<JsonString>();
  if (!SignalMatch::valid(name.c_str(), name.size())) {
    web.send(400);
    return;
  }
  memcpy(s.requested, name.c_str(), name.size() + 1);
  s.match = SignalMatch{};
  s.beacon = false;
  ++s.id;
  s.started = millis();
  s.stage = SignalCheck::Queued;
  deferWeather();
  signalReport();
}

void handleWeb() {
  String uri = web.uri();
  const bool index = uri == "/" && web.method() == HTTP_GET;
  if (!index)
    web.sendHeader("Cache-Control", "no-store");
  if (wifi.state == Connection::Portal && uri != "/" && !uri.startsWith("/api/")) {
    web.sendHeader("Location", "http://192.168.4.1/");
    web.send(302);
    return;
  }
  if (config.adminEnabled && *config.admin && !web.authenticate("admin", config.admin)) {
    if (index)
      web.sendHeader("Cache-Control", "no-store");
    web.requestAuthentication(BASIC_AUTH, "ESPNixie");
    return;
  }
  if (web.method() == HTTP_POST) {
    if (web.header("X-Nixie") != "1") {
      web.send(403);
      return;
    }
    if (uri == "/api/wifi/signal") {
      measureSignal();
      return;
    }
    if (uri == "/api/time") {
      setClock();
      return;
    }
    if (uri == "/api/control") {
      JsonDocument d;
      if (web.arg("plain").length() > 160 || deserializeJson(d, web.arg("plain")) ||
          !control::run(d["cmd"] | "", d["value"] | ""))
        web.send(400);
      else
        web.send(200, "application/json", "{}");
      return;
    }
    if (uri == "/api/settings") {
      save();
      deferWeather();
      return;
    }
    if (uri == "/api/light") {
      lighting();
      return;
    }
    web.send(404);
    return;
  }
  if (web.header("Sec-Fetch-Site") == "cross-site" && uri != "/") {
    web.send(403);
    return;
  }
  if (web.method() != HTTP_GET) {
    web.send(405);
    return;
  }
  if (index) {
    web.sendHeader("Cache-Control", "private, no-cache");
    web.sendHeader("ETag", uiETag);
    web.sendHeader("Content-Encoding", "gzip");
    if (web.header("If-None-Match") == uiETag) {
      ++uiCached;
      web.setContentLength(sizeof UI);
      web.send(304, "text/html; charset=utf-8", "");
    } else {
      ++uiTransfers;
      uint32_t start = millis();
      sendBody("text/html; charset=utf-8", sizeof UI,
               [](uint8_t *b, size_t pos, size_t n) { memcpy_P(b, UI + pos, n); });
      lastUiMs = millis() - start;
    }
    deferWeather();
    return;
  }
  if (uri == "/api/wifi/signal") {
    signalReport();
    return;
  }
  if (uri == "/api/display") {
    displayStatus();
    return;
  }
  if (uri == "/api/settings") {
    JsonDocument d;
    settingsJson(d, config, true);
    json(d);
    deferWeather();
    return;
  }
  if (uri == "/api/status" || uri == "/narodmon_e" || uri == "/error") {
    status();
    return;
  }
  if (uri == "/api/narodmon/response") {
    lastResponse();
    return;
  }
  if (uri == "/api/stations" || uri == "/narodmon_r") {
    stations();
    return;
  }
  if (uri == "/heap") {
    web.send(200, "text/plain", String(ESP.getFreeHeap()));
    return;
  }
  if (uri == "/time") {
    web.send(200, "text/plain", String(localEpoch()));
    return;
  }
  if (uri == "/history") {
    unsigned h = 0;
    if (web.hasArg("hour") && !integer(web.arg("hour"), 167, h)) {
      web.send(400);
      return;
    }
    uint32_t t = localEpoch();
    uint16_t val = web.hasArg("hour") ? history.getHourValue(t - h * 3600) : history.getDayValue(t);
    web.send(200, "text/plain", String(t) + ": " + String(val));
    return;
  }
  for (int i = 0; i < 4; i++) {
    String mode = "/";
    mode += "thpi"[i];
    if (uri == mode + "_value") {
      web.send(200, "text/plain", readings[i].valid ? String(readings[i].value, 1) : String());
      return;
    }
    if (uri == mode) {
      command(i + 1, 10000);
      web.send(200);
      return;
    }
  }
  if (restartPending) {
    web.send(409);
    return;
  }
  legacy(uri);
}
} // namespace
namespace control {
bool run(const char *name, const char *value) {
  if (restartPending || !*value || strlen(value) > 32)
    return false;
  auto is = [name](const char *s) { return !strcmp(s, name); };
  auto eq = [value](const char *s) { return !strcmp(s, value); };
  auto &p = config.modes[config.active];
  unsigned n;
  uint32_t rgb;
  if (is("trend") && eq("test")) {
    if (recovery || wifi.state == Connection::Portal || dailySignal || (manual != Automatic && manual != 3) ||
        !readings[2].valid || !p.light || !p.brightness)
      return false;
    previewSince = millis();
    testingTrend = true;
    deferWeather();
    return true;
  }
  if (is("mode")) {
    if (eq("auto")) {
      command(Automatic, 0);
      return true;
    }
    for (int id = 0; id <= channels; id++)
      if (eq(mode(id))) {
        if (id && !readings[id - 1].valid)
          return false;
        command(id, 0);
        return true;
      }
    return false;
  }
  if (is("schedule") && schedule(config, value)) {
    changed();
    return true;
  }
  if (is("alarm") && (eq("on") || eq("off"))) {
    if (eq("on"))
      command(Alarm, 15000);
    else {
      dailySignal = false;
      if (manual == Alarm)
        command(Automatic, 0);
    }
    return true;
  }
  if (is("timer") && control::number(value, 86400, n)) {
    if (n)
      command(Countdown, n * 1000u);
    else if (manual == Countdown)
      command(Automatic, 0);
    return true;
  }
  if (is("number") && strlen(value) <= 6 && control::number(value, 999999, n)) {
    ::number = n;
    width = strlen(value);
    command(Number, 5000);
    return true;
  }
  if (is("stopwatch")) {
    if (eq("start")) {
      watch = {true, false, millis(), 0};
      command(Stopwatch, 0);
    } else if (watch.running && (eq("pause") || eq("resume"))) {
      if (watch.paused != eq("pause"))
        watch.toggle(millis());
    } else if (watch.running && eq("stop")) {
      if (!watch.paused)
        watch.toggle(millis());
      watch.running = false;
      command(Stopwatch, 5000);
    } else
      return false;
    return true;
  }
  if (is("reboot") && config.remoteReboot && eq("restart") && flushState()) {
    restartPending = true;
    saveAt = millis();
    return true;
  }
  if (is("profile") && control::number(value, profiles, n) && n) {
    config.active = n - 1;
    command(Automatic, 0);
  } else if (is("trend") && control::number(value, 12, n) && validPressureHours(n)) {
    config.pressureHours = n;
  } else if (is("light") && (eq("on") || eq("off") || eq("toggle"))) {
    p.light = eq("toggle") ? !p.light : eq("on");
  } else if (is("brightness") && control::number(value, 255, n)) {
    p.brightness = n;
    p.light = n > 0;
  } else if (is("color") && color(value, rgb))
    p.color = rgb;
  else if (is("minus") && color(value, rgb) && rgb)
    p.minus = rgb;
  else if (is("zone") && control::number(value, 19, n)) {
    config.zone = n;
    setTZ(zoneRule());
  } else if (is("tz") && control::number(value + (*value == '-'), *value == '-' ? 720 : 840, n)) {
    config.zone = 0;
    config.utc = int(n) * (*value == '-' ? -1 : 1);
    setTZ(zoneRule());
  } else
    return false;
  changed();
  return true;
}
void state(JsonDocument &d) {
  const auto &p = config.modes[config.active];
  d["alarmEnabled"] = config.alarmEnabled;
  d["alarmHour"] = config.alarmHour;
  d["alarmMinute"] = config.alarmMinute;
  d["profile"] = config.active + 1;
  d["name"] = p.name;
  d["mode"] = mode(manual);
  d["screen"] = mode(testingTrend ? 3 : manual == Automatic ? screen : manual);
  d["pressureHours"] = config.pressureHours;
  if (readings[2].valid && config.pressureHours && change.shape != PressureChange::Waiting) {
    d["pressureDelta"] = change.tenths / 10.f;
    d["pressureTrend"] = int(change.shape);
  }
  d["light"] = p.light;
  d["brightness"] = p.brightness;
  char hex[8];
  snprintf(hex, sizeof hex, "#%06X", p.color);
  d["color"] = hex;
  snprintf(hex, sizeof hex, "#%06X", p.minus);
  d["minus"] = hex;
  d["zone"] = config.zone;
  d["utcMinutes"] = offsetMinutes(time(nullptr));
  d["synced"] = validTime(time(nullptr));
  d["uptime"] = millis() / 1000;
  d["rssi"] = WiFi.RSSI();
  d["paused"] = watch.running && watch.paused;
  if (manual == Countdown) {
    uint32_t elapsed = millis() - manualSince;
    d["remaining"] = elapsed < duration ? (duration - elapsed + 999) / 1000 : 0;
  }
  for (int i = 0; i < channels; i++) {
    if (readings[i].valid)
      d[mode(i + 1)] = readings[i].value;
    else
      d[mode(i + 1)] = nullptr;
  }
}
} // namespace control
void markRequest(Request request) {
  if (request != Request::Idle)
    pollScreen = tubes::snapshot().screen;
  // RTC RAM survives a watchdog reset without writing to flash.
  uint32_t marker = uint32_t(request);
  ESP.rtcUserMemoryWrite(requestWord, &marker, sizeof marker);
}
void clockSetup() {
  WiFi.persistent(false);
  if (!loadSector(EEPROM) && ESP.getFlashChipRealSize() > 1048576) {
    // Migration from the 1 MiB bridge. Only a matching layout and CRC can be imported.
    EEPROMClass previous(0xfb);
    if (loadSector(previous))
      saveFailed = !persist(config);
  }
  markBoot();
  if (!recovery) {
    trendRtc = ESP.rtcUserMemoryRead(trendWord, reinterpret_cast<uint32_t *>(&trend), sizeof trend);
    if (trendRtc)
      trend.restore(trendCrc);
    else
      trend = {};
    tubes::begin();
    strip.begin();
    strip.clear();
    strip.show();
  }
  setTZ(zoneRule());
  if (!*config.base)
    snprintf(config.base, sizeof config.base, "home/espnixie-%06X", ESP.getChipId());
  settimeofday_cb([](bool fromSNTP) {
    if (fromSNTP) {
      lastSync = time(nullptr);
      timeSource = "ntp";
    }
  });
  disconnectEvent = WiFi.onStationModeDisconnected([](const WiFiEventStationModeDisconnected &event) {
    if (wifi.state == Connection::Online)
      lastDisconnect = event.reason;
  });
  const bool joined = join();
  wifi.begin(millis(), joined);
  if (!joined)
    startPortal();
  if (!recovery)
    sourcesBegin();
  if (*config.ota) {
    ArduinoOTA.setHostname("esp-nixie");
    ArduinoOTA.setPassword(config.ota);
    ArduinoOTA.onStart([]() {
      readyBoot();
      flushState();
    });
    ArduinoOTA.onProgress([](unsigned done, unsigned total) {
      if (total)
        tubes::show(tubes::digits(done * 100UL / total, 1));
    });
    ArduinoOTA.onEnd([]() { tubes::show({}); });
  }
  web.collectHeaders("X-Nixie", "Sec-Fetch-Site", "If-None-Match");
  web.onNotFound(handleWeb);
  if (wifi.state == Connection::Portal)
    web.begin();
}
void clockLoop() {
  if (dirty && !restartPending && due(millis(), dirtyAt, saveFailed ? 30000 : 2000))
    flushState();
  if (restartPending && due(millis(), saveAt, 1500)) {
    readyBoot();
    ESP.restart();
  }
  networkTick();
  if (!recovery)
    render();
  if (wifi.state != Connection::Joining)
    web.handleClient();
  signalTick();
  if (otaRunning && !restartPending)
    ArduinoOTA.handle();
  if (loadingUi && due(millis(), uiActivity, 3500))
    loadingUi = false;
  if (!restartPending && !recovery)
    sourcesTick(wifi.state == Connection::Online,
                pollWindow && !stripRefresh.repeat && !dailySignal && !testingTrend && !loadingUi &&
                    wifi.weatherReady(millis()) &&
                    (!signalCheck.busy() || due(millis(), signalCheck.started, 15000)));
  if (pendingBoot && millis() > 90000)
    readyBoot();
  static uint32_t sampled;
  if (readings[2].valid && validTime(time(nullptr)) && due(millis(), sampled, 300000)) {
    sampled = millis();
    history.addNextValue(localEpoch(), lroundf(readings[2].value * 10));
  }
  yield();
}
