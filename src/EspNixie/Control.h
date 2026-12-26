#pragma once
#include "Settings.h"
#include <stdlib.h>

namespace control {
inline const char *mode(int id) {
  static const char *const names[] = {"clock", "t",     "h",      "p",     "i",         "mqtt1", "mqtt2",
                                      "mqtt3", "mqtt4", "number", "alarm", "stopwatch", "timer"};
  return id >= 0 && id < 13 ? names[id] : "auto";
}
inline bool number(const char *text, unsigned limit, unsigned &value) {
  if (!text || !*text || strlen(text) > 8)
    return false;
  value = 0;
  while (*text) {
    char c = *text++;
    if (c < '0' || c > '9')
      return false;
    value = value * 10 + c - '0';
    if (value > limit)
      return false;
  }
  return true;
}
inline bool alarmDue(const Settings &cfg, uint32_t epoch, int offset, int &lastDay) {
  const uint32_t wall = epoch + offset * 60;
  int day = wall / 86400;
  if (!cfg.alarmEnabled || day == lastDay ||
      wall / 60 % 1440 != unsigned(cfg.alarmHour * 60 + cfg.alarmMinute))
    return false;
  lastDay = day;
  return true;
}
inline bool schedule(Settings &cfg, const char *s) {
  if (!strcmp(s, "off")) {
    cfg.alarmEnabled = false;
    return true;
  }
  if (strlen(s) != 5 || s[2] != ':' || strspn(s, "0123456789") != 2 || strspn(s + 3, "0123456789") != 2)
    return false;
  unsigned h = (s[0] - '0') * 10 + s[1] - '0', m = (s[3] - '0') * 10 + s[4] - '0';
  if (h > 23 || m > 59)
    return false;
  cfg.alarmHour = h;
  cfg.alarmMinute = m;
  cfg.alarmEnabled = true;
  return true;
}
inline bool color(const char *s, uint32_t &result) {
  if (*s == '#')
    ++s;
  if (strlen(s) != 6 || strspn(s, "0123456789abcdefABCDEF") != 6)
    return false;
  result = strtoul(s, nullptr, 16);
  return true;
}
struct Command {
  char name[17], value[33];
};
class Queue {
  Command list[6]{};
  uint8_t head = 0, count = 0;

public:
  bool push(const char *name, const char *value, bool retained) {
    if (retained || !*name || !*value || strlen(name) > 16 || strlen(value) > 32 ||
        strspn(name, "abcdefghijklmnopqrstuvwxyz") != strlen(name) || count == 6)
      return false;
    auto &c = list[(head + count) % 6];
    strcpy(c.name, name);
    strcpy(c.value, value);
    ++count;
    return true;
  }
  bool pop(Command &cmd) {
    if (!count)
      return false;
    cmd = list[head];
    head = (head + 1) % 6;
    --count;
    return true;
  }
  void clear() { count = 0; }
};
bool run(const char *name, const char *value);
void state(JsonDocument &doc);
} // namespace control
