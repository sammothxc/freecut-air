#include "avr_isp.h"

namespace avr {

// ~50 kHz SCK: well under the ATmega's f_cpu/4 limit, and slow enough for the
// level shifter's pull-ups and a length of ribbon cable.
static const uint32_t HALF_BIT_US = 10;

// RESET is driven open-drain: pulled low to reset, otherwise left as an input
// so the cutter's own pull-up holds it high. The ESP32 never drives it high.
void Isp::holdReset() {
  digitalWrite(rst_, LOW);
  pinMode(rst_, OUTPUT);
}

void Isp::releaseReset() { pinMode(rst_, INPUT); }

uint8_t Isp::transfer(uint8_t out) {
  uint8_t in = 0;
  for (int bit = 7; bit >= 0; bit--) {
    digitalWrite(mosi_, (out >> bit) & 1);
    delayMicroseconds(HALF_BIT_US);
    digitalWrite(sck_, HIGH);
    in = (in << 1) | (digitalRead(miso_) & 1);
    delayMicroseconds(HALF_BIT_US);
    digitalWrite(sck_, LOW);
  }
  return in;
}

uint8_t Isp::command(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  transfer(a);
  transfer(b);
  transfer(c);
  return transfer(d);
}

void Isp::waitReady() {
  uint32_t start = millis();
  while (command(0xF0, 0x00, 0x00, 0x00) & 1) {
    if (millis() - start > 100) break;  // datasheet worst case is ~10 ms
  }
}

bool Isp::begin() {
  pinMode(miso_, INPUT);
  digitalWrite(sck_, LOW);
  pinMode(sck_, OUTPUT);
  digitalWrite(mosi_, LOW);
  pinMode(mosi_, OUTPUT);
  holdReset();
  delay(25);

  // If SCK wasn't low when reset was asserted, the ATmega needs a positive
  // pulse on RESET before it will sync (datasheet "Serial Programming
  // Algorithm"). Retry a few times with that pulse.
  for (int attempt = 0; attempt < 4; attempt++) {
    transfer(0xAC);
    transfer(0x53);
    uint8_t echo = transfer(0x00);
    transfer(0x00);
    if (echo == 0x53) return true;
    releaseReset();
    delayMicroseconds(100);
    holdReset();
    delay(25);
  }
  end();
  return false;
}

void Isp::end() {
  pinMode(sck_, INPUT);
  pinMode(mosi_, INPUT);
  releaseReset();
}

uint32_t Isp::signature() {
  uint32_t sig = 0;
  for (uint8_t i = 0; i < 3; i++) sig = (sig << 8) | command(0x30, 0x00, i, 0x00);
  return sig;
}

Fuses Isp::fuses() {
  Fuses f;
  f.low = command(0x50, 0x00, 0x00, 0x00);
  f.high = command(0x58, 0x08, 0x00, 0x00);
  f.extended = command(0x50, 0x08, 0x00, 0x00);
  f.lock = command(0x58, 0x00, 0x00, 0x00);
  return f;
}

void Isp::chipErase() {
  command(0xAC, 0x80, 0x00, 0x00);
  delay(10);
  waitReady();
}

void Isp::writePage(uint32_t byteAddr, const uint8_t *data) {
  for (uint16_t w = 0; w < PAGE_WORDS; w++) {
    command(0x40, 0x00, w, data[w * 2]);      // low byte must be loaded first
    command(0x48, 0x00, w, data[w * 2 + 1]);  // then high
  }
  uint16_t wordAddr = byteAddr / 2;
  command(0x4C, wordAddr >> 8, wordAddr & 0xFF, 0x00);
  waitReady();
}

void Isp::readPage(uint32_t byteAddr, uint8_t *out) {
  uint16_t wordAddr = byteAddr / 2;
  for (uint16_t w = 0; w < PAGE_WORDS; w++, wordAddr++) {
    out[w * 2] = command(0x20, wordAddr >> 8, wordAddr & 0xFF, 0x00);
    out[w * 2 + 1] = command(0x28, wordAddr >> 8, wordAddr & 0xFF, 0x00);
  }
}

static int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

bool parseHex(Stream &in, const std::function<void(uint32_t, const uint8_t *, uint8_t)> &onData, String &err) {
  uint32_t base = 0;
  int lineNo = 0;
  char line[600];
  while (in.available()) {
    size_t n = in.readBytesUntil('\n', line, sizeof line - 1);
    line[n] = 0;
    lineNo++;
    while (n && (line[n - 1] == '\r' || line[n - 1] == ' ')) line[--n] = 0;
    if (n == 0) continue;
    if (line[0] != ':' || n < 11 || (n - 1) % 2) {
      err = "not an Intel HEX file (line " + String(lineNo) + ")";
      return false;
    }
    uint8_t rec[255 + 5];  // count, address (2), type, up to 255 data bytes, checksum
    size_t len = (n - 1) / 2;
    if (len > sizeof rec) {
      err = "record too long on line " + String(lineNo);
      return false;
    }
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) {
      int hi = hexDigit(line[1 + i * 2]), lo = hexDigit(line[2 + i * 2]);
      if (hi < 0 || lo < 0) {
        err = "bad hex digit on line " + String(lineNo);
        return false;
      }
      rec[i] = hi << 4 | lo;
      sum += rec[i];
    }
    uint8_t count = rec[0];
    if (len != (size_t)count + 5 || sum != 0) {
      err = "checksum or length error on line " + String(lineNo);
      return false;
    }
    uint16_t addr = rec[1] << 8 | rec[2];
    switch (rec[3]) {
      case 0x00: {
        uint32_t a = base + addr;
        if (a + count > FLASH_BYTES) {
          err = "data past the end of the ATmega1281's flash";
          return false;
        }
        onData(a, rec + 4, count);
        break;
      }
      case 0x01: return true;
      case 0x02: base = (uint32_t)(rec[4] << 8 | rec[5]) << 4; break;
      case 0x04: base = (uint32_t)(rec[4] << 8 | rec[5]) << 16; break;
      default: break;  // start-address records don't matter for flashing
    }
  }
  err = "file ends without an end-of-file record";
  return false;
}

}  // namespace avr
