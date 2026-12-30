#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecureBearSSL.h>
#include <MD5Builder.h>
#include "Wire16.h"
#include <AsyncMqttClient.h>
#include "Sources.h"
#include "Clock.h"
#include "Trust.generated.h"
#include "Control.h"

Reading readings[channels];
Weather weather;
ugms::Stations stationsUgms;
int weatherSource[3]{};
PressureCache pressure;
bool pressureLookup;
int selected[3] = {-1, -1, -1};
uint32_t headerMs, bodyMs;
uint32_t lastPoll, pollDuration, pollGap, pollLate, lastGood, pollBytes, invalidMessages, badSubscriptions;
int httpCode, apiCode, brokerCode;
bool polled, brokerConnected, gotWeather;
// Changing the station filter clears the cached response, but not a 429 backoff.
static bool rateLimited;
RoomProbe room;
static Wire16 bus;
void lineStatus(JsonDocument &d) {
  d["probeFamily"] = bus.family;
  d["probeRise"] = bus.rises;
  d["presence"] = bus.presence;
}
static AsyncMqttClient broker;
static char clientId[24], uuid[33];
static Packet packet;
static control::Queue commands;
static char availability[84], setPrefix[80], commandFilter[80], stateTopic[80], ackTopic[80];
static bool notifyState;
static uint32_t lastState;
void publishChanges() { notifyState = true; }
static void serviceCommands() {
  if (!config.controlEnabled || !brokerConnected)
    return;
  control::Command command;
  if (commands.pop(command)) {
    bool ok = control::run(command.name, command.value);
    JsonDocument reply;
    reply["cmd"] = command.name;
    reply["ok"] = ok;
    String payload;
    serializeJson(reply, payload);
    broker.publish(ackTopic, 0, false, payload.c_str(), payload.length());
    publishChanges();
  }
  if (due(millis(), lastState, notifyState ? 300 : 15000)) {
    JsonDocument d;
    control::state(d);
    String payload;
    serializeJson(d, payload);
    broker.publish(stateTopic, 0, true, payload.c_str(), payload.length());
    notifyState = false;
    lastState = millis();
  }
}
static bool connecting;
static uint32_t retry;
static uint32_t retryDelay;
static MqttInbox inbox[topics];
static bool waitingForTime;

static void message(char *topic, char *data, AsyncMqttClientMessageProperties properties, size_t n,
                    size_t index, size_t total) {
  if (!packet.append(data, n, index, total)) {
    if (!index && (!total || total >= sizeof packet.data))
      ++invalidMessages;
    return;
  }
  if (config.controlEnabled && !strncmp(topic, setPrefix, strlen(setPrefix))) {
    if (!commands.push(topic + strlen(setPrefix), packet.data, properties.retain))
      ++invalidMessages;
    return;
  }
  for (int i = 0; i < topics; i++) {
    auto &feed = config.feeds[i];
    if (strcmp(feed.topic, topic))
      continue;
    MqttSample sample;
    if (!sample.parse(packet.data, feed)) {
      ++invalidMessages;
      continue;
    }
    const uint32_t epoch = time(nullptr);
    if (!validTime(epoch))
      waitingForTime = true;
    if (inbox[i].receive(sample, readings[4 + i], feed, millis(), epoch))
      publishChanges();
  }
}

void sourcesBegin() {
  stationsUgms.configure(config);
  MD5Builder id;
  id.begin();
  id.add(WiFi.macAddress());
  id.calculate();
  id.toString().toCharArray(uuid, sizeof uuid);
  if (!config.mqtt)
    return;
  snprintf(clientId, sizeof clientId, "espnixie-%06X", ESP.getChipId());
  broker.setClientId(clientId).setServer(config.host, config.port).setKeepAlive(30);
  if (*config.user)
    broker.setCredentials(config.user, config.password);
  if (config.controlEnabled) {
    snprintf(availability, sizeof availability, "%s/availability", config.base);
    snprintf(setPrefix, sizeof setPrefix, "%s/set/", config.base);
    snprintf(commandFilter, sizeof commandFilter, "%s/set/+", config.base);
    snprintf(stateTopic, sizeof stateTopic, "%s/state", config.base);
    snprintf(ackTopic, sizeof ackTopic, "%s/ack", config.base);
    broker.setWill(availability, 1, true, "offline", 7);
  }
  broker.onConnect([](bool) {
    connecting = false;
    brokerConnected = true;
    brokerCode = 0;
    badSubscriptions = 0;
    if (config.controlEnabled) {
      if (!broker.subscribe(commandFilter, 0))
        ++badSubscriptions;
      broker.publish(availability, 1, true, "online", 6);
      publishChanges();
    }
    for (int i = 0; i < topics; i++) {
      const char *t = config.feeds[i].topic;
      if (!*t)
        continue;
      bool duplicate = false;
      for (int j = 0; j < i; j++)
        if (!strcmp(t, config.feeds[j].topic))
          duplicate = true;
      if (!duplicate && !broker.subscribe(t, 0))
        ++badSubscriptions;
    }
  });
  broker.onSubscribe([](uint16_t, char qos) {
    if (uint8_t(qos) == 128)
      ++badSubscriptions;
  });
  broker.onDisconnect([](AsyncMqttClientDisconnectReason why) {
    brokerConnected = connecting = false;
    commands.clear();
    retry = millis();
    retryDelay = 15000;
    brokerCode = int(why);
  });
  broker.onMessage(message);
}

ResponsePreview preview;
char responseHeaders[256];
static void clearResponse() {
  preview.reset();
  responseHeaders[0] = 0;
  httpCode = apiCode = pollBytes = pollDuration = headerMs = bodyMs = 0;
}

void clearWeather() {
  weather.count = weather.sampleCount = 0;
  gotWeather = pressureLookup = false;
  pressure = {};
  clearResponse();
}

struct NetworkReader {
  WiFiClient &input;
  int length;
  uint32_t started;
  uint8_t bytes[256];
  int offset = 0, size = 0;
  bool timedOut = false;
  uint32_t &count;
  ResponsePreview *diagnostic;
  NetworkReader(WiFiClient &input, int n, uint32_t &count, ResponsePreview *diagnostic = nullptr)
      : input(input), length(n), started(millis()), count(count), diagnostic(diagnostic) {}
  int read() {
    if ((length >= 0 && count >= uint32_t(length)) || count >= 65536 || timedOut)
      return -1;
    if (offset == size) {
      offset = size = 0;
      do {
        if (due(millis(), started, 10000)) {
          timedOut = true;
          return -1;
        }
        // Each BearSSL read acknowledges the receive buffer. Amortize it
        // over a block instead of re-entering the TLS engine for every byte.
        int n = input.read(bytes, sizeof bytes);
        if (n > 0)
          size = n;
        else if (!input.connected())
          return -1;
        else
          delay(1);
      } while (!size);
    }
    const int c = bytes[offset++];
    if (diagnostic)
      diagnostic->append(c);
    ++count;
    return c;
  }
};
static void pollWeather() {
  clearResponse();
  BearSSL::X509List ca(NARODMON_CA, sizeof NARODMON_CA);
  BearSSL::WiFiClientSecure client;
  static BearSSL::Session session;
  client.setSession(&session);
  client.setTrustAnchors(&ca);
  client.setBufferSizes(4096, 1024);
  HTTPClient http;
  http.useHTTP10(true); // unchunked response, parse only the body
  http.setTimeout(4500);
  http.setUserAgent(F("ESPNixie"));
  if (!http.begin(client, "api.narodmon.ru", 443, "/", true)) {
    apiCode = -2;
    return;
  }
  const char *names[] = {"Date", "Content-Type", "Content-Length", "Retry-After"};
  http.collectHeaders(names, 4);
  http.addHeader(F("Content-Type"), F("application/json"));
  http.addHeader(F("Narodmon-Api-Key"), config.key);
  {
    JsonDocument request;
    request["cmd"] = "sensorsNearby";
    request["lang"] = "ru";
    request["uuid"] = uuid;
    request["lat"] = config.lat;
    request["lng"] = config.lon;
    request["radius"] = config.radius;
    request["limit"] = config.limit;
    request["pub"] = 1;
    weatherTypes(request["types"].to<JsonArray>(),
                 pressureLookup ? uint8_t(RequirePressure) : config.requiredSensor);
    String body;
    serializeJson(request, body);
    httpCode = http.POST(body);
  }
  headerMs = millis() - lastPoll;
  if (httpCode > 0) {
    for (const char *name : names) {
      String value = http.header(name);
      size_t n = strlen(responseHeaders);
      if (value.length() && value.indexOf(config.key) < 0 &&
          n + strlen(name) + value.length() + 4 < sizeof responseHeaders)
        snprintf(responseHeaders + n, sizeof responseHeaders - n, "%s: %s\r\n", name, value.c_str());
    }
    NetworkReader source{http.getStream(), http.getSize(), pollBytes, &preview};
    std::unique_ptr<Weather> candidate;
    if (httpCode == 200) {
      candidate.reset(new (std::nothrow) Weather);
      if (!candidate)
        apiCode = -3;
      else {
        WeatherReader<NetworkReader> parser{source};
        apiCode = parser.parse(*candidate, millis(), time(nullptr));
        if (!apiCode && !candidate->count)
          apiCode = -4;
      }
    }
    while (source.read() >= 0) {
    }
    bodyMs = millis() - source.started;
    const bool incomplete = source.timedOut || (source.length >= 0 && uint32_t(source.length) != pollBytes);
    preview.finish(config.key, incomplete);
    if (candidate && !apiCode) {
      if (incomplete)
        apiCode = -5;
      else {
        pressure.remember(*candidate, config, millis(), pressureLookup);
        if (!pressureLookup) {
          weather = *candidate;
          lastGood = millis();
          gotWeather = true;
        }
      }
    }
  }
  http.end();
}

static void pollUgms(int i) {
  auto &site = stationsUgms.sites[i];
  site.polled = true;
  site.started = millis();
  site.bytes = site.http = site.error = 0;
  BearSSL::X509List ca(UGMS_CA, sizeof UGMS_CA);
  BearSSL::WiFiClientSecure client;
  static BearSSL::Session session;
  client.setSession(&session);
  client.setTrustAnchors(&ca);
  client.setBufferSizes(4096, 1024);
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(4500);
  http.setUserAgent(F("ESPNixie"));
  String path = F(
      "/api/v1/data/data?data_last=True&station_response_key=id&meas_response_key=id&timezone=4&station_id=");
  path += String(site.id);
  if (!http.begin(client, "measdata.pogoda-sv.ru", 443, path, true)) {
    site.error = -4;
    return;
  }
  site.http = http.GET();
  if (site.http == 200) {
    NetworkReader source{http.getStream(), http.getSize(), site.bytes};
    ugms::Snapshot snapshot;
    if (source.length > 65536)
      site.error = -5;
    else {
      site.error = snapshot.parse(source, site.id, time(nullptr), config.order.minutes * 60U);
      int c;
      while ((c = source.read()) >= 0)
        if (c != ' ' && c != '\r' && c != '\n' && c != '\t')
          site.error = -1;
      if (source.timedOut ||
          (source.length >= 0 ? uint32_t(source.length) != site.bytes : site.bytes >= 65536))
        site.error = -5;
      if (!site.error)
        site.merge(snapshot, config.ugmsHeight, millis(), time(nullptr), config.order.minutes * 60U);
    }
  }
  http.end();
}

void ugmsStatus(JsonDocument &d, uint32_t now) {
  auto list = d["ugms"].to<JsonArray>();
  for (int id : config.order.ids) {
    if (id <= 0)
      continue;
    int i = stationsUgms.index(id);
    if (i < 0)
      continue;
    const auto &site = stationsUgms.sites[i];
    auto o = list.add<JsonObject>();
    o["id"] = site.id;
    if (site.polled) {
      o["pollAge"] = (now - site.started) / 1000;
      o["http"] = site.http;
      o["error"] = site.error;
      o["duration"] = site.duration;
      o["bytes"] = site.bytes;
      o["peak"] = site.peak;
      o["late"] = site.late;
    }
    auto values = o["values"].to<JsonArray>();
    for (int t = 0; t < 3; ++t) {
      auto v = values.add<JsonObject>();
      if (site.readings[t].valid) {
        v["v"] = site.readings[t].value;
        v["at"] = site.saved.data[t].stamp;
        if (t == 2) {
          v["pa"] = site.saved.data[t].raw;
          if (!ugms::reference(id) && !site.saved.sea)
            v["raw"] = true;
        }
      }
    }
  }
}

void selectWeather(uint32_t now) {
  pressure.reading.expire(now, weatherTtl[2]);
  const uint32_t epoch = time(nullptr);
  for (auto &site : stationsUgms.sites)
    if (site.id)
      site.expire(now, epoch, config.order.minutes * 60U);
  for (int t = 0; t < 3; ++t) {
    selected[t] = -1;
    readings[t].valid = false;
    weatherSource[t] = config.order.first([&](int source) {
      if (source == WeatherOrder::narodmon) {
        selected[t] = weather.pick(t, config, now, &readings[t]);
        if (selected[t] != -1)
          return true;
        if (t != 2 || !pressure.usable(config, now))
          return false;
        readings[t] = pressure.reading;
      } else if (source == WeatherOrder::mqtt) {
        int n = config.order.channels[t] - 1;
        if (!config.mqtt || n < 0 || !readings[4 + n].fresh(now, config.feeds[n].ttl))
          return false;
        auto r = readings[4 + n];
        if ((t == 0 && fabsf(r.value) > 100) || (t == 1 && (r.value < 0 || r.value > 100)) ||
            (t == 2 && (r.value < 300 || r.value > 850)))
          return false;
        readings[t] = r;
      } else {
        int i = stationsUgms.index(source);
        if (i < 0 || !stationsUgms.sites[i].readings[t].valid)
          return false;
        readings[t] = stationsUgms.sites[i].readings[t];
      }
      return true;
    });
  }
}

uint32_t pollWaitMs(uint32_t now) {
  uint32_t wait = polled ? config.poll * 1000UL : 10000UL;
  if (rateLimited)
    wait = max(uint32_t(900000), wait);
  uint32_t elapsed = now - (polled ? lastPoll : 0);
  return elapsed >= wait ? 0 : wait - elapsed;
}
void sourcesTick(bool online, bool allowPoll) {
  uint32_t now = millis();
  if (waitingForTime && validTime(time(nullptr))) {
    waitingForTime = false;
    const uint32_t epoch = time(nullptr);
    for (int i = 0; i < topics; ++i)
      if (inbox[i].sync(readings[4 + i], config.feeds[i], now, epoch))
        publishChanges();
  }
  bool wasConverting = room.state == RoomProbe::Converting;
  room.tick(now, readings[3], bus, []() {
    delayMicroseconds(20);
    return digitalRead(RoomProbe::pin) == HIGH;
  });
  if (!wasConverting && room.state == RoomProbe::Converting)
    room.since = millis();
  if (config.mqtt) {
    if (!online && (brokerConnected || connecting)) {
      broker.disconnect(true);
      brokerConnected = connecting = false;
      commands.clear();
    } else if (online && !brokerConnected && due(now, retry, retryDelay)) {
      if (connecting) {
        broker.disconnect(true);
        connecting = false;
      } else {
        retry = now;
        retryDelay = 30000;
        connecting = true;
        broker.connect();
      }
    }
  }
  if (online)
    serviceCommands();
  // Give HTTP, OTA and MQTT a chance between blocking HTTPS transactions.
  static uint32_t finished;
  static bool coolingDown;
  if (coolingDown && due(now, finished, 7000))
    coolingDown = false;
  const bool canPoll = online && allowPoll && !coolingDown && validTime(time(nullptr));
  const bool narodmonDue = canPoll && config.weather && !pollWaitMs(now);
  const int station = canPoll && now >= 10000 ? stationsUgms.pending(config, now, narodmonDue) : -1;
  if (station >= 0) {
    auto &site = stationsUgms.sites[station];
    uint32_t late = tubes::lateCount();
    tubes::resetPeak();
    markRequest(Request::Ugms);
    pollUgms(station);
    markRequest(Request::Idle);
    site.duration = millis() - site.started;
    site.peak = tubes::peakUs();
    site.late = tubes::lateCount() - late;
    tubes::resetPeak();
    finished = millis();
    coolingDown = true;
  } else if (narodmonDue) {
    polled = true;
    lastPoll = millis();
    uint32_t late = tubes::lateCount();
    tubes::resetPeak();
    pressureLookup = pressure.shouldSearch(weather, config, now, pressureLookup);
    markRequest(Request::Narodmon);
    pollWeather();
    markRequest(Request::Idle);
    rateLimited = httpCode == 429 || apiCode == 429;
    pollDuration = millis() - lastPoll;
    pollGap = tubes::peakUs();
    pollLate = tubes::lateCount() - late;
    tubes::resetPeak();
    finished = millis();
    coolingDown = true;
  }
  now = millis();
  if (due(now, weather.received, weatherTtl[0] * 1000))
    weather.sampleCount = 0;
  for (int i = 0; i < weather.count; i++)
    for (int j = 0; j < 3; j++)
      weather.list[i].values[j].expire(now, weatherTtl[j]);
  selectWeather(now);
  readings[3].expire(now, 125);
  for (int i = 0; i < topics; i++)
    readings[4 + i].expire(now, config.feeds[i].ttl);
}
