#pragma once
#include <stddef.h>
#include <stdint.h>

// StreamConstPtr's default 1 s idle timeout can expire before lwIP retransmits.
// Resume at the first unsent byte, including after a partial TCP write. Keep
// rendering while waiting for the peer and bound both idle and total time.
template <class Client, class Copy, class Clock, class Service>
bool transferBody(Client &client, size_t length, Copy copy, Clock now, Service service) {
  constexpr uint32_t idleMs = 12000, totalMs = 45000;
  const uint32_t start = now();
  uint32_t progress = start;
  size_t offset = 0;
  uint8_t bytes[536];
  while (client.connected()) {
    uint32_t t = now();
    if (t - progress >= idleMs || t - start >= totalMs)
      return false;
    if (offset == length) {
      // The server can otherwise release the last segment before its ACK.
      if (client.flush(50))
        return true;
    } else {
      int room = client.availableForWrite();
      if (room > 0) {
        size_t count = size_t(room);
        if (count > sizeof bytes)
          count = sizeof bytes;
        if (count > length - offset)
          count = length - offset;
        copy(bytes, offset, count);
        size_t sent = client.write(bytes, count);
        if (sent > count)
          return false;
        if (sent) {
          offset += sent;
          progress = now();
        }
      }
    }
    service();
  }
  return offset == length;
}
