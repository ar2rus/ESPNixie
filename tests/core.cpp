#include <cassert>
#include <iostream>
#include <string>
#include "RoomProbe.h"
#include "Ugms.h"
#include "Control.h"
#include "Connection.h"
#include "DisplayTiming.h"
#include "WebTransfer.h"
#include "Signal.h"
#include "HistoryObservation.h"
#include "PressureTrend.h"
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
struct FakeBus {
  bool present = false, crc = true, rom = true;
  int starts = 0, searches = 0;
  int16_t raw = 374;
  void begin(int pin) { assert(pin == 16); }
  bool reset() { return present; }
  bool readRom(uint8_t *addr) {
    searches++;
    addr[0] = 0x28;
    return true;
  }
  bool readPowerSupply() { return false; }
  void write(int cmd, bool powered = false) {
    if (cmd == 0xcc)
      return;
    assert(cmd == 0x44 && !powered);
    starts++;
  }
  void depower() {}
  bool readScratchPad(uint8_t *data) {
    data[0] = uint8_t(raw);
    data[1] = uint8_t(uint16_t(raw) >> 8);
    data[4] = 0x7f;
    data[8] = 42;
    return present;
  }
  int crc8(uint8_t *, int len) {
    if (len == 7)
      return rom ? 0 : 1;
    assert(len == 8);
    return crc ? 42 : 0;
  }
};
void testRoom() {
  RoomProbe r;
  Reading value;
  FakeBus b;
  bool high = false;
  auto tick = [&](uint32_t t) { r.tick(t, value, b, [&]() { return high; }); };
  tick(0);
  assert(r.state == RoomProbe::LineLow && !value.valid);
  high = true;
  tick(5000);
  assert(r.state == RoomProbe::NoPresence && !value.valid);
  b.present = true;
  b.rom = false;
  tick(10000);
  assert(r.state == RoomProbe::RomCrc && !b.starts);
  b.rom = true;
  tick(15000);
  tick(15799);
  assert(r.state == RoomProbe::Converting && !value.valid);
  tick(15800);
  assert(value.valid && value.value == 23.375f && r.state == RoomProbe::Ready);
  tick(75800);
  assert(b.starts == 2 && b.searches == 2);
  b.crc = false;
  tick(76600);
  assert(r.state == RoomProbe::DataCrc && !value.valid);
  b.crc = true;
  b.raw = -127 * 16;
  tick(81600);
  tick(82400);
  assert(!value.valid && r.state == RoomProbe::Range);
  b.raw = 85 * 16;
  tick(87400);
  tick(88200);
  assert(!value.valid && r.state == RoomProbe::PowerUp);
  b.raw = -8;
  tick(93200);
  tick(94000);
  assert(value.valid && value.value == -.5f && r.errors == 6);
}
static void testHttpTransfer() {
  struct Socket {
    uint32_t elapsed = 0;
    bool closed = false, blocked = false, trickle = false;
    string data;
    bool connected() const { return !closed; }
    int availableForWrite() const {
      if (blocked || (elapsed >= 100 && elapsed < 3650))
        return 0;
      return 536;
    }
    size_t write(uint8_t *bytes, size_t n) {
      assert(n <= 536);
      if (trickle)
        n = 1;
      else if (n > 155)
        n = 155;
      data.append(reinterpret_cast<char *>(bytes), n);
      return n;
    }
    bool flush(int ms) {
      assert(ms == 50);
      return elapsed > 5300;
    }
  };
  string input(23244, ' ');
  for (size_t i = 0; i < input.size(); i++)
    input[i] = char(i & 255);
  auto send = [&](Socket &s) {
    return transferBody(
        s, input.size(),
        [&](uint8_t *b, size_t pos, size_t n) {
          assert(pos + n <= input.size());
          memcpy(b, input.data() + pos, n);
        },
        [&]() { return uint32_t(UINT32_MAX - 900 + s.elapsed); }, [&]() { s.elapsed += 10; });
  };
  Socket slow, blocked, closed, trickle;
  assert(send(slow) && slow.data == input && slow.elapsed > 5300);
  blocked.blocked = true;
  assert(!send(blocked) && blocked.elapsed == 12000);
  trickle.trickle = true;
  assert(!send(trickle) && trickle.elapsed == 45000);
  closed.closed = true;
  assert(!send(closed) && closed.elapsed == 0);
}
static void testSignalMatch() {
  assert(!SignalMatch::valid("", 0) && !SignalMatch::valid("A\0B", 3) && !SignalMatch::valid("a", 33));
  assert(SignalMatch::valid("Room", 4));
  SignalMatch m;
  auto see = [&](const char *name, int rssi, int channel) {
    m.consider("Room", reinterpret_cast<const uint8_t *>(name), strlen(name), rssi, channel);
  };
  see("ROOM2", -30, 1);
  see("Room", -127, 2);
  see("Room", 0, 2);
  assert(!m.channel);
  see("ROOM", -79, 3);
  see("room", -85, 4);
  assert(m.dbm == -79 && m.channel == 3 && !strcmp(m.name, "ROOM"));
  see("Room", -84, 6);
  see("ROOM", -20, 7);
  assert(m.exact && m.dbm == -84 && m.channel == 6);
  see("Room", -68, 11);
  assert(m.dbm == -68 && m.channel == 11 && !strcmp(m.name, "Room"));
  const string full(32, 'z');
  m = SignalMatch{};
  m.consider(full.c_str(), reinterpret_cast<const uint8_t *>(full.data()), 32, -51, 1);
  assert(m.name[32] == 0 && m.name == full);
}
void testUgms() {
  using namespace ugms;
  assert(corrected(101330, 265.35f, 136, 136) == 760.0f);
  assert(corrected(101330, 265.35f, 136, 106) == 763.0f);
  assert(corrected(101330, 265.35f, 136, 166) < 760.0f);
  assert(utcStamp("2026-12-27T17:00:00Z") == 1798390800);
  assert(utcStamp("2024-02-29T00:00:00Z") == 1709164800);
  for (const char *v : {"", "2026-02-29T17:00:00Z", "2026-12-27T24:00:00Z", "2026-12-27T17:00:00"})
    assert(!utcStamp(v));
  const uint32_t base = 1798390800;
  string json = R"({"data":{"station":{"54":{"id":54,"number":28900,"data_last":{
      "88":{"point_at":"2026-12-27T17:10:00Z","value":265.25,"created_at":"2026-12-27T17:18:00Z"},
      "87":{"point_at":"2026-12-27T17:10:00Z","value":83},
      "84":{"point_at":"2026-12-27T17:10:00Z","value":101330},
      "18":{"point_at":"2026-12-27T17:00:00Z","value":271.15},
      "28":{"point_at":"2026-12-27T17:00:00Z","value":101320},
      "30":{"point_at":"2026-12-27T17:15:00Z","value":103130}
    }}}},"status":{"timezone":4}})";
  Buffer input{json};
  Snapshot current;
  assert(current.parse(input, 54, base + 900) == 0 && input.pos == json.size());
  Buffer incomplete{json.substr(0, json.size() - 3)}, other{json}, stale{json};
  assert(current.parse(incomplete, 54, base + 900) == -1);
  assert(current.parse(other, 45, base + 900) == -2);
  assert(current.parse(stale, 54, base + 600 + ttl) == -3);
  assert(current.data[0].stamp == base + 600 && current.data[2].raw == 101330);
  Stations all;
  Settings settings;
  assert(all.pending(settings, 10000) < 0);
  settings.order.migrate(1, true);
  all.configure(settings);
  assert(all.pending(settings, 10000) == 0);
  auto &ogms = all.sites[0];
  ogms.polled = true;
  ogms.started = 10000;
  assert(all.pending(settings, 10001) == 1);
  settings.order.migrate(2, true);
  all.configure(settings);
  assert(all.index(45) == -1);
  assert(all.pending(settings, 609999) == -1 && all.pending(settings, 610000) == 0);
  ogms.merge(current, 105, 10000, base + 900);
  assert(ogms.readings[0].value == -7.9f && ogms.readings[1].value == 83);
  assert(ogms.readings[2].value == 763.1f);
  ogms.pressureAt(110);
  assert(ogms.readings[2].value == 762.6f);
  Snapshot older;
  older.data[0] = {base, 273.15f};
  ogms.merge(older, 105, 11000, base + 901);
  ogms.merge(current, 105, 12000, base + 902);
  assert(ogms.readings[0].value == -7.9f && ogms.readings[0].received == 10000);
  assert(ogms.readings[0].age(12000) == 302);
  Buffer port{R"({"data":{"station":{"45":{"id":45,"number":28911,"data_last":{
    "18":{"point_at":"2026-12-27T17:20:00Z","value":265.45},
    "87":{"point_at":"2026-12-27T17:20:00Z","value":101},
    "28":{"point_at":"2026-12-27T17:20:00Z","value":102660},
    "84":{"point_at":"2026-12-27T18:20:00Z","value":101440}
  }}}}})"};
  Snapshot river;
  assert(!river.parse(port, 45, base + 1200));
  settings.order.migrate(1, true);
  settings.ugmsHeight = 105;
  all.configure(settings);
  all.sites[1].merge(river, 105, 310000, base + 1200);
  assert(all.sites[1].readings[2].value == 763.3f);
  auto pick = [&](int metric, uint32_t now) {
    return settings.order.first(
        [&](int id) { return id < 0 || all.sites[all.index(id)].readings[metric].fresh(now, ttl); });
  };
  assert(pick(0, 310000) == 54); // Port is newer but ranks lower.
  std::swap(settings.order.ids[0], settings.order.ids[1]);
  all.configure(settings);
  assert(pick(0, 310000) == 45 && pick(1, 310000) == 54);
  assert(pick(2, 5710000) == WeatherOrder::narodmon);
  std::swap(settings.order.ids[2], settings.order.ids[0]);
  assert(pick(0, 310000) == WeatherOrder::narodmon);
  assert(all.pending(settings, 610000, true) < 0 && all.pending(settings, 610000, false) >= 0);
  Buffer otherSite{R"({"data":{"station":{"46":{"id":46,"number":28910,"data_last":{
    "18":{"point_at":"2026-12-27T17:00:00Z","value":262.35},
    "28":{"point_at":"2026-12-27T17:00:00Z","value":101490},
    "30":{"point_at":"2026-12-27T17:00:00Z","value":103220}
  }}}}})"};
  Snapshot extra;
  assert(!extra.parse(otherSite, 46, base + 200));
  Site site;
  site.id = 46;
  site.merge(extra, 0, 1000, base + 200);
  assert(site.readings[2].value == 774.2f);
  site.expire(701000, base + 900, 900);
  assert(!site.readings[2].valid);
  ogms.expire(310000, base + 590);
  assert(!ogms.saved.data[0].stamp && !ogms.readings[0].valid);
}

void testPressureTrend() {
  const uint32_t start = 1798394400;
  using H = PressureHistory;
  using D = PressureChange;
  auto curve = [&](initializer_list<float> values) {
    H h;
    D result;
    uint32_t at = start;
    for (float mm : values) {
      h.observe(at + 1200, at, 0, 54, mm, 3, result);
      at += 3600;
    }
    return result;
  };
  D rise = curve({760, 761, 762, 763}), fall = curve({763, 762, 761, 760});
  assert(rise.shape == D::Rising && rise.tenths == 30 && rise.signal == 30);
  assert(fall.shape == D::Falling && fall.tenths == -30 && fall.signal == -30);
  assert(rise.minutes == 180 && rise.points == 4);
  D turn = curve({760, 759, 758, 760});
  assert(turn.shape == D::TurnUp && !turn.tenths && turn.signal == 20);
  assert(curve({760, 761, 762, 760}).shape == D::TurnDown);
  assert(curve({760, 761, 762, 762}).shape == D::Level);
  D flat = curve({760, 760.1f, 760, 760.1f});
  assert(flat.shape == D::Flat && flat.tenths == 1 && !flat.visible());
  D warm = curve({760, 759, 758});
  assert(warm.shape == D::Waiting && warm.points == 3 && !warm.visible());
  const unsigned base = 0xecffeb;
  assert(rise.color(base, 5) == 0x10ff42 && fall.color(base, 0) == 0xff1608);
  // The strongest LED gets 40/60/80/100% of the target hue, then saturates.
  for (int i = 0; i <= 5; i++) {
    D step;
    step.signal = i * 5;
    unsigned amount = i == 0 ? 0 : i >= 4 ? 100 : 20 * (1 + i);
    auto scaled = [amount](unsigned channel) { return (channel * amount + 50) / 100; };
    assert(((step.color(0, 5) >> 8) & 255) == scaled(255));
    assert(((step.color(0, 0) >> 8) & 255) == (255 * amount + 300) / 600);
    step.signal *= -1;
    assert((step.color(0, 0) >> 16) == scaled(255));
    assert((step.color(0, 5) >> 16) == (255 * amount + 300) / 600);
  }
  for (int i = 0; i < 6; ++i) {
    assert(flat.color(base, i) == base && warm.color(base, i) == base);
    if (i) {
      assert((rise.color(base, i) >> 16) < (rise.color(base, i - 1) >> 16));
      assert((fall.color(base, i) & 255) > (fall.color(base, i - 1) & 255));
    }
  }
  // Exercise the real history path, including tenths rounding, for both signs.
  auto checkScale = [&](unsigned hours, int onset, int full) {
    for (int sign : {-1, 1}) {
      int previous = 0;
      for (int magnitude = 0; magnitude <= full + 1; ++magnitude) {
        H history;
        D result;
        for (unsigned i = 0; i <= hours * 6; ++i) {
          const uint32_t t = start + i * 600;
          float mm = 760.f + sign * magnitude * (float(i) / (hours * 60));
          history.observe(t, t, 0, 54, mm, hours, result);
        }
        assert(result.tenths == sign * magnitude && result.minutes == hours * 60);
        assert(result.visible() == (magnitude >= onset));
        if (magnitude < onset) {
          assert(result.shape == D::Flat || result.shape == D::Level);
          assert(result.color(base, 0) == base && result.color(base, 5) == base);
          continue;
        }
        assert(result.signal == sign * magnitude);
        assert(result.shape == (sign > 0 ? D::Rising : D::Falling));
        const int endpoint = sign > 0 ? 5 : 0;
        const unsigned shift = sign > 0 ? 8 : 16;
        const int channel = (result.color(0, endpoint) >> shift) & 255;
        const int percent = min(100, 40 + int(lround(60. * (magnitude - onset) / (full - onset))));
        assert(channel == (255 * percent + 50) / 100);
        assert(magnitude > full ? channel == previous : channel > previous);
        assert((channel == 255) == (magnitude >= full));
        previous = channel;
      }
    }
    // At a reversal, apply the selected scale to the final leg, not the net delta.
    for (int bounce : {onset - 1, onset}) {
      H history;
      D result;
      for (unsigned i = 0; i <= hours * 6; ++i) {
        const uint32_t t = start + i * 600;
        const unsigned split = hours * 4;
        float mm = i <= split ? 763.f - 3.f * i / split : 760.f + bounce * ((i - split) / (20.f * hours));
        history.observe(t, t, 0, 54, mm, hours, result);
      }
      assert(result.tenths < 0);
      if (bounce == onset)
        assert(result.shape == D::TurnUp && result.signal == bounce);
      else if (hours > 3)
        assert(result.shape == D::Flat && !result.visible());
      else
        assert(result.shape == D::Falling && result.signal < 0); // too small to qualify as a reversal
    }
  };
  checkScale(3, 5, 20);
  checkScale(6, 9, 38);
  checkScale(12, 17, 70);
  H h;
  D d;
  for (unsigned i = 0; i <= 144; ++i) {
    uint32_t t = start + i * 600;
    assert(h.observe(t, t, 0, 54, 750 + i * 0.1f, 3, d));
    assert(!h.observe(t + 300, t, 0, 54, 750 + i * 0.1f, 3, d));
    if (i >= 18)
      assert(d.points == 19 && d.tenths == 18 && d.shape == D::Rising);
  }
  const uint32_t now = start + 86400;
  for (unsigned hours : {0, 3, 6, 12}) {
    assert(!h.observe(now, now, 0, 54, 764.4, hours, d));
    assert(d.points == (hours ? hours * 6 + 1 : 0));
    assert(d.tenths == int(hours * 6) && d.minutes == hours * 60);
  }
  auto checksum = [](const void *bytes, size_t n) {
    auto b = static_cast<const uint8_t *>(bytes);
    uint32_t v = 7;
    while (n--)
      v = v * 31 + *b++;
    return v;
  };
  h.checksum = h.digest(checksum);
  H restored;
  memcpy(&restored, &h, sizeof h);
  assert(restored.restore(checksum));
  restored.observe(now + 60, now, 0, 54, 764.4, 12, d);
  assert(d.points == 73 && d.shape == D::Rising);
  restored.mark[1] ^= 1;
  assert(!restored.restore(checksum));
  restored.observe(now + 60, now, 0, 54, 764.4, 12, d);
  assert(d.points == 1 && !d.visible());
  // An unrelated fallback barometer cannot create a step.
  h.observe(now + 600, now + 600, H::narodmon, 54, 799, 3, d);
  assert(d.points == 1 && !d.visible());
  h.observe(now + 1200, now + 1200, 0, 54, 764.6, 3, d);
  assert(d.points == 18 && d.shape == D::Rising && d.tenths == 18);
  h.observe(now + 1800, now + 1800, 0, 45, 751, 3, d);
  assert(d.points == 1 && !d.visible());
  h.observe(now + 2100, now + 2200, 0, 45, 751, 3, d);
  assert(d.points == 0 && !d.visible());
  for (unsigned channel : {H::mqtt, H::narodmon}) {
    for (int i = 0; i <= 3; ++i) {
      uint32_t t = now + channel * 86400 + i * 3600;
      h.observe(t, t, channel, 42, 760 - i, 3, d);
    }
    assert(d.shape == D::Falling && d.points == 4);
    uint32_t t = now + channel * 86400 + 4 * 3600;
    h.observe(t, t, channel, 43, 777, 3, d);
    assert(d.shape == D::Waiting && d.points == 1);
  }
  // Missing central observations, backward jumps and long gaps stay neutral.
  for (int i : {0, 10, 170, 180}) {
    uint32_t t = start + i * 60;
    h.observe(t, t, 0, 54, 750 + i * .1f, 3, d);
  }
  assert(d.points == 4 && d.minutes == 180 && !d.visible() && d.shape == D::Waiting);
  h.observe(now, now, 0, 54, 760, 3, d);
  assert(d.points == 1 && d.shape == D::Waiting);
}
void testConnection() {
  using C = Connection;
  C setup;
  setup.begin(0, false);
  assert(setup.state == C::Portal && setup.showCode(false) && !setup.showCode(true));
  assert(setup.tick(3600000, false, false) == C::None);
  assert(setup.tick(3600001, true, false) == C::None && setup.state == C::Portal);

  // Start close to the millis() rollover and keep the router unavailable.
  C wifi;
  const uint32_t boot = UINT32_MAX - 45000;
  wifi.begin(boot, true);
  assert(!wifi.showCode(false));
  assert(wifi.tick(boot + 29999, false, false) == C::None);
  assert(wifi.tick(boot + 30000, false, false) == C::Retry);
  assert(wifi.tick(boot + 59999, false, false) == C::None);
  assert(wifi.tick(boot + 60000, false, false) == C::OpenPortal && wifi.showCode(false));
  assert(wifi.tick(boot + 60001, false, false) == C::Retry && wifi.state == C::Portal);
  assert(wifi.tick(boot + 90001, false, true) == C::None);
  assert(wifi.tick(boot + 90002, false, false) == C::Retry && wifi.restarts == 0);
  assert(wifi.tick(boot + 91000, true, true) == C::None && wifi.state == C::Portal);
  assert(wifi.tick(boot + 91001, true, false) == C::Arrived && !wifi.showCode(false));
  assert(wifi.weatherReady(boot + 91001));
  assert(!wifi.drops && !wifi.lastGap);

  // Reproduce an hour-long outage after a successful connection. No code,
  // including when the first connection dropped before NTP was available.
  uint32_t loss = UINT32_MAX - 1234;
  assert(wifi.tick(loss, false, false) == C::Lost);
  for (uint32_t t = 1000; t <= 3600000; t += 1000) {
    auto action = t % 90000 == 0 ? C::RestartStation : t % 30000 == 0 ? C::Retry : C::None;
    assert(wifi.tick(loss + t, false, false) == action);
    assert(wifi.state == C::Joining && !wifi.showCode(false) && !wifi.showCode(true));
  }
  assert(wifi.tick(loss + 3600001, true, false) == C::Arrived && wifi.drops == 1);
  assert(wifi.lastGap == 3600001 && wifi.restarts == 40);
  assert(!wifi.weatherReady(loss + 3615000) && wifi.weatherReady(loss + 3615001));
  assert(wifi.tick(loss + 3600010, true, false) == C::None);
  assert(wifi.tick(loss + 3600020, false, false) == C::Lost);
  assert(wifi.tick(loss + 3600520, true, false) == C::Arrived && wifi.drops == 2);
  assert(wifi.lastGap == 500);
  assert(!wifi.weatherReady(loss + 3600520));
  C edge;
  edge.begin(0, true);
  assert(edge.tick(60000, true, false) == C::Arrived && edge.state == C::Online);
  assert(edge.tick(60100, false, false) == C::Lost);
  assert(edge.tick(90100, false, false) == C::Retry);
  assert(edge.tick(120100, false, false) == C::Retry);
  assert(edge.tick(150100, true, false) == C::Arrived && edge.restarts == 0);
  assert(edge.tick(150200, false, false) == C::Lost);
  assert(edge.tick(180200, false, false) == C::Retry);
  C offline;
  offline.begin(0, true);
  assert(offline.tick(60000, false, false) == C::OpenPortal);
  for (uint32_t t = 90000; t <= 900000; t += 30000)
    assert(offline.tick(t, false, false) == C::Retry && offline.restarts == 0);
}
void testDisplayTiming() {
  StripRefresh strip;
  const uint32_t start = UINT32_MAX - 55;
  assert(strip.ready(start, true) && strip.repeat);
  assert(!strip.ready(start + 50, false));
  assert(strip.ready(start + 100, false) && !strip.repeat);
  assert(!strip.ready(start + 1099, false));
  assert(strip.ready(start + 1100, false));
  assert(strip.ready(start + 1101, true) && strip.ready(start + 1102, true));

  Sequence seq{4, {{0, 7, true}, {1, 3, true}, {0, 7, true}, {3, 3, true}}};
  assert(!pollOnStep(seq, 0, 0) && pollOnStep(seq, 0, 100));
  assert(!pollOnStep(seq, 1, 2500) && !pollOnStep(seq, 3, 2950));
  seq.steps[0].enabled = false;
  assert(!pollOnStep(seq, 3, 250));
  seq.steps[2].enabled = false;
  assert(pollOnStep(seq, -1, 0)); // All data screens still waiting for the first poll.
  assert(pollOnStep(seq, 3, 250));
  seq.steps[0].enabled = true;
  seq.steps[3].seconds = 120;
  assert(pollOnStep(seq, 3, 30000));

  GradientTiming hold;
  hold.update(start, true);
  hold.update(start + 1500, true);
  hold.update(start + 3000, false);
  assert(hold.longest == 3000);
  hold.update(start + 4000, true);
  hold.update(start + 5000, false);
  assert(hold.longest == 3000);
  hold.update(start + 6000, true);
  hold.update(start + 15900, false);
  assert(hold.longest == 9900);
}
int main() {
  testConnection();
  testDisplayTiming();
  testPressureTrend();
  testUgms();
  testSignalMatch();
  testHttpTransfer();
  testRoom();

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
  auto india = [](uint32_t) { return 330; };
  assert(wallToUtc(epoch, india) == epoch - 19800 && !wallToUtc(1, india));
  auto spring = [](uint32_t t) { return t < epoch ? 60 : 120; };
  auto autumn = [](uint32_t t) { return t < epoch ? 120 : 60; };
  assert(!wallToUtc(epoch + 5400, spring));
  assert(wallToUtc(epoch + 5400, autumn) == epoch - 1800);
  assert(wallToUtc(epoch + 7200, spring) == epoch);
  Settings s;
  for (uint32_t t = epoch; t < epoch + 512; t++)
    assert(validTime(t));
  assert(!validTime(0) && due(12, UINT32_MAX - 10, 23) && !due(12, UINT32_MAX - 10, 24));
  Reading value;
  value.set(5, UINT32_MAX - 999);
  assert(value.age(0) == 1 && value.fresh(0, 2));
  value.expire(1000, 2);
  assert(!value.valid);
  Weather location;
  assert(!readBody(
      location,
      R"({"devices":[{"id":1,"distance":2,"lat":12.5,"lng":17.5,"sensors":[]},{"id":2,"distance":1,"lon":23.5,"sensors":[]}]})"));
  assert(location.list[0].lon == 17.5f && location.list[1].lon == 23.5f);
  Weather w;
  string body =
      "{\"devices\":[" + station(1, 2, 1) + "," + station(2, -6, 9) + "," + station(3, -1, 5) + "]}";
  assert(!readBody(w, body) && w.count == 3);
  assert(w.pick(0, s, 10) == 2 && w.pick(1, s, 10) == -1 && w.pick(2, s, 10) == 0);
  assert(abs(w.list[0].values[2].value - 759.81f) < 0.1);
  Reading average;
  s.temperatureMode = Mean;
  assert(w.pick(0, s, 10, &average) == Weather::aggregate && average.value == -1.7f && average.age(10) == 10);
  s.temperatureMode = TrimmedMean;
  assert(w.pick(0, s, 10, &average) == Weather::aggregate && average.value == -1.f);
  assert(w.pick(0, s, 1790010) == -1);
  s.pin[0] = 1;
  assert(w.pick(0, s, 10, &average) == 0 && average.value == 2.f);
  s.pin[0] = 0;
  s.temperatureMode = Nearest;
  assert(w.pick(0, s, 10) == 0);
  s.pin[0] = 2;
  assert(w.pick(0, s, 10) == 1);
  assert(w.pick(0, s, 1790010) == -1);
  s.pin[0] = 0;
  s.temperatureMode = SecondMinimum;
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
  s.temperatureMode = TrimmedMean;
  assert(multi.pick(0, s, 10, &chosen) == Weather::aggregate && chosen.value == -5.f);
  assert(single.pick(0, s, 10, &chosen) == Weather::aggregate && chosen.value == 3);
  multi.samples[2] = {-70, 11, 0};
  multi.samples[3] = {90, 12, 0};
  multi.sampleCount = 4;
  assert(multi.pick(0, s, 10, &chosen) == Weather::aggregate && chosen.value == -5.f);
  multi.samples[3].lag = 1799;
  assert(multi.pick(0, s, 1010, &chosen) == Weather::aggregate && chosen.value == -7.f);
  s.temperatureMode = SecondMinimum;
  // A full list of thermometers can have no barometer. A separate response
  // must not replace the primary temperatures or rejuvenate old pressure.
  Settings autoWeather;
  autoWeather.weather = true;
  Weather thermometers = w;
  for (int i = 0; i < thermometers.count; i++)
    thermometers.list[i].values[2].valid = false;
  PressureCache cache;
  assert(!cache.shouldSearch(w, autoWeather, 10, false));
  assert(cache.shouldSearch(thermometers, autoWeather, 10, false));
  assert(!cache.shouldSearch(thermometers, autoWeather, 10, true));
  assert(!cache.shouldSearch(Weather{}, autoWeather, 10, false));
  autoWeather.active = 1;
  assert(!cache.shouldSearch(thermometers, autoWeather, 10, false));
  autoWeather.active = 0;
  autoWeather.sequences[0].steps[3].enabled = false;
  assert(!cache.shouldSearch(thermometers, autoWeather, 10, false));
  autoWeather.sequences[0].steps[3].enabled = true;
  autoWeather.requiredSensor = RequirePressure;
  assert(!cache.shouldSearch(thermometers, autoWeather, 10, false));
  autoWeather.requiredSensor = RequireTemperature;
  cache.remember(w, autoWeather, 10, false);
  cache.remember(thermometers, autoWeather, 5000, false);
  assert(cache.usable(autoWeather, 5010) && !cache.separate && cache.reading.age(5010) == 15);
  assert(!cache.shouldSearch(thermometers, autoWeather, 889010, false));
  assert(cache.shouldSearch(thermometers, autoWeather, 890010, false));
  Weather barometers;
  assert(!readBody(
      barometers,
      R"({"devices":[{"id":42,"distance":2,"sensors":[{"type":3,"time":1798266602,"value":771.45,"unit":"mmHg"}]}]})"));
  cache.remember(barometers, autoWeather, 10, true);
  assert(cache.station == 42 && cache.separate && abs(cache.reading.value - 771.45f) < 0.01f);
  assert(thermometers.pick(0, autoWeather, 10, &chosen) == 2 && chosen.value == -1);
  cache.remember(thermometers, autoWeather, 150010, false);
  assert(cache.usable(autoWeather, 150010) && cache.reading.age(150010) == 563);
  autoWeather.pin[2] = 8;
  assert(!cache.usable(autoWeather, 150010));
  cache.remember(barometers, autoWeather, 150010, true);
  assert(!cache.usable(autoWeather, 150010));
  autoWeather.pin[2] = 42;
  assert(cache.usable(autoWeather, 3187009) && !cache.usable(autoWeather, 3187010));
  autoWeather.weather = false;
  assert(!cache.usable(autoWeather, 10));
  Weather full;
  assert(!readBody(full, group + "]}") && full.count == 20);
  Weather overflow;
  assert(readBody(overflow, group + "," + station(21, 5, 4) + "]}") != 0);
  ResponsePreview raw;
  for (char c : body)
    raw.append(c);
  raw.finish("placeholder", false);
  char window[97];
  string copy;
  for (size_t offset = 0; offset < raw.used; offset += sizeof window)
    copy.append(window, raw.copy(window, offset, sizeof window));
  assert(!raw.hidden && !raw.truncated && body == copy);
  for (unsigned i = 0; i < raw.capacity; i++)
    raw.append('a');
  raw.finish("placeholder", false);
  assert(raw.used == raw.capacity && raw.truncated);
  raw.reset();
  for (size_t i = 0; i < raw.capacity; i++)
    raw.append(uint8_t(i));
  raw.finish("", false);
  assert(!raw.truncated && raw.used == raw.capacity);
  for (size_t i = 0; i < raw.capacity; i++)
    assert(raw.byteAt(i) == uint8_t(i));
  raw.reset();
  for (char c : string("oops token"))
    raw.append(c);
  raw.finish("token", false);
  assert(raw.hidden && !raw.used);
  raw.reset();
  raw.finish("token", true);
  assert(!raw.hidden && raw.truncated);
  Sequence seq = s.sequences[0];
  assert(seq.count == 4 && s.sequences[1].count == 1 && s.sequences[2].count == 16);
  auto all = [](int) { return true; };
  auto dataOnly = [](int id) { return id != 0; };
  assert(seq.next(-1, all) == 0 && seq.next(3, all) == 0 && seq.next(0, dataOnly) == 1);
  seq.steps[1].enabled = false;
  assert(seq.next(0, all) == 2 && seq.next(0, dataOnly) == 3);
  seq.steps[3].enabled = false;
  assert(seq.next(-1, dataOnly) == -1);
  seq.count = 0;
  assert(seq.next(-1, all) == -1);
  Feed feed;
  Packet p;
  MqttSample sample;
  Reading result;
  assert(!p.append("-1", 2, 0, 4) && p.append(".5", 2, 2, 4));
  assert(sample.parse(p.data, feed) && sample.value == -1.5);
  assert(sample.deliver(result, feed, 100, 0) && !result.measured && result.value == -1.5);
  assert(!p.append("x", 1, 0, 513));
  for (auto bad : {"", " ", "12x", "NaN", "-inf", "1000000", "0x20"})
    assert(!sample.parse(bad, feed));
  strcpy(feed.field, "a.temp");
  feed.decimals = 2;
  assert(sample.parse(R"({"a":{"temp":"20.55"},"timestamp":1798267010})", feed));
  assert(sample.deliver(result, feed, 200, epoch) && result.lag == 5);
  assert(sample.parse(R"({"a":{"temp":1},"timestamp":1798266000})", feed));
  assert(!sample.deliver(result, feed, 500, epoch));
  assert(!sample.parse(R"({"a":{"temp":true}})", feed));
  assert(!sample.parse(R"({"a":{"temp":10000}})", feed));
  strcpy(feed.field, "temperature");
  feed.ttl = 3600;
  result = {};
  assert(sample.parse(R"({"temperature":24.3,"last_seen":1798401411582})", feed));
  assert(sample.at == 1798401411);
  assert(!sample.deliver(result, feed, 123, 0) && !result.valid);
  assert(!sample.deliver(result, feed, 123, sample.at - 61));
  assert(sample.deliver(result, feed, 123, sample.at + 3290) && result.measured == sample.at);
  assert(result.age(10123) == 3300);
  assert(sample.deliver(result, feed, 10123, sample.at + 3300) && result.lag == 3300);
  auto past = sample;
  past.at -= 5;
  assert(!past.deliver(result, feed, 11000, sample.at + 3301));
  assert(!sample.deliver(result, feed, 310123, sample.at + 3600));
  result.expire(310123, feed.ttl);
  assert(!result.valid);
  assert(sample.parse(R"({"temperature":23,"timestamp":1798267010,"last_seen":1798401411582})", feed));
  assert(sample.at == 1798267010);
  assert(sample.parse(R"({"temperature":24,"last_seen":1798401411})", feed));
  assert(sample.at == 1798401411);
  MqttInbox inbox;
  assert(!inbox.receive(sample, result, feed, 100, 0) && !result.valid);
  assert(!inbox.receive(past, result, feed, 200, 0) && !result.valid);
  assert(!inbox.sync(result, feed, 300, 0));
  assert(inbox.sync(result, feed, 5000, sample.at + 3500));
  assert(result.valid && result.value == 24 && result.age(15000) == 3510);
  assert(!inbox.sync(result, feed, 16000, sample.at + 3511));
  result = {};
  assert(!inbox.receive(sample, result, feed, 200, 0));
  assert(!inbox.sync(result, feed, 1000, sample.at + 3600) && !result.valid);
  assert(!inbox.pending.at);
  {
    // A sleeping sensor has only sent an expired retained packet. Revisit
    // its original timestamp when the user adjusts the lifetime.
    Reading cached = result;
    assert(cached.measured == sample.at && cached.age(1000) == 3600);
    assert(!past.deliver(cached, feed, 1200, sample.at + 3600));
    assert(!cached.valid && cached.measured == sample.at);
    MqttSample::applyLifetime(cached, 3700, 101000, sample.at + 3700);
    assert(!cached.valid);
    MqttSample::applyLifetime(cached, 4500, 101000, sample.at + 3700);
    assert(cached.valid && cached.value == 24 && cached.age(101000) == 3700);
    MqttSample::applyLifetime(cached, 3600, 101000, sample.at + 3700);
    assert(!cached.valid);
    MqttSample::applyLifetime(cached, 4500, 101000, sample.at + 4294967);
    assert(!cached.valid);
    MqttSample::applyLifetime(cached, 4500, 901000, sample.at + 3600);
    assert(!cached.valid);
    MqttSample::applyLifetime(cached, 4500, 120000, 0);
    assert(!cached.valid);
    MqttSample::applyLifetime(cached, 4500, 120000, sample.at + 3900);
    assert(cached.valid && cached.age(120000) == 3900);
    cached.expire(720000, 4500);
    assert(!cached.valid);
    Reading missing;
    MqttSample::applyLifetime(missing, 4500, 100, sample.at);
    assert(!missing.valid);
  }
  assert(sample.parse(R"({"temperature":21})", feed));
  assert(!sample.at && inbox.receive(sample, result, feed, 1000, 0));
  assert(result.valid && !result.measured && result.value == 21);
  assert(!inbox.sync(result, feed, 4000, epoch) && result.measured == epoch - 3);
  {
    Settings base;
    base.mqtt = true;
    strcpy(base.feeds[0].topic, "sensor/study");
    strcpy(base.feeds[0].field, "temperature");
    base.feeds[0].ttl = 3600;
    Settings edited = base;
    edited.feeds[0].ttl = 4500;
    strcpy(edited.feeds[0].name, "Study");
    assert(!reconnectRequired(base, edited));
    assert(result.fresh(3701000, edited.feeds[0].ttl));
    assert(!result.fresh(3701000, base.feeds[0].ttl));
    strcpy(edited.feeds[0].field, "humidity");
    assert(reconnectRequired(base, edited));
    edited = base;
    strcpy(edited.feeds[3].topic, "weather");
    assert(reconnectRequired(base, edited));
    edited = base;
    ++edited.port;
    assert(reconnectRequired(base, edited));
    edited = base;
    strcpy(edited.ssid, "another-network");
    assert(reconnectRequired(base, edited));
  }
  strcpy(s.admin, "test-only");
  strcpy(s.ssid, "wifi");
  strcpy(s.key, "not-a-real-key");
  JsonDocument d;
  assert(settingsJson(d, s, true));
  assert(d["requiredSensor"] == 1);
  assert(d["ugmsMode"] == 0 && d["ugmsPoll"] == 10);
  assert(d["weatherOrder"].size() == 0);
  assert(d["pressureHours"].is<unsigned>() && d["pressureHours"] == 0);
  for (int hours : {3, 12, 0, 6}) {
    d["pressureHours"] = hours;
    assert(settingsJson(d, s, false) && s.pressureHours == unsigned(hours));
  }
  for (int hours : {-1, 1, 4, 8, 24, 256}) {
    d["pressureHours"] = hours;
    Settings candidate = s;
    assert(!settingsJson(d, candidate, false));
  }
  d.remove("pressureHours");
  assert(settingsJson(d, s, false) && s.pressureHours == 6);
  auto list = d["weatherOrder"].as<JsonArray>();
  list.add(54);
  list.add("narodmon");
  list.add("mqtt");
  list.add(45);
  d["ugmsTtl"] = 120;
  assert(settingsJson(d, s, false) && s.order.ids[0] == 54 && s.order.ids[1] == WeatherOrder::narodmon &&
         s.order.minutes == 120);
  list.add(54);
  assert(!settingsJson(d, s, false));
  list.remove(4);
  list.add(300);
  list.add(301);
  assert(settingsJson(d, s, false));
  list[1] = 302;
  assert(!settingsJson(d, s, false));
  list[1] = 0;
  assert(!settingsJson(d, s, false));
  d.remove("weatherOrder");
  d.remove("weatherChannels");
  d.remove("ugmsTtl");
  d["ugmsMode"] = 4;
  assert(!settingsJson(d, s, false));
  d["ugmsMode"] = 1;
  d["ugmsPoll"] = 4;
  assert(!settingsJson(d, s, false));
  d["ugmsPoll"] = 15;
  d["ugmsHeight"] = 105;
  assert(settingsJson(d, s, false));
  d.remove("ugmsMode");
  d.remove("ugmsPoll");
  d.remove("ugmsHeight");
  assert(settingsJson(d, s, false) && s.ugmsMode == 1 && s.ugmsPoll == 15 && s.ugmsHeight == 105);
  const char *filters[] = {"[1,2,3]", "[1]", "[2]", "[3]"};
  for (int type = 0; type <= 3; ++type) {
    d["requiredSensor"] = type;
    assert(settingsJson(d, s, false) && s.requiredSensor == type);
    JsonDocument request;
    weatherTypes(request.to<JsonArray>(), s.requiredSensor);
    string types;
    serializeJson(request, types);
    assert(types == filters[type]);
  }
  d.remove("requiredSensor");
  assert(settingsJson(d, s, false) && s.requiredSensor == RequirePressure);
  for (auto invalid : {"-1", "4", "1.5", "null", "true", "\"1\""}) {
    JsonDocument bad;
    assert(!deserializeJson(bad, invalid));
    d["requiredSensor"] = bad;
    assert(!settingsJson(d, s, false));
  }
  d["requiredSensor"] = 2;
  string json;
  serializeJson(d, json);
  assert(json.find("test-only") == string::npos && json.find("not-a-real-key") == string::npos);
  d["modes"][1]["light"] = true;
  d["modes"][1]["brightness"] = 255;
  d["active"] = 1;
  d["modes"][1]["steps"][0]["source"] = 8;
  d["modes"][1]["steps"][0]["seconds"] = 99;
  d["modes"][1]["steps"][0]["enabled"] = false;
  assert(settingsJson(d, s, false) && !strcmp(s.key, "not-a-real-key") && s.active == 1 && s.modes[1].light &&
         s.modes[1].brightness == 255);
  s.modes[1].minus = 0x44ccff;
  s.modes[1].color = 0x120078;
  s.zone = 14;
  s.controlEnabled = true;
  s.pin[0] = 42;
  s.adminEnabled = false;
  assert(control::schedule(s, "06:42"));
  strcpy(s.base, "home/clock");
  auto digest = [](const uint8_t *in, size_t len) {
    uint32_t sum = 0;
    for (size_t i = 0; i < len; i++)
      sum = sum * 31u + in[i];
    return sum;
  };
  s.checksum = digest(reinterpret_cast<const uint8_t *>(&s), offsetof(Settings, checksum));
  s.order.ids[0] = 45;
  s.order.ids[1] = 54;
  s.orderChecksum = digest(reinterpret_cast<const uint8_t *>(&s), offsetof(Settings, orderChecksum));
  s.pressureHours = 3;
  s.trendChecksum = digest(reinterpret_cast<const uint8_t *>(&s), offsetof(Settings, trendChecksum));
  uint8_t stored[sizeof(Settings)];
  memcpy(stored, &s, sizeof s);
  Settings boot;
  assert(restoreSettings(boot, stored, sizeof stored, digest));
  assert(boot.pressureHours == 3);
  assert(restoreSettings(boot, stored, 1732, digest));
  assert(!boot.pressureHours && boot.order.ids[0] == 45);
  stored[1732] ^= 1;
  assert(restoreSettings(boot, stored, sizeof stored, digest) && !boot.pressureHours);
  stored[1732] ^= 1;
  assert(restoreSettings(boot, stored, sizeof stored, digest) && boot.pressureHours == 3);
  assert(boot.order.ids[0] == 45 && boot.order.ids[1] == 54);
  assert(boot.zone == 14 && boot.pin[0] == 42 && boot.active == 1 && boot.modes[1].light &&
         boot.modes[1].brightness == 255 && boot.modes[1].minus == 0x44ccff &&
         boot.modes[1].color == 0x120078 && boot.controlEnabled);
  assert(!boot.sequences[1].steps[0].enabled && boot.sequences[1].steps[0].seconds == 99 &&
         boot.sequences[1].steps[0].source == 8);
  assert(boot.requiredSensor == RequireHumidity);
  assert(boot.ugmsMode == 1 && boot.ugmsPoll == 15 && boot.ugmsHeight == 105);
  assert(restoreSettings(boot, stored, 1712, digest));
  assert(boot.order.ids[0] == 54 && boot.order.ids[1] == 45);
  stored[1712] ^= 1;
  assert(restoreSettings(boot, stored, sizeof stored, digest));
  assert(boot.order.ids[0] == 54 && !strcmp(boot.key, s.key));
  stored[1712] ^= 1;
  Settings oldV4 = s;
  oldV4.ugmsMode = oldV4.ugmsHeight = oldV4.ugmsPoll = 0;
  auto bytesV4 = reinterpret_cast<const uint8_t *>(&oldV4);
  oldV4.checksum = digest(bytesV4, offsetof(Settings, checksum));
  assert(restoreSettings(boot, bytesV4, sizeof oldV4, digest));
  assert(!boot.ugmsMode && boot.ugmsPoll == 10 && boot.requiredSensor == RequireHumidity);
  assert(!strcmp(boot.key, s.key));
  constexpr size_t v3Length = offsetof(Settings, requiredSensor);
  static_assert(v3Length == 1704, "v3 layout");
  uint8_t v3[v3Length + 4];
  memcpy(v3, stored, v3Length);
  memcpy(v3, &alarmVersion, 4);
  uint32_t v3Sum = digest(v3, v3Length);
  memcpy(v3 + v3Length, &v3Sum, 4);
  assert(restoreSettings(boot, v3, sizeof v3, digest));
  assert(boot.version == currentVersion && boot.requiredSensor == RequireTemperature);
  assert(!memcmp(v3 + 4, reinterpret_cast<const uint8_t *>(&boot) + 4, v3Length - 4));
  assert(!boot.adminEnabled && boot.alarmEnabled && boot.alarmHour == 6 && boot.alarmMinute == 42);
  assert(!restoreSettings(boot, v3, sizeof v3 - 1, digest));
  v3[v3Length] ^= 1;
  assert(!restoreSettings(boot, v3, sizeof v3, digest));
  constexpr size_t v2Length = offsetof(Settings, adminEnabled);
  static_assert(v2Length == 1700, "v2 layout");
  uint8_t previous[v2Length + 4];
  memcpy(previous, stored, v2Length);
  memcpy(previous, &sequenceVersion, 4);
  uint32_t previousSum = digest(previous, v2Length);
  memcpy(previous + v2Length, &previousSum, 4);
  assert(restoreSettings(boot, previous, sizeof previous, digest));
  assert(boot.requiredSensor == RequireTemperature);
  assert(boot.adminEnabled && !boot.alarmEnabled && boot.sequences[1].steps[0].source == 8);
  assert(control::schedule(boot, "23:59") && boot.alarmEnabled && boot.alarmHour == 23 &&
         boot.alarmMinute == 59);
  for (auto bad : {"24:00", "00:60", "7:00", "00:0t", "-1:00", "00:00:00"})
    assert(!control::schedule(boot, bad));
  int day = -1;
  constexpr uint32_t testTime = 20000u * 86400u + 19 * 3600 + 59 * 60;
  assert(!control::alarmDue(boot, testTime, 0, day));
  assert(control::alarmDue(boot, testTime, 240, day));
  assert(!control::alarmDue(boot, testTime + 5, 240, day));
  assert(control::alarmDue(boot, testTime + 8 * 3600, -240, day) == false);
  assert(control::alarmDue(boot, testTime + 86400, 240, day));
  assert(control::schedule(boot, "off") && !boot.alarmEnabled);
  previous[500] ^= 1;
  assert(!restoreSettings(boot, previous, sizeof previous, digest));
  constexpr size_t oldLength = offsetof(Settings, sequences);
  uint8_t old[oldLength + 4];
  memcpy(old, &s, oldLength);
  memcpy(old, &firstVersion, 4);
  old[offsetof(Settings, modes) + offsetof(Profile, legacySeconds) + 1] = 11;
  uint32_t oldSum = digest(old, oldLength);
  memcpy(old + oldLength, &oldSum, 4);
  assert(restoreSettings(boot, old, sizeof old, digest) && boot.version == currentVersion);
  assert(boot.requiredSensor == RequireTemperature);
  assert(boot.modes[1].light && boot.sequences[1].steps[0].source == 0 &&
         boot.sequences[0].steps[1].seconds == 11);
  old[10] ^= 1;
  assert(!restoreSettings(boot, old, sizeof old, digest));
  stored[55] ^= 1;
  Settings defaults;
  assert(!restoreSettings(defaults, stored, sizeof stored, digest) && defaults.zone == 4);
  assert(!restoreSettings(defaults, stored, sizeof stored - 1, digest));
  d["poll"] = 59;
  assert(!settingsJson(d, s, false));
  d["poll"] = 150;
  d["temperatureMode"] = 4;
  assert(!settingsJson(d, s, false));
  d["temperatureMode"] = TrimmedMean;
  d["modes"][2]["steps"][0]["seconds"] = 0;
  assert(!settingsJson(d, s, false));
  d["modes"][2]["steps"][0]["seconds"] = 240;
  d["modes"][2]["steps"][0]["source"] = 9;
  assert(!settingsJson(d, s, false));
  d["modes"][2]["steps"][0]["source"] = 2;
  assert(settingsJson(d, s, false));
  d["modes"][2]["steps"].as<JsonArray>().add<JsonObject>();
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
  char digits[7];
  Settings layout;
  auto &room = layout.feeds[0];
  strcpy(room.field, "temperature");
  room.decimals = 1;
  for (int source : {1, 4, 5}) {
    assert(tubes::decode(readingFrame(layout, source, 23.9f), digits) == 8 && !strcmp(digits, "  239 "));
    assert(tubes::decode(readingFrame(layout, source, 0), digits) == 8 && !strcmp(digits, "   00 "));
    auto below = readingFrame(layout, source, -4.9f);
    assert(tubes::decode(below, digits) == 8 && !strcmp(digits, "   49 "));
    assert(tubes::occupied(below) == 0b000110);
  }
  auto &nested = layout.feeds[3];
  strcpy(nested.field, "room.temperature");
  nested.decimals = 0;
  assert(tubes::decode(readingFrame(layout, 8, 24), digits) == 0 && !strcmp(digits, "  24  "));
  nested.decimals = 2;
  assert(tubes::decode(readingFrame(layout, 8, 24.36f), digits) == 8 && !strcmp(digits, "  2436"));
  strcpy(room.field, "power");
  assert(tubes::decode(readingFrame(layout, 5, 23.9f), digits) == 16 && !strcmp(digits, "   239"));
  assert(tubes::occupied(readingFrame(layout, 0, 0)) == 0);
  assert(tubes::occupied(readingFrame(layout, channels + 1, 0)) == 0);
  for (unsigned n = 0; n < 10; n++) {
    auto same = tubes::digits(n * 111111, 6, 0, 0x15);
    assert(tubes::decode(same, digits) == 0x2a);
    for (int j = 0; j < 6; j++)
      assert(digits[j] == '0' + int(n));
  }
  assert(tubes::decode(tubes::number(-12.3, 1, true), digits) == 8 && !strcmp(digits, "  123 "));
  auto f = tubes::digits(123456, 6);
  assert(f.slot[0] == 0xa146 && f.slot[1] == 0x2232 && f.slot[2] == 0x8403);
  cout << "Core tests passed" << endl;
}
