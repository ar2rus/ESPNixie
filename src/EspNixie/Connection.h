#pragma once
#include <stdint.h>

// Only a boot without a usable home network needs the setup portal.
// The SDK reconnects in between explicit attempts. Keep its credentials
// and STA interface alive even when the setup AP is running.
struct Connection {
  enum State { Joining, Online, Portal } state = Joining;
  enum Action { None, OpenPortal, Retry, RestartStation, Arrived, Lost };
  uint32_t since = 0, attempt = 0, drops = 0, lastGap = 0, restarts = 0;
  uint8_t retries = 0;
  bool configured = false;

  void begin(uint32_t now, bool ready) {
    configured = ready;
    state = ready ? Joining : Portal;
    since = attempt = now;
  }
  bool showCode(bool clockSet) const { return state == Portal && !clockSet; }
  // Give local HTTP, MQTT and OTA the first few seconds of a recovered
  // connection before a queued TLS request can block the main loop.
  bool weatherReady(uint32_t now) const { return !drops || now - since >= 15000; }
  Action tick(uint32_t now, bool connected, bool settingUp) {
    if (!configured || (state == Portal && settingUp))
      return None;
    if (connected) {
      if (state == Online)
        return None;
      if (drops)
        lastGap = now - since;
      since = now;
      state = Online;
      return Arrived;
    }
    if (state == Online) {
      ++drops;
      state = Joining;
      retries = 0;
      since = attempt = now;
      return Lost;
    }
    if (state == Joining && !drops && now - since >= 60000) {
      state = Portal;
      return OpenPortal;
    }
    if (now - attempt >= 30000) {
      attempt = now;
      // Rebuild a stalled station without rebooting the clock. Never
      // switch the radio off while the provisioning portal is active.
      if (state == Joining && drops && ++retries == 3) {
        retries = 0;
        ++restarts;
        return RestartStation;
      }
      return Retry;
    }
    return None;
  }
};
