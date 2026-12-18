// 手機網頁：留言對話（data/index.html）與設定。
// 長篇逐字稿以檔案上傳的方式直接寫進 LittleFS，不經過 RAM。
#include <LittleFS.h>
#include <WebServer.h>
#include <ArduinoJson.h>
#include "app.h"
#include "config.h"

static WebServer server(80);
static bool setupMode = false;

// ---------- 小工具 ----------

static void sendJson(int code, JsonDocument& doc) {
  String out;
  serializeJson(doc, out);
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", out);
}

static void sendError(int code, const String& msg) {
  JsonDocument doc;
  doc["error"] = msg;
  sendJson(code, doc);
}

// 分段送出 JSON 字串內容（大檔案用）
class ChunkWriter {
 public:
  void raw(const char* s, size_t n) {
    buf.concat(s, n);
    if (buf.length() >= 1400) flush();
  }
  void raw(const char* s) { raw(s, strlen(s)); }
  void esc(const char* s, size_t n) {
    for (size_t i = 0; i < n; i++) {
      char c = s[i];
      if (c == '"') raw("\\\"", 2);
      else if (c == '\\') raw("\\\\", 2);
      else if (c == '\n') raw("\\n", 2);
      else if (c == '\r') raw("\\r", 2);
      else if (c == '\t') raw("\\t", 2);
      else if ((uint8_t)c < 0x20) { char u[8]; snprintf(u, sizeof u, "\\u%04x", (uint8_t)c); raw(u, 6); }
      else raw(&c, 1);
    }
  }
  void flush() {
    if (buf.length()) server.sendContent(buf);
    buf = "";
  }

 private:
  String buf;
};

// ---------- 對話 API ----------

static void handleState() {
  JsonDocument doc;
  {
    Lock l;
    doc["ver"] = gS.ver;
    doc["busy"] = gS.busy;
    doc["mode"] = modeId(gS.mode);
    doc["round"] = gS.round;
    doc["doneMask"] = gS.doneMask;
    doc["error"] = gS.error;
    doc["chars"] = gS.partial.length();
  }
  doc["turns"] = storeTurns().size();
  doc["hasKey"] = !gSettings.apiKey.isEmpty();
  doc["model"] = gSettings.model;
  doc["freeHeap"] = ESP.getFreeHeap();
  sendJson(200, doc);
}

static void handleHistory() {
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");
  ChunkWriter w;
  w.raw("{\"turns\":[");
  char buf[512];
  bool first = true;
  for (const Turn& t : storeTurns()) {
    File f = LittleFS.open(storePath(t));
    if (!f) continue;
    f.seek(t.role == 'u' ? storeModePrefixLen(f) : 0);
    w.raw(first ? "{\"role\":\"" : ",{\"role\":\"");
    first = false;
    w.raw(t.role == 'u' ? "user" : "assistant");
    w.raw("\",\"text\":\"");
    size_t r;
    while ((r = f.read((uint8_t*)buf, sizeof buf)) > 0) w.esc(buf, r);
    w.raw("\"}");
  }
  w.raw("]}");
  w.flush();
  server.sendContent("");
}

// 串流中的回覆（純文字），手機每秒拉一次。分段複製，避免整份回覆在 RAM 裡多一份
static void handlePartial() {
  size_t len;
  { Lock l; len = gS.partial.length(); }
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(len);
  server.send(200, "text/plain; charset=utf-8", "");
  for (size_t i = 0; i < len; i += 2048) {
    String piece;
    {
      Lock l;
      if (gS.partial.length() < len) break;  // 新的請求已清空回覆
      piece = gS.partial.substring(i, min(len, i + 2048));
    }
    server.sendContent(piece);
  }
}

// 留言上傳：multipart 欄位 msg（UTF-8 文字檔），模式放在 ?mode=
static File uploadFile;
static size_t uploadBytes = 0;
static String uploadRejected;

static void handleSendUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    uploadRejected = "";
    uploadBytes = 0;
    bool busy;
    { Lock l; busy = gS.busy; }
    if (busy) { uploadRejected = "顧問還在回覆上一則留言"; return; }
    if (gSettings.apiKey.isEmpty()) { uploadRejected = "尚未設定 API 金鑰"; return; }
    uploadFile = LittleFS.open(storeTmpPath(), "w");
    if (!uploadFile) { uploadRejected = "無法寫入儲存空間"; return; }
    uploadFile.print(modeInstruction(modeFromId(server.arg("mode"))) + "\n\n");
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (!uploadFile || uploadRejected.length()) return;
    uploadBytes += up.currentSize;
    if (uploadBytes > MSG_MAX_BYTES) { uploadRejected = "留言太長（上限約 " + String(MSG_MAX_BYTES / 3000) + " 千字），請分段送出"; return; }
    if (uploadFile.write(up.buf, up.currentSize) != up.currentSize) uploadRejected = "儲存空間不足，請開新的專案";
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (uploadFile) uploadFile.close();
    if (up.status == UPLOAD_FILE_ABORTED) uploadRejected = "上傳中斷";
  }
}

static void handleSendDone() {
  if (uploadRejected.length() || uploadBytes == 0) {
    LittleFS.remove(storeTmpPath());
    sendError(uploadRejected.length() ? 409 : 400, uploadRejected.length() ? uploadRejected : "留言是空的");
    return;
  }
  { Lock l; gS.mode = modeFromId(server.arg("mode")); }
  if (!storeCommitTmp()) { sendError(500, "無法儲存留言"); return; }
  storeTrim();
  progressSave();
  if (!claudeStart()) { sendError(409, "顧問還在回覆上一則留言"); return; }
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(202, doc);
}

static void handleStop() {
  { Lock l; if (gS.busy) gS.stopRequested = true; }
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(200, doc);
}

static void handleReset() {
  {
    Lock l;
    if (gS.busy) { sendError(409, "顧問回覆中，請先停止"); return; }
  }
  storeReset();
  {
    Lock l;
    gS.partial = ""; gS.error = ""; gS.round = -1; gS.doneMask = 0; gS.mode = MODE_AUTO;
    bumpVersion();
  }
  progressSave();
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(200, doc);
}

static void handleMode() {
  { Lock l; gS.mode = modeFromId(server.arg("mode")); bumpVersion(); }
  progressSave();
  JsonDocument doc;
  doc["ok"] = true;
  sendJson(200, doc);
}

// ---------- 設定 ----------

static void handleConfigGet() {
  JsonDocument doc;
  doc["ssid"] = gSettings.ssid;
  doc["model"] = gSettings.model;
  doc["hasKey"] = !gSettings.apiKey.isEmpty();  // 金鑰本身永遠不回傳
  sendJson(200, doc);
}

static void handleConfigPost() {
  bool wifiChanged = false;
  if (server.hasArg("ssid") && server.arg("ssid").length() && server.arg("ssid") != gSettings.ssid) {
    gSettings.ssid = server.arg("ssid");
    wifiChanged = true;
  }
  if (server.hasArg("pass") && server.arg("pass").length()) { gSettings.pass = server.arg("pass"); wifiChanged = true; }
  if (server.hasArg("key") && server.arg("key").length()) gSettings.apiKey = server.arg("key");
  if (server.hasArg("model") && server.arg("model").length()) gSettings.model = server.arg("model");
  settingsSave();
  bool reboot = setupMode || wifiChanged;
  if (setupMode) {
    server.send(200, "text/html; charset=utf-8",
                "<meta name=viewport content='width=device-width'><body style='font-family:sans-serif;padding:24px'>"
                "<h2>已儲存</h2><p>裝置正在重新開機並連上 Wi-Fi，完成後螢幕會顯示新的網址與 QR 碼。</p>");
  } else {
    JsonDocument doc;
    doc["ok"] = true;
    doc["reboot"] = reboot;
    sendJson(200, doc);
  }
  if (reboot) {
    delay(800);
    ESP.restart();
  }
}

static const char SETUP_PAGE[] = R"HTML(<!doctype html><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1">
<title>洞察室 UX 顧問 · 設定</title>
<style>body{font:16px/1.6 system-ui,sans-serif;margin:0;padding:24px 16px;background:#eef1f3;color:#18202b}
form{max-width:420px;margin:auto;display:flex;flex-direction:column;gap:12px}
input{font:inherit;padding:10px;border:1px solid #d3d9e0;border-radius:8px}
button{font:inherit;font-weight:700;padding:12px;border:0;border-radius:999px;background:#2747a8;color:#fff}
small{color:#5b6676}</style>
<form method=post action=/api/config>
<h2>洞察室 UX 顧問 · 初次設定</h2>
<label>Wi-Fi 名稱<br><input name=ssid required></label>
<label>Wi-Fi 密碼<br><input name=pass type=password></label>
<label>Claude API 金鑰<br><input name=key type=password placeholder="sk-ant-..." required></label>
<small>金鑰只存在裝置內（NVS），網頁不會再顯示它。可到 platform.claude.com 的 API Keys 頁面建立。</small>
<button>儲存並重新開機</button>
</form>)HTML";

// ---------- 啟動 ----------

void webBegin(bool setup) {
  setupMode = setup;
  if (setup) {
    server.on("/", HTTP_GET, [] { server.send(200, "text/html; charset=utf-8", SETUP_PAGE); });
    server.on("/api/config", HTTP_POST, handleConfigPost);
    server.onNotFound([] {  // 讓手機的「登入熱點」頁面也導到設定頁
      server.sendHeader("Location", "http://192.168.4.1/");
      server.send(302, "text/plain", "");
    });
  } else {
    server.serveStatic("/", LittleFS, "/index.html", "no-cache");
    server.on("/api/state", HTTP_GET, handleState);
    server.on("/api/history", HTTP_GET, handleHistory);
    server.on("/api/partial", HTTP_GET, handlePartial);
    server.on("/api/send", HTTP_POST, handleSendDone, handleSendUpload);
    server.on("/api/stop", HTTP_POST, handleStop);
    server.on("/api/reset", HTTP_POST, handleReset);
    server.on("/api/mode", HTTP_POST, handleMode);
    server.on("/api/config", HTTP_GET, handleConfigGet);
    server.on("/api/config", HTTP_POST, handleConfigPost);
    server.onNotFound([] { server.send(404, "text/plain", "Not found"); });
  }
  server.begin();
}

void webLoop() { server.handleClient(); }
