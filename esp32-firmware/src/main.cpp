// Freecut Air WiFi bridge.
//
// Serves a web page for uploading .fcj jobs (docs/fcj-format.md), checks them,
// and streams the HPGL body to the cutter's ATmega UART0 (via J5) at 9600 baud,
// honouring its XON/XOFF flow control. With SCK and RESET wired too, it also
// programs the ATmega's flash over ISP from an uploaded .hex. The bridge's
// own firmware updates over WiFi too: a .bin from the web page, or ArduinoOTA
// (pio run -e supermini_s3_ota -t upload).

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <mbedtls/sha256.h>

#include <map>
#include <mutex>
#include <vector>

#include "avr_isp.h"
#include "web_ui.h"

#define BRIDGE_VERSION "Freecut Air bridge v0.1.0"

#ifndef CUTTER_RX_PIN
#define CUTTER_RX_PIN 11
#endif
#ifndef CUTTER_TX_PIN
#define CUTTER_TX_PIN 12
#endif
#ifndef CUTTER_SCK_PIN
#define CUTTER_SCK_PIN 3
#endif
#ifndef CUTTER_RST_PIN
#define CUTTER_RST_PIN 2
#endif

static const uint32_t CUTTER_BAUD = 9600;
static const uint8_t XON = 0x11, XOFF = 0x13;
// The ATmega sends XOFF with 96 of its 128 receive bytes used, so at most 32
// more may arrive. Sending in chunks of 16 and waiting for each to leave the
// UART keeps us well inside that even if XOFF lands mid-chunk.
static const size_t CHUNK = 16;
static const size_t MAX_HEADER = 4096;
static const char *JOB_PATH = "/job.fcj";
static const char *TMP_PATH = "/upload.tmp";
static const char *FW_PATH = "/cutter.hex";
static const char *FW_TMP_PATH = "/cutter.tmp";
static const char *BACKUP_PATH = "/cutter-backup.hex";
static const char *HOSTNAME = "freecut";
static const char *SETUP_AP = "Freecut-Setup";

enum class State : uint8_t { Empty, Ready, Cutting, Done, Stopped };
static const char *stateName(State s) {
  switch (s) {
    case State::Empty: return "empty";
    case State::Ready: return "ready";
    case State::Cutting: return "cutting";
    case State::Done: return "done";
    case State::Stopped: return "stopped";
  }
  return "?";
}

struct Job {
  String meta;          // header JSON, as uploaded
  uint32_t bodyOffset;  // first byte of the body in the file
  uint32_t bodyBytes;
};

static WebServer server(80);
static TaskHandle_t cutterTaskHandle = nullptr;
static HardwareSerial &cutter = Serial1;
static Job job;
static volatile State state = State::Empty;
static volatile uint32_t sentBytes = 0;
static volatile bool cutterPaused = false;
static volatile bool startRequested = false;
static volatile bool stopRequested = false;
// Stop finishes the command being sent, lifts the blade where it is, and
// remembers where it got to so Resume can carry on from the same byte.
static volatile uint32_t resumeAt = 0;   // body offset to resume from; 0 = nothing to resume
static volatile uint32_t startFrom = 0;  // body offset the next start begins at
static bool apMode = false;

// Programming the cutter's ATmega over ISP. Run by the cutter task, since it
// has to take the UART pins.
enum class IspOp : uint8_t { None, Check, Flash, Backup };
static volatile IspOp ispRequested = IspOp::None;
static volatile bool ispRunning = false;
struct IspStatus {
  String state = "idle";  // idle, working, ok, error
  String message;
  uint32_t done = 0, total = 0;
};
static IspStatus ispStatus;
static std::mutex ispMux;

static void setIsp(const char *state, const String &message, uint32_t done = 0, uint32_t total = 0) {
  std::lock_guard<std::mutex> lock(ispMux);
  ispStatus.state = state;
  ispStatus.message = message;
  ispStatus.done = done;
  ispStatus.total = total;
}

// Text the cutter has printed (boot banner, messages), last LOG_SIZE bytes.
static const size_t LOG_SIZE = 512;
static char cutterLog[LOG_SIZE];
static size_t logHead = 0, logLen = 0;
static portMUX_TYPE logMux = portMUX_INITIALIZER_UNLOCKED;

static void logByte(uint8_t c) {
  if (c == '\r') return;
  if (c == '\f') {  // the cutter's firmware clears the screen as it starts: drop stale output
    portENTER_CRITICAL(&logMux);
    logHead = logLen = 0;
    portEXIT_CRITICAL(&logMux);
    return;
  }
  if (c != '\n' && (c < 0x20 || c > 0x7e)) c = '?';
  portENTER_CRITICAL(&logMux);
  cutterLog[logHead] = (char)c;
  logHead = (logHead + 1) % LOG_SIZE;
  if (logLen < LOG_SIZE) logLen++;
  portEXIT_CRITICAL(&logMux);
}

static String readLog() {
  char copy[LOG_SIZE + 1];
  portENTER_CRITICAL(&logMux);
  size_t start = (logHead + LOG_SIZE - logLen) % LOG_SIZE;
  for (size_t i = 0; i < logLen; i++) copy[i] = cutterLog[(start + i) % LOG_SIZE];
  copy[logLen] = 0;
  portEXIT_CRITICAL(&logMux);
  return String(copy);
}

// ------------------------------------------------------------------ cutter

// Talks to the ATmega over ISP. Holds it in reset throughout, so the cutter
// stops and restarts afterwards. Nothing is erased until the chip has
// answered with the right signature and the whole .hex has parsed.
static void runIsp(IspOp op) {
  setIsp("working", "Connecting to the ATmega...");
  cutter.end();
  avr::Isp isp(CUTTER_RX_PIN, CUTTER_TX_PIN, CUTTER_SCK_PIN, CUTTER_RST_PIN);
  auto finish = [&](const char *st, const String &msg, uint32_t done = 0, uint32_t total = 0) {
    isp.end();  // releases RESET; the ATmega boots
    cutter.begin(CUTTER_BAUD, SERIAL_8N1, CUTTER_RX_PIN, CUTTER_TX_PIN);  // in time for its banner
    setIsp(st, msg, done, total);
  };

  if (!isp.begin()) {
    finish("error", "No answer from the ATmega. Check the J5 wiring (PDO, PDI, SCK, RST, GND) "
                    "and that the cutter is plugged in. Nothing was changed.");
    return;
  }
  uint32_t sig = isp.signature();
  avr::Fuses fz = isp.fuses();
  char info[120];
  snprintf(info, sizeof info, "signature 0x%06lX, fuses low 0x%02X high 0x%02X extended 0x%02X, lock 0x%02X",
           (unsigned long)sig, fz.low, fz.high, fz.extended, fz.lock);
  if (sig != avr::ATMEGA1281_SIGNATURE) {
    finish("error", String("Unexpected chip (") + info + "); expected 0x1E9704 for an ATmega1281. Nothing was changed.");
    return;
  }
  if (op == IspOp::Check) {
    finish("ok", String("Connected to the ATmega1281: ") + info + ".");
    return;
  }
  if (op == IspOp::Backup) {
    // Every page is read twice and must match, so a glitch on the bit-banged
    // link can't slip into the backup. Erased (all 0xFF) pages are left out.
    LittleFS.remove(BACKUP_PATH);
    File out = LittleFS.open(BACKUP_PATH, "w");
    if (!out) { finish("error", "Could not create the backup file. Nothing was changed."); return; }
    auto record = [&](uint8_t type, uint16_t addr, const uint8_t *d, uint8_t n) {
      uint8_t sum = n + (addr >> 8) + (addr & 0xFF) + type;
      char line[48];
      int k = snprintf(line, sizeof line, ":%02X%04X%02X", n, addr, type);
      for (uint8_t i = 0; i < n; i++) { k += snprintf(line + k, sizeof line - k, "%02X", d[i]); sum += d[i]; }
      snprintf(line + k, sizeof line - k, "%02X\n", (uint8_t)-sum);
      out.print(line);
    };
    const uint32_t pagesTotal = avr::FLASH_BYTES / avr::PAGE_BYTES;
    uint8_t a[avr::PAGE_BYTES], b[avr::PAGE_BYTES];
    uint32_t used = 0, segment = UINT32_MAX;
    for (uint32_t page = 0; page < pagesTotal; page++) {
      uint32_t addr = page * avr::PAGE_BYTES;
      bool same = false;
      for (int attempt = 0; attempt < 3 && !same; attempt++) {
        isp.readPage(addr, a);
        isp.readPage(addr, b);
        same = memcmp(a, b, sizeof a) == 0;
      }
      if (!same) {
        out.close();
        LittleFS.remove(BACKUP_PATH);
        char msg[120];
        snprintf(msg, sizeof msg, "Reads of 0x%05lX kept disagreeing; check the wiring. Nothing was changed.", (unsigned long)addr);
        finish("error", msg, page, pagesTotal);
        return;
      }
      bool erased = true;
      for (uint8_t v : a) if (v != 0xFF) { erased = false; break; }
      if (!erased) {
        used++;
        if (addr >> 16 != segment) {
          segment = addr >> 16;
          uint8_t ext[2] = {(uint8_t)(segment >> 8), (uint8_t)segment};
          record(0x04, 0, ext, 2);
        }
        for (uint16_t i = 0; i < avr::PAGE_BYTES; i += 16) record(0x00, (addr + i) & 0xFFFF, a + i, 16);
      }
      setIsp("working", "Reading flash...", page + 1, pagesTotal);
      if (page % 8 == 0) vTaskDelay(1);
    }
    record(0x01, 0, nullptr, 0);
    out.close();
    finish("ok", String("Backed up ") + used * avr::PAGE_BYTES / 1024 + " KB of flash (" + info +
                 "). Download it and keep it: flashing it back restores the cutter exactly as it is now.",
           pagesTotal, pagesTotal);
    return;
  }

  // Build every page in memory first so a bad file can't leave the chip half-erased.
  std::map<uint32_t, std::vector<uint8_t>> pages;
  String err;
  File f = LittleFS.open(FW_PATH, "r");
  bool parsed = f && avr::parseHex(f, [&](uint32_t addr, const uint8_t *data, uint8_t len) {
    for (uint8_t i = 0; i < len; i++, addr++) {
      auto &page = pages[addr & ~(uint32_t)(avr::PAGE_BYTES - 1)];
      if (page.empty()) page.assign(avr::PAGE_BYTES, 0xFF);
      page[addr % avr::PAGE_BYTES] = data[i];
    }
  }, err);
  f.close();
  if (!parsed || pages.empty()) {
    finish("error", "Firmware file problem: " + (parsed ? String("no data") : err) + ". Nothing was changed.");
    return;
  }

  uint32_t total = pages.size() * 2, done = 0;
  setIsp("working", "Erasing...", done, total);
  isp.chipErase();
  setIsp("working", "Writing...", done, total);
  for (auto &p : pages) {
    isp.writePage(p.first, p.second.data());
    setIsp("working", "Writing...", ++done, total);
    vTaskDelay(1);  // let the web server answer status polls
  }
  setIsp("working", "Verifying...", done, total);
  uint8_t readBack[avr::PAGE_BYTES];
  for (auto &p : pages) {
    isp.readPage(p.first, readBack);
    if (memcmp(readBack, p.second.data(), avr::PAGE_BYTES) != 0) {
      char msg[120];
      snprintf(msg, sizeof msg, "Verify failed at 0x%05lX. Flash again; if it keeps failing, check the wiring.",
               (unsigned long)p.first);
      finish("error", msg, done, total);
      return;
    }
    setIsp("working", "Verifying...", ++done, total);
    vTaskDelay(1);
  }
  finish("ok", "Flashed and verified " + String(pages.size() * avr::PAGE_BYTES / 1024.0, 1) +
               " KB. The cutter has restarted.", done, total);
}

// Owns the cutter UART and, while cutting, the job file. Web handlers only
// set startRequested / stopRequested.
// Follows the HPGL being sent, so a stop knows whether it's between
// commands and where the blade is.
struct HpglTracker {
  char cmd[24];
  size_t len = 0;
  long x = -1, y = -1;  // last position sent in a complete PU/PD
  void reset() { len = 0; x = y = -1; }
  bool atBoundary() const { return len == 0; }
  void feed(uint8_t c) {
    if (c == ';') {
      cmd[len] = 0;
      long a, b;
      if (len > 2 && (cmd[0] == 'P') && (cmd[1] == 'U' || cmd[1] == 'D') && sscanf(cmd + 2, "%ld,%ld", &a, &b) == 2) {
        x = a;
        y = b;
      }
      len = 0;
    } else if (c != '\n' && c != '\r' && c != ' ') {
      if (len < sizeof cmd - 1) cmd[len++] = (char)c;
    }
  }
};

static void cutterTask(void *) {
  File f;
  uint8_t buf[CHUNK];
  HpglTracker hpgl;
  for (;;) {
    while (cutter.available()) {
      int c = cutter.read();
      if (c == XOFF) cutterPaused = true;
      else if (c == XON) cutterPaused = false;
      else logByte((uint8_t)c);
    }

    if (ispRequested != IspOp::None && state != State::Cutting) {
      IspOp op = ispRequested;
      ispRequested = IspOp::None;
      runIsp(op);
      ispRunning = false;
      continue;
    }

    if (startRequested) {
      startRequested = false;
      f = LittleFS.open(JOB_PATH, "r");
      uint32_t from = startFrom < job.bodyBytes ? startFrom : 0;
      if (f && f.seek(job.bodyOffset + from)) {
        sentBytes = from;
        resumeAt = 0;
        // On a resume the cutter may be mid-command, so position is unknown
        // until the next complete PU/PD.
        hpgl.reset();
        cutterPaused = false;
        stopRequested = false;
        state = State::Cutting;
      } else {
        f.close();
        Serial.println("could not open job file");
      }
    }

    if (state == State::Cutting) {
      if (stopRequested && hpgl.atBoundary()) {
        // Between commands: lift the blade in place (a bare PU; is ignored by
        // the firmware) and remember where to resume.
        if (hpgl.x >= 0) {
          char pu[32];
          snprintf(pu, sizeof pu, "PU%ld,%ld;\n", hpgl.x, hpgl.y);
          cutter.print(pu);
          cutter.flush();
        }
        stopRequested = false;
        resumeAt = sentBytes < job.bodyBytes ? sentBytes : 0;
        f.close();
        state = State::Stopped;
      } else if (!cutterPaused) {
        // Normally 16-byte chunks; while stopping, single bytes up to the end
        // of the current command.
        size_t n = f.read(buf, stopRequested ? 1 : CHUNK);
        if (n == 0) {
          f.close();
          stopRequested = false;
          state = State::Done;
        } else {
          cutter.write(buf, n);
          cutter.flush();  // wait until it has left the UART
          for (size_t i = 0; i < n; i++) hpgl.feed(buf[i]);
          sentBytes += n;
        }
        continue;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

// --------------------------------------------------------------------- jobs

static String hex(const uint8_t *b, size_t n) {
  static const char *digits = "0123456789abcdef";
  String s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; i++) {
    s += digits[b[i] >> 4];
    s += digits[b[i] & 15];
  }
  return s;
}

// Check an uploaded file against docs/fcj-format.md. On success fills `out`.
static bool validateJob(const char *path, Job &out, String &err) {
  File f = LittleFS.open(path, "r");
  if (!f) { err = "upload missing"; return false; }
  size_t total = f.size();

  String head;
  int c;
  while ((c = f.read()) >= 0 && c != '\n') {
    if (head.length() >= MAX_HEADER) { err = "not an FCJ file (no header line)"; return false; }
    head += (char)c;
  }
  if (c != '\n') { err = "not an FCJ file (no header line)"; return false; }
  uint32_t bodyOffset = head.length() + 1;
  if (head.endsWith("\r")) head.remove(head.length() - 1);
  if (!head.startsWith("FCJ1 ") || !head.endsWith(";")) { err = "not an FCJ1 file"; return false; }
  String meta = head.substring(5, head.length() - 1);

  JsonDocument doc;
  if (deserializeJson(doc, meta)) { err = "header is not valid JSON"; return false; }
  uint32_t bodyBytes = total - bodyOffset;
  if (doc["body_bytes"].as<uint32_t>() != bodyBytes) {
    err = "file is truncated or edited (body size does not match header)";
    return false;
  }
  int speed = doc["speed"] | 0, pressure = doc["pressure"] | 0;
  if (speed < 1 || speed > 9 || pressure < 1 || pressure > 10) {
    err = "speed or pressure out of range";
    return false;
  }

  const char *want = doc["body_sha256"];
  if (want) {
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    uint8_t buf[512];
    size_t n;
    while ((n = f.read(buf, sizeof buf)) > 0) mbedtls_sha256_update(&ctx, buf, n);
    uint8_t digest[32];
    mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);
    if (hex(digest, 32) != want) { err = "checksum mismatch: file is corrupt or edited"; return false; }
  }

  out.meta = meta;
  out.bodyOffset = bodyOffset;
  out.bodyBytes = bodyBytes;
  return true;
}

static void loadSavedJob() {
  if (!LittleFS.exists(JOB_PATH)) return;
  String err;
  if (validateJob(JOB_PATH, job, err)) state = State::Ready;
  else LittleFS.remove(JOB_PATH);
}

// ---------------------------------------------------------------------- web

static void sendJson(int code, JsonDocument &doc) {
  String body;
  serializeJson(doc, body);
  server.send(code, "application/json", body);
}

static void sendError(int code, const String &msg) {
  JsonDocument doc;
  doc["error"] = msg;
  sendJson(code, doc);
}

static volatile bool updating = false;      // bridge firmware being written
static volatile uint32_t restartAt = 0;     // millis() to restart at, 0 = never

static bool busy() { return state == State::Cutting || startRequested || ispRunning || updating; }

static File uploadFile;
static bool uploadRejected = false;

static void handleUploadData() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    uploadRejected = busy();
    if (!uploadRejected) uploadFile = LittleFS.open(TMP_PATH, "w");
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (uploadFile && uploadFile.write(up.buf, up.currentSize) != up.currentSize) {
      uploadFile.close();
      LittleFS.remove(TMP_PATH);
      uploadRejected = true;
    }
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (uploadFile) uploadFile.close();
  }
}

static void handleUploadDone() {
  if (uploadRejected) {
    sendError(busy() ? 409 : 507, busy() ? "the cutter is busy (cutting or being flashed)" : "out of storage space");
    return;
  }
  Job candidate;
  String err;
  if (!validateJob(TMP_PATH, candidate, err)) {
    LittleFS.remove(TMP_PATH);
    sendError(400, err);
    return;
  }
  LittleFS.remove(JOB_PATH);
  LittleFS.rename(TMP_PATH, JOB_PATH);
  job = candidate;
  state = State::Ready;
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(200, doc);
}

static File fwFile;
static bool fwRejected = false;

static void handleFirmwareData() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    fwRejected = ispRunning;
    if (!fwRejected) fwFile = LittleFS.open(FW_TMP_PATH, "w");
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (fwFile && fwFile.write(up.buf, up.currentSize) != up.currentSize) {
      fwFile.close();
      LittleFS.remove(FW_TMP_PATH);
      fwRejected = true;
    }
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (fwFile) fwFile.close();
  }
}

// Stores and checks an uploaded .hex. Flashing is a separate request so the
// page can ask for confirmation in between.
static void handleFirmwareUploadDone() {
  if (fwRejected) { sendError(409, "the cutter is being flashed"); return; }
  File f = LittleFS.open(FW_TMP_PATH, "r");
  uint32_t bytes = 0, top = 0;
  String err;
  bool ok = f && avr::parseHex(f, [&](uint32_t addr, const uint8_t *, uint8_t len) {
    bytes += len;
    top = max(top, addr + len);
  }, err);
  f.close();
  if (!ok || bytes == 0) {
    LittleFS.remove(FW_TMP_PATH);
    sendError(400, ok ? "the file has no data" : err);
    return;
  }
  LittleFS.remove(FW_PATH);
  LittleFS.rename(FW_TMP_PATH, FW_PATH);
  JsonDocument doc;
  doc["ok"] = true;
  doc["bytes"] = bytes;
  doc["top"] = top;
  sendJson(200, doc);
}

// Bridge firmware update from the web page: the .bin streams straight into
// the spare OTA slot, which only becomes the boot slot if it checks out.
static String updateError;

static void handleUpdateData() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    updateError = busy() ? "the cutter is busy (cutting or being flashed)" : "";
    if (updateError.isEmpty()) {
      updating = true;
      if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) updateError = Update.errorString();
    }
  } else if (up.status == UPLOAD_FILE_WRITE && updating && updateError.isEmpty()) {
    if (up.totalSize == 0 && up.currentSize && up.buf[0] != 0xE9) {
      updateError = "not an ESP32 firmware .bin (use firmware.bin from the build)";
      Update.abort();
    } else if (Update.write(up.buf, up.currentSize) != up.currentSize) {
      updateError = Update.errorString();
      Update.abort();
    }
  } else if (up.status == UPLOAD_FILE_END && updating && updateError.isEmpty()) {
    if (!Update.end(true)) updateError = Update.errorString();
  } else if (up.status == UPLOAD_FILE_ABORTED && updating) {
    Update.abort();
    updateError = "upload interrupted";
  }
}

static void handleUpdateDone() {
  bool wasUpdating = updating;
  updating = false;
  if (!wasUpdating || !updateError.isEmpty()) {
    sendError(wasUpdating ? 400 : 409, updateError.isEmpty() ? "no firmware received" : updateError);
    return;
  }
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(200, doc);
  restartAt = millis() + 500;  // let the response go out first
}

static void startOta() {
  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setMdnsEnabled(false);  // startWifi() already runs mDNS
  ArduinoOTA.onStart([] { updating = true; });
  ArduinoOTA.onError([](ota_error_t) { updating = false; });
  ArduinoOTA.begin();
  MDNS.enableArduino(3232, false);
}

static void requestIsp(IspOp op) {
  if (busy() || ispRequested != IspOp::None) { sendError(409, "the cutter is busy (cutting or being flashed)"); return; }
  if (op == IspOp::Flash && !LittleFS.exists(FW_PATH)) { sendError(409, "upload a .hex first"); return; }
  setIsp("working", "Starting...");
  ispRunning = true;
  ispRequested = op;
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(200, doc);
}

static void handleStatus() {
  JsonDocument doc;
  doc["state"] = stateName(state);
  doc["paused"] = state == State::Cutting && cutterPaused;
  doc["sent"] = (uint32_t)sentBytes;
  if (state == State::Stopped && resumeAt) doc["resume_at"] = (uint32_t)resumeAt;
  if (state != State::Empty) {
    doc["total"] = job.bodyBytes;
    doc["job"] = serialized(job.meta);
  }
  doc["cutter_log"] = readLog();
  doc["bridge_version"] = BRIDGE_VERSION;
  doc["reset_reason"] = (int)esp_reset_reason();  // 1 power-on, 3 software, 4 panic, 5-7 watchdogs
  doc["uptime_s"] = millis() / 1000;
  if (cutterTaskHandle) doc["cutter_stack_free"] = uxTaskGetStackHighWaterMark(cutterTaskHandle);
  {
    std::lock_guard<std::mutex> lock(ispMux);
    JsonObject isp = doc["isp"].to<JsonObject>();
    isp["state"] = ispStatus.state;
    isp["message"] = ispStatus.message;
    isp["done"] = ispStatus.done;
    isp["total"] = ispStatus.total;
    isp["backup"] = LittleFS.exists(BACKUP_PATH);
  }
  JsonObject wifi = doc["wifi"].to<JsonObject>();
  wifi["mode"] = apMode ? "setup" : "station";
  wifi["ssid"] = apMode ? String(SETUP_AP) : WiFi.SSID();
  wifi["ip"] = (apMode ? WiFi.softAPIP() : WiFi.localIP()).toString();
  wifi["rssi"] = apMode ? 0 : WiFi.RSSI();
  sendJson(200, doc);
}

static void handleJobBody() {
  if (state == State::Empty) { sendError(404, "no job loaded"); return; }
  File f = LittleFS.open(JOB_PATH, "r");
  if (!f) { sendError(404, "no job loaded"); return; }
  server.streamFile(f, "text/plain");
  f.close();
}

static void handleCut() {
  if (state == State::Empty) { sendError(409, "no job loaded"); return; }
  if (busy()) { sendError(409, "already cutting"); return; }
  // ?from=<body byte> resumes a stopped job; Resume on the page passes resume_at.
  startFrom = server.hasArg("from") ? (uint32_t)server.arg("from").toInt() : 0;
  if (startFrom >= job.bodyBytes) { sendError(400, "resume point is past the end of the job"); return; }
  startRequested = true;
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(200, doc);
}

static void handleStop() {
  if (state == State::Cutting) stopRequested = true;
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(200, doc);
}

static void handleWifiSave() {
  String ssid = server.arg("ssid"), pass = server.arg("pass");
  if (ssid.isEmpty()) { sendError(400, "network name is required"); return; }
  Preferences prefs;
  prefs.begin("wifi", false);
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.end();
  JsonDocument doc;
  doc["ok"] = true;
  doc["host"] = String(HOSTNAME) + ".local";
  sendJson(200, doc);
  delay(500);
  ESP.restart();
}

// --------------------------------------------------------------------- wifi

static void startWifi() {
  Preferences prefs;
  prefs.begin("wifi", true);
  String ssid = prefs.getString("ssid", ""), pass = prefs.getString("pass", "");
  prefs.end();

  WiFi.setHostname(HOSTNAME);
  if (!ssid.isEmpty()) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid.c_str(), pass.c_str());
    Serial.printf("joining %s", ssid.c_str());
    for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) {
      delay(250);
      Serial.print('.');
    }
    Serial.println();
  }
  if (WiFi.status() == WL_CONNECTED) {
    WiFi.setAutoReconnect(true);
    Serial.printf("connected, http://%s.local or http://%s\n", HOSTNAME, WiFi.localIP().toString().c_str());
  } else {
    apMode = true;
    WiFi.mode(WIFI_AP);
    WiFi.softAP(SETUP_AP);
    Serial.printf("setup mode: join WiFi \"%s\", open http://%s\n", SETUP_AP, WiFi.softAPIP().toString().c_str());
  }
  MDNS.begin(HOSTNAME);
  MDNS.addService("http", "tcp", 80);
}

// -------------------------------------------------------------------- main

void setup() {
#ifdef SHIFTER_LV_PIN
  // The level shifter's 3.3 V reference can come from a GPIO: it draws ~1 mA.
  pinMode(SHIFTER_LV_PIN, OUTPUT);
  digitalWrite(SHIFTER_LV_PIN, HIGH);
#endif
  Serial.begin(115200);
  Serial.println(BRIDGE_VERSION);
  // RESET and SCK stay high-impedance unless programming: the cutter's pull-up
  // holds RESET high, and the ATmega drives SCK itself for its display.
  pinMode(CUTTER_RST_PIN, INPUT);
  pinMode(CUTTER_SCK_PIN, INPUT);
  cutter.begin(CUTTER_BAUD, SERIAL_8N1, CUTTER_RX_PIN, CUTTER_TX_PIN);

  if (!LittleFS.begin(true)) Serial.println("LittleFS mount failed");
  LittleFS.remove(TMP_PATH);
  LittleFS.remove(FW_TMP_PATH);
  loadSavedJob();

  // ISP work runs here too: the .hex parser, page buffers and LittleFS reads
  // overflowed 4 KB and reset the bridge as soon as a flash started.
  // Same priority as loop() so the two time-slice: at 2 the web server starved
  // during ISP and status polls timed out.
  xTaskCreatePinnedToCore(cutterTask, "cutter", 16384, nullptr, 1, &cutterTaskHandle, 1);

  startWifi();

  server.on("/", HTTP_GET, [] { server.send_P(200, "text/html", WEB_UI); });
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/job", HTTP_GET, handleJobBody);
  server.on("/upload", HTTP_POST, handleUploadDone, handleUploadData);
  server.on("/cut", HTTP_POST, handleCut);
  server.on("/stop", HTTP_POST, handleStop);
  server.on("/wifi", HTTP_POST, handleWifiSave);
  server.on("/firmware", HTTP_POST, handleFirmwareUploadDone, handleFirmwareData);
  server.on("/firmware/flash", HTTP_POST, [] { requestIsp(IspOp::Flash); });
  server.on("/firmware/check", HTTP_POST, [] { requestIsp(IspOp::Check); });
  server.on("/firmware/backup", HTTP_POST, [] { requestIsp(IspOp::Backup); });
  server.on("/firmware/backup", HTTP_GET, [] {
    File f = LittleFS.open(BACKUP_PATH, "r");
    if (!f) { sendError(404, "no backup yet"); return; }
    server.sendHeader("Content-Disposition", "attachment; filename=\"cutter-backup.hex\"");
    server.streamFile(f, "application/octet-stream");
    f.close();
  });
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateData);
  server.onNotFound([] { sendError(404, "not found"); });
  server.begin();
  startOta();
}

void loop() {
  server.handleClient();
  // Only answer PlatformIO's OTA invitations when idle, so an upload can never
  // cut off a job or a cutter flash part-way: espota then reports no answer.
  if (!busy() || updating) ArduinoOTA.handle();
  if (restartAt && (int32_t)(millis() - restartAt) >= 0) ESP.restart();
  delay(1);
}
