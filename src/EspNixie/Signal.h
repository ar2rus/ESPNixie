#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// The result contains just the requested name and its strongest matching AP.
struct SignalMatch {
  char name[33]{};
  int dbm = 0;
  uint8_t channel = 0;
  bool exact = false;
  static uint8_t fold(uint8_t c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
  static bool valid(const char *s, size_t n) {
    if (!s || !n || n > 32)
      return false;
    for (size_t i = 0; i < n; ++i)
      if (uint8_t(s[i]) < 32 || s[i] == 127)
        return false;
    return true;
  }
  void consider(const char *wanted, const uint8_t *id, size_t n, int signal, uint8_t ch) {
    if (!n || n > 32 || n != strlen(wanted) || !ch || signal >= 0 || signal <= -127)
      return;
    for (size_t i = 0; i < n; ++i)
      if (fold(id[i]) != fold(wanted[i]))
        return;
    bool same = memcmp(wanted, id, n) == 0;
    if (channel && (same == exact ? signal <= dbm : exact))
      return;
    memcpy(name, id, n);
    name[n] = 0;
    channel = ch;
    dbm = signal;
    exact = same;
  }
};
