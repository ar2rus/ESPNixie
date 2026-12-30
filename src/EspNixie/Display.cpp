#include <Arduino.h>
#include <SPI.h>
#include "Display.h"

namespace tubes {
constexpr uint32_t latch = 1u << 15, periodUs = 2500, cyclesUs = F_CPU / 1000000;
constexpr uint8_t horizon = 32;
struct Program {
  Frame frame[horizon];
  uint32_t next;
  uint8_t count;
  int8_t screen = -1;
  uint8_t negative = 0;
};
// Main writes the inactive bank. The ISR adopts it at the next full scan.
static Program banks[2];
static volatile uint8_t published;
static volatile uint32_t worst, late, timeouts;
static uint32_t previous;
static volatile uint8_t active;
static uint8_t slot;
static volatile uint8_t pos;

static void IRAM_ATTR scan() {
  const uint32_t now = ESP.getCycleCount();
  const uint32_t gap = now - previous;
  previous = now;
  if (gap > worst)
    worst = gap;
  if (gap > periodUs * cyclesUs * 3 / 2)
    ++late;
  if (!slot) {
    if (published != active) {
      active = published;
      pos = 0;
    }
    Program &p = banks[active];
    if (pos + 1 < p.count && int32_t(now - p.next) >= 0) {
      ++pos;
      p.next += F_CPU;
    }
  }
  // Exclusive HSPI. FIFO sends the low byte first, MSB first within each byte.
  if (SPI1CMD & SPIBUSY) {
    ++timeouts;
    return;
  }
  GPOC = latch;
  SPI1W0 = banks[active].frame[pos].slot[slot];
  SPI1CMD |= SPIBUSY;
  // 16 bits at 20 MHz take 0.8 us. Never wait indefinitely inside an
  // interrupt or latch a partial word. Retry this slot on the next tick.
  const uint32_t start = ESP.getCycleCount();
  while (SPI1CMD & SPIBUSY) {
    if (ESP.getCycleCount() - start >= 20 * cyclesUs) {
      ++timeouts;
      return;
    }
  }
  GPOS = latch;
  if (++slot == 3)
    slot = 0;
}
void begin() {
  pinMode(15, OUTPUT);
  SPI.begin();
  SPI.beginTransaction(SPISettings(20000000, MSBFIRST, SPI_MODE0));
  SPI1U1 = (15u << SPILMOSI) | (15u << SPILMISO);
  previous = ESP.getCycleCount();
  timer1_isr_init();
  timer1_attachInterrupt(scan);
  timer1_enable(TIM_DIV16, TIM_EDGE, TIM_LOOP);
  timer1_write(periodUs * 5);
}

static Program &prepare() {
  // Callers check that the ISR has switched to the last published bank.
  return banks[published ^ 1];
}
static void publish() {
  __asm__ __volatile__("" ::: "memory");
  published ^= 1;
}
Snapshot snapshot() {
  // Only the main loop writes banks. Hold the scan cursor stable for the copy.
  noInterrupts();
  const auto &p = banks[active];
  Snapshot result{p.frame[pos], p.screen, p.negative};
  interrupts();
  return result;
}
void show(Frame frame, int8_t screen, uint8_t negative) {
  if (active != published)
    return;
  auto &p = prepare();
  p.frame[0] = frame;
  p.count = 1;
  p.screen = screen;
  p.negative = negative;
  publish();
}
void clock(uint32_t seconds, uint32_t remaining, bool blink) {
  const uint32_t next = ESP.getCycleCount() + remaining * cyclesUs;
  if (active != published)
    return;
  auto &p = prepare();
  p.next = next;
  p.count = horizon;
  p.screen = 0;
  p.negative = 0;
  for (auto &frame : p.frame) {
    uint32_t value = (seconds / 3600) * 10000 + (seconds / 60 % 60) * 100 + seconds % 60;
    frame = digits(value, 6, 0, (!blink || (seconds & 1)) ? 0x15 : 0);
    seconds = (seconds + 1) % 86400;
  }
  publish();
}
uint32_t peakUs() { return worst / cyclesUs; }
uint32_t lateCount() { return late; }
uint32_t timeoutCount() { return timeouts; }
void resetPeak() { worst = 0; }
} // namespace tubes
