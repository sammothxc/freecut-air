// Minimal AVR serial (ISP) programmer for the cutter's ATmega1281, bit-banged
// over J5: PDO (MISO), PDI (MOSI), SCK and RESET. On the ATmega1281 the ISP
// data lines are PDI/PDO, which double as UART0, so the caller must stop the
// UART before begin() and restart it after end().
#pragma once
#include <Arduino.h>
#include <functional>

namespace avr {

static const uint32_t ATMEGA1281_SIGNATURE = 0x1E9704;
static const uint32_t FLASH_BYTES = 128UL * 1024;  // 64 K words
static const uint16_t PAGE_WORDS = 128;
static const uint16_t PAGE_BYTES = PAGE_WORDS * 2;

struct Fuses {
  uint8_t low, high, extended, lock;
};

class Isp {
 public:
  Isp(int miso, int mosi, int sck, int rst) : miso_(miso), mosi_(mosi), sck_(sck), rst_(rst) {}

  // Holds the ATmega in reset and enters programming mode. Returns false if
  // the chip never answers (wiring, power, or a disabled SPIEN fuse).
  bool begin();
  // Releases SCK/PDI and then RESET, letting the ATmega boot.
  void end();

  uint32_t signature();
  Fuses fuses();
  void chipErase();
  // Load one page buffer and commit it. `data` is PAGE_BYTES long.
  void writePage(uint32_t byteAddr, const uint8_t *data);
  void readPage(uint32_t byteAddr, uint8_t *out);

 private:
  uint8_t transfer(uint8_t b);
  uint8_t command(uint8_t a, uint8_t b, uint8_t c, uint8_t d);
  void waitReady();
  void holdReset();
  void releaseReset();

  int miso_, mosi_, sck_, rst_;
};

// Intel HEX reader. Calls `onData(byteAddr, data, len)` for each data record.
// Returns false and sets `err` on a malformed file, a bad checksum, or data
// outside the ATmega1281's flash.
bool parseHex(Stream &in, const std::function<void(uint32_t, const uint8_t *, uint8_t)> &onData, String &err);

}  // namespace avr
