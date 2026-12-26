#include <cassert>
#include <iostream>
#include <string>
#include "Data.h"
#include "Control.h"
#include "HistoryObservation.h"
using namespace std;
struct Buffer {
  string body;
  size_t pos = 0;
  int read() { return pos < body.size() ? uint8_t(body[pos++]) : -1; }
};
constexpr uint32_t epoch = 1798267015;
int readBody(Weather &w, const string &body) {
  Buffer input{body};
  WeatherReader<Buffer> r{input};
  return r.parse(w, 10, epoch);
}
string station(int id, int t, int distance) {
  return "{\"id\":" + to_string(id) +
         ",\"name\":\"station } \\\" A\",\"sensors\":["
         "{\"type\":1,\"value\":" +
         to_string(t) +
         ",\"time\":1798267005},"
         "{\"type\":2,\"value\":101,\"time\":1798267005},"
         "{\"type\":3,\"value\":1013,\"unit\":\"hPa\",\"time\":1798267005}],"
         "\"distance\":" +
         to_string(distance) + "}";
}
int main() {
  control::Queue q;
  control::Command cmd;
  assert(!q.push("alarm", "on", true) && !q.pop(cmd));
  assert(q.push("mode", "clock", false) && q.pop(cmd) && !strcmp(cmd.value, "clock"));
  assert(!q.push("mode/x", "on", false));
  for (int i = 0; i < 6; i++)
    assert(q.push("alarm", "on", false));
  assert(!q.push("alarm", "off", false));
  q.clear();
  assert(!q.pop(cmd));
  unsigned n;
  assert(control::number("000001", 999999, n) && n == 1);
  assert(!control::number("256", 255, n) && !control::number("3x", 10, n));
  uint32_t c;
  assert(control::color("#00aAFF", c) && c == 0x00aaff && !control::color("gg0000", c));
  Settings s;
  for (uint32_t t = epoch; t < epoch + 512; t++)
    assert(validTime(t));
  assert(!validTime(0) && due(12, UINT32_MAX - 10, 23) && !due(12, UINT32_MAX - 10, 24));
  Reading value;
  value.set(5, UINT32_MAX - 999);
  assert(value.age(0) == 1 && value.fresh(0, 2));
  value.expire(1000, 2);
  assert(!value.valid);
  Weather w;
  string body =
      "{\"devices\":[" + station(1, 2, 1) + "," + station(2, -6, 9) + "," + station(3, -1, 5) + "]}";
  assert(!readBody(w, body) && w.count == 3);
  assert(w.pick(0, s, 10) == 2 && w.pick(1, s, 10) == -1 && w.pick(2, s, 10) == 0);
  assert(abs(w.list[0].values[2].value - 759.81f) < 0.1);
  s.secondMin = false;
  assert(w.pick(0, s, 10) == 0);
  s.pin[0] = 2;
  assert(w.pick(0, s, 10) == 1);
  assert(w.pick(0, s, 1790010) == -1);
  s.pin[0] = 0;
  s.secondMin = true;
  Weather single;
  assert(!readBody(single, "{\"devices\":[" + station(4, 3, 7) + "]}") && single.pick(0, s, 10) == 0);
  for (size_t i = 0; i < body.size(); i++) {
    Weather broken;
    assert(readBody(broken, body.substr(0, i)) != 0);
  }
  Weather error;
  assert(readBody(error, "{\"error\":\"bad\",\"errno\":429}") == 429);
  string group = "{\"devices\":[";
  for (int i = 1; i <= 20; i++) {
    if (i > 1)
      group += ",";
    group += station(i, 0, i);
  }
  Weather multi;
  string multiple = station(9, -3, 1);
  multiple.insert(multiple.find('[') + 1, R"({"type":1,"value":-7,"time":1798267005},)");
  Reading chosen;
  assert(!readBody(multi, "{\"devices\":[" + multiple + "]}"));
  assert(multi.pick(0, s, 10, &chosen) == 0 && chosen.value == -3);
  Weather full;
  assert(!readBody(full, group + "]}") && full.count == 20);
  Weather overflow;
  assert(readBody(overflow, group + "," + station(21, 5, 4) + "]}") != 0);
  Feed feed;
  Packet p;
  float v;
  uint32_t lag;
  assert(!p.append("-1", 2, 0, 4) && p.append(".5", 2, 2, 4));
  assert(extract(p.data, feed, v, epoch, lag) && v == -1.5);
  assert(!p.append("x", 1, 0, 513));
  for (auto bad : {"", " ", "12x", "NaN", "-inf", "1000000", "0x20"})
    assert(!extract(bad, feed, v, epoch, lag));
  strcpy(feed.field, "a.temp");
  feed.decimals = 2;
  assert(extract("{\"a\":{\"temp\":\"20.55\"},\"timestamp\":1798267010}", feed, v, epoch, lag) && lag == 5);
  assert(!extract("{\"a\":{\"temp\":1},\"timestamp\":1798266000}", feed, v, epoch, lag));
  assert(!extract("{\"a\":{\"temp\":true}}", feed, v, epoch, lag));
  assert(!extract("{\"a\":{\"temp\":10000}}", feed, v, epoch, lag));
  strcpy(s.admin, "test-only");
  strcpy(s.ssid, "wifi");
  strcpy(s.key, "not-a-real-key");
  JsonDocument d;
  assert(settingsJson(d, s, true));
  string json;
  serializeJson(d, json);
  assert(json.find("test-only") == string::npos && json.find("not-a-real-key") == string::npos);
  d["modes"][1]["light"] = true;
  d["modes"][1]["brightness"] = 255;
  d["active"] = 1;
  assert(settingsJson(d, s, false) && !strcmp(s.key, "not-a-real-key") && s.active == 1 && s.modes[1].light &&
         s.modes[1].brightness == 255);
  s.modes[1].minus = 0x44ccff;
  s.modes[1].color = 0x120078;
  s.zone = 14;
  s.controlEnabled = true;
  s.pin[0] = 42;
  strcpy(s.base, "home/clock");
  auto digest = [](const uint8_t *in, size_t len) {
    uint32_t sum = 0;
    for (size_t i = 0; i < len; i++)
      sum = sum * 31u + in[i];
    return sum;
  };
  s.checksum = digest(reinterpret_cast<const uint8_t *>(&s), offsetof(Settings, checksum));
  uint8_t stored[sizeof(Settings)];
  memcpy(stored, &s, sizeof s);
  Settings boot;
  assert(restoreSettings(boot, stored, sizeof stored, digest));
  assert(boot.zone == 14 && boot.pin[0] == 42 && boot.active == 1 && boot.modes[1].light &&
         boot.modes[1].brightness == 255 && boot.modes[1].minus == 0x44ccff &&
         boot.modes[1].color == 0x120078 && boot.controlEnabled);
  stored[55] ^= 1;
  Settings defaults;
  assert(!restoreSettings(defaults, stored, sizeof stored, digest) && defaults.zone == 4);
  assert(!restoreSettings(defaults, stored, sizeof stored - 1, digest));
  d["poll"] = 59;
  assert(!settingsJson(d, s, false));
  d["poll"] = 150;
  d["modes"][2]["seconds"][0] = 0;
  assert(!settingsJson(d, s, false));
  s.dhcp = false;
  strcpy(s.ip, "192.168.3.130");
  strcpy(s.gateway, "192.168.3.1");
  strcpy(s.dns, "192.168.3.1");
  assert(networkValid(s));
  strcpy(s.mask, "255.0.255.0");
  assert(!networkValid(s));
  HistoryObservation history;
  history.addNextValue(epoch, 7510);
  history.addNextValue(epoch, 7530);
  assert(history.getHourValue(epoch) == 7520 && history.getDayValue(epoch) == 7520);
  assert(!tubes::fits(1000, 3) && tubes::fits(999.99, 3));
  assert(tubes::occupied(tubes::number(-8.4f, 1, true)) == 0b000110);
  assert(tubes::occupied(tubes::number(-10.2f, 1, true)) == 0b001110);
  assert(tubes::occupied(tubes::number(-0.2f, 1, true)) == 0b000110);
  auto f = tubes::digits(123456, 6);
  assert(f.slot[0] == 0xa146 && f.slot[1] == 0x2232 && f.slot[2] == 0x8403);
  cout << "Core tests passed" << endl;
}
