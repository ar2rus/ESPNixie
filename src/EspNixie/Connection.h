#pragma once
#include <stdint.h>

// Only a boot without a usable home network needs the setup portal.
// The SDK reconnects in between explicit attempts. Keep its credentials
// and STA interface alive even when the setup AP is running.
struct Connection {
  enum State { Joining, Online, Portal } state = Joining;
  enum Action { None, OpenPortal, Retry, Arrived, Lost };
  uint32_t since = 0, attempt = 0, drops = 0, lastGap = 0;
  bool configured = false;

  void begin(uint32_t now, bool ready) {
    configured = ready;
    state = ready ? Joining : Portal;
    since = attempt = now;
  }
  bool showCode(bool clockSet) const { return state == Portal && !clockSet; }
  Action tick(uint32_t now, bool connected, bool settingUp) {
    if (!configured || (state == Portal && settingUp))
      return None;
    if (connected) {
      if (state == Online)
        return None;
      if (drops)
        lastGap = now - since;
      state = Online;
      return Arrived;
    }
    if (state == Online) {
      ++drops;
      state = Joining;
      since = attempt = now;
      return Lost;
    }
    if (state == Joining && !drops && now - since >= 60000) {
      state = Portal;
      return OpenPortal;
    }
    if (now - attempt >= 30000) {
      attempt = now;
      return Retry;
    }
    return None;
  }
};
