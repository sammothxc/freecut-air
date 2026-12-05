// Freecut Air WiFi bridge.
//
// Serves a web page for uploading .fcj jobs (docs/fcj-format.md), checks them,
// and streams the HPGL body to the cutter's ATmega UART0 (via J5) at 9600 baud,
// honouring its XON/XOFF flow control.

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <mbedtls/sha256.h>

#include "web_ui.h"

#ifndef CUTTER_RX_PIN
#define CUTTER_RX_PIN 5
#endif
#ifndef CUTTER_TX_PIN
#define CUTTER_TX_PIN 6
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
static HardwareSerial &cutter = Serial1;
static Job job;
static volatile State state = State::Empty;
static volatile uint32_t sentBytes = 0;
static volatile bool cutterPaused = false;
static volatile bool startRequested = false;
static volatile bool stopRequested = false;
static bool apMode = false;

// Text the cutter has printed (boot banner, messages), last LOG_SIZE bytes.
static const size_t LOG_SIZE = 512;
static char cutterLog[LOG_SIZE];
static size_t logHead = 0, logLen = 0;
static portMUX_TYPE logMux = portMUX_INITIALIZER_UNLOCKED;

static void logByte(uint8_t c) {
  if (c == '\r') return;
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

// Owns the cutter UART and, while cutting, the job file. Web handlers only
// set startRequested / stopRequested.
static void cutterTask(void *) {
  File f;
  uint8_t buf[CHUNK];
  for (;;) {
    while (cutter.available()) {
      int c = cutter.read();
      if (c == XOFF) cutterPaused = true;
      else if (c == XON) cutterPaused = false;
      else logByte((uint8_t)c);
    }

    if (startRequested) {
      startRequested = false;
      f = LittleFS.open(JOB_PATH, "r");
      if (f && f.seek(job.bodyOffset)) {
        sentBytes = 0;
        cutterPaused = false;
        stopRequested = false;
        state = State::Cutting;
      } else {
        f.close();
        Serial.println("could not open job file");
      }
    }

    if (state == State::Cutting) {
      if (stopRequested) {
        stopRequested = false;
        f.close();
        state = State::Stopped;
      } else if (!cutterPaused) {
        size_t n = f.read(buf, CHUNK);
        if (n == 0) {
          f.close();
          state = State::Done;
        } else {
          cutter.write(buf, n);
          cutter.flush();  // wait until it has left the UART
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

static bool busy() { return state == State::Cutting || startRequested; }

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
    sendError(busy() ? 409 : 507, busy() ? "a job is cutting; stop it first" : "out of storage space");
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

static void handleStatus() {
  JsonDocument doc;
  doc["state"] = stateName(state);
  doc["paused"] = state == State::Cutting && cutterPaused;
  doc["sent"] = (uint32_t)sentBytes;
  if (state != State::Empty) {
    doc["total"] = job.bodyBytes;
    doc["job"] = serialized(job.meta);
  }
  doc["cutter_log"] = readLog();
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
  Serial.begin(115200);
  cutter.begin(CUTTER_BAUD, SERIAL_8N1, CUTTER_RX_PIN, CUTTER_TX_PIN);

  if (!LittleFS.begin(true)) Serial.println("LittleFS mount failed");
  LittleFS.remove(TMP_PATH);
  loadSavedJob();

  xTaskCreatePinnedToCore(cutterTask, "cutter", 4096, nullptr, 2, nullptr, 1);

  startWifi();

  server.on("/", HTTP_GET, [] { server.send_P(200, "text/html", WEB_UI); });
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/job", HTTP_GET, handleJobBody);
  server.on("/upload", HTTP_POST, handleUploadDone, handleUploadData);
  server.on("/cut", HTTP_POST, handleCut);
  server.on("/stop", HTTP_POST, handleStop);
  server.on("/wifi", HTTP_POST, handleWifiSave);
  server.onNotFound([] { sendError(404, "not found"); });
  server.begin();
}

void loop() {
  server.handleClient();
  delay(1);
}
