// 呼叫 Claude Messages API（串流 SSE）。在 core 0 的獨立工作中執行，
// 請求內容直接從 LittleFS 串流寫進 TLS 連線，不在 RAM 裡組整份 JSON。
//
// 對話記錄只送文字：裝置不保留 thinking 區塊（記憶體不夠），所以每則
// assistant 都是純文字，不會觸發 preserved thinking 的歷史比對。
#include <LittleFS.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include "app.h"
#include "config.h"
#include "ca_roots.h"
#include "method_prompt.h"

// ---------- 請求內容 ----------

// 同一段程式跑兩次：第一次只計算長度（Content-Length），第二次真的寫出
class Sink {
 public:
  explicit Sink(Client* c) : client(c) {}
  size_t total = 0;
  bool failed = false;
  void raw(const char* s, size_t n) {
    total += n;
    if (!client) return;
    while (n > 0 && !failed) {
      size_t room = sizeof buf - used;
      size_t k = n < room ? n : room;
      memcpy(buf + used, s, k);
      used += k; s += k; n -= k;
      if (used == sizeof buf) flush();
    }
  }
  void raw(const char* s) { raw(s, strlen(s)); }
  void raw(const String& s) { raw(s.c_str(), s.length()); }
  // JSON 字串內容跳脫
  void esc(const char* s, size_t n) {
    for (size_t i = 0; i < n; i++) {
      char c = s[i];
      switch (c) {
        case '"': raw("\\\"", 2); break;
        case '\\': raw("\\\\", 2); break;
        case '\n': raw("\\n", 2); break;
        case '\r': raw("\\r", 2); break;
        case '\t': raw("\\t", 2); break;
        default:
          if ((uint8_t)c < 0x20) {
            char u[8];
            snprintf(u, sizeof u, "\\u%04x", (uint8_t)c);
            raw(u, 6);
          } else {
            raw(&c, 1);
          }
      }
    }
  }
  void flush() {
    if (!client || used == 0) return;
    if (client->write(buf, used) != used) failed = true;
    used = 0;
  }

 private:
  Client* client;
  uint8_t buf[1024];
  size_t used = 0;
};

static void writeBody(Sink& s, const std::vector<Turn>& turns) {
  s.raw("{\"model\":\"");
  s.esc(gSettings.model.c_str(), gSettings.model.length());
  s.raw("\",\"max_tokens\":");
  s.raw(String(API_MAX_TOKENS));
  s.raw(",\"stream\":true,\"fallbacks\":\"default\","
        "\"output_config\":{\"effort\":\"" API_EFFORT "\"},"
        "\"cache_control\":{\"type\":\"ephemeral\"},"
        "\"system\":[{\"type\":\"text\",\"text\":\"");
  s.esc(METHOD_PROMPT, strlen(METHOD_PROMPT));
  s.raw("\",\"cache_control\":{\"type\":\"ephemeral\"}}],\"messages\":[");
  bool first = true;
  char buf[512];
  for (const Turn& t : turns) {
    File f = LittleFS.open(storePath(t));
    if (!f) continue;
    s.raw(first ? "{\"role\":\"" : ",{\"role\":\"");
    first = false;
    s.raw(t.role == 'u' ? "user" : "assistant");
    s.raw("\",\"content\":\"");
    size_t r;
    while ((r = f.read((uint8_t*)buf, sizeof buf)) > 0) s.esc(buf, r);
    s.raw("\"}");
  }
  s.raw("]}");
}

// ---------- 回應讀取 ----------

// 讀出 HTTP 回應本文，處理 chunked 編碼與逾時
class BodyReader {
 public:
  BodyReader(WiFiClientSecure& c, bool chunked) : c(c), chunked(chunked) {}
  // 回傳 -1 = 結束或錯誤，-2 = 逾時，-3 = 使用者中止
  int read() {
    if (chunked && remaining == 0) {
      if (!started) started = true; else { readLine(); }  // 前一個 chunk 後的 CRLF
      String line = readLine();
      if (line.isEmpty() && !c.connected()) return -1;
      remaining = strtoul(line.c_str(), nullptr, 16);
      if (remaining == 0) return -1;
    }
    int b = byteWithTimeout();
    if (b >= 0 && chunked) remaining--;
    return b;
  }
  String readLine() {
    String s;
    for (;;) {
      int b = byteWithTimeout();
      if (b < 0 || b == '\n') break;
      if (b != '\r') s += (char)b;
    }
    return s;
  }

 private:
  int byteWithTimeout() {
    uint32_t start = millis();
    while (!c.available()) {
      if (!c.connected()) return -1;
      { Lock l; if (gS.stopRequested) return -3; }
      if (millis() - start > API_IDLE_TIMEOUT_MS) return -2;
      delay(10);
    }
    return c.read();
  }
  WiFiClientSecure& c;
  bool chunked;
  bool started = false;
  size_t remaining = 0;
};

static void setError(const String& msg) {
  Lock l;
  gS.error = msg;
  bumpVersion();
}

static String apiErrorText(int status, const String& body) {
  JsonDocument doc;
  String detail;
  if (!deserializeJson(doc, body)) detail = doc["error"]["message"] | "";
  switch (status) {
    case 401: return "API 金鑰無效，請在網頁「設定」重新輸入。";
    case 403: return "這把 API 金鑰沒有權限使用這個模型。";
    case 404: return "找不到模型「" + gSettings.model + "」，請在設定中更正。";
    case 413: return "對話太長，請開新的專案。";
    case 429: return "請求太頻繁或額度已用完，請稍後再試。";
    case 529: return "Claude 目前忙碌中，請稍後再送出。";
  }
  return "API 錯誤 " + String(status) + (detail.isEmpty() ? "" : "：" + detail);
}

// 處理一行 SSE 的 data
static bool handleEvent(const char* json, bool& sawStop) {
  static JsonDocument filter;
  if (filter.isNull()) {
    filter["type"] = true;
    filter["delta"]["type"] = true;
    filter["delta"]["text"] = true;
    filter["delta"]["stop_reason"] = true;
    filter["error"]["message"] = true;
  }
  JsonDocument doc;
  if (deserializeJson(doc, json, DeserializationOption::Filter(filter))) return true;
  const char* type = doc["type"] | "";
  if (!strcmp(type, "content_block_delta")) {
    const char* dt = doc["delta"]["type"] | "";
    if (!strcmp(dt, "text_delta")) {
      const char* text = doc["delta"]["text"] | "";
      Lock l;
      size_t n = strlen(text);
      if (gS.partial.length() + n <= REPLY_MAX_BYTES) gS.partial.concat(text, n);
      else gS.replyTruncated = true;
      bumpVersion();
    }
  } else if (!strcmp(type, "message_delta")) {
    const char* sr = doc["delta"]["stop_reason"] | "";
    if (*sr) { Lock l; gS.stopReason = sr; }
  } else if (!strcmp(type, "message_stop")) {
    sawStop = true;
    return false;
  } else if (!strcmp(type, "error")) {
    String msg = doc["error"]["message"] | "串流中斷";
    setError("回覆中斷：" + msg);
    return false;
  }
  return true;
}

static void runRequest() {
  if (gSettings.apiKey.isEmpty()) {
    setError("尚未設定 API 金鑰，請在網頁「設定」輸入。");
    return;
  }
  const auto& turns = storeTurns();

  WiFiClientSecure client;
  client.setCACert(CA_ROOTS);
  client.setTimeout(20);
  if (!client.connect(API_HOST, 443)) {
    char err[96] = "";
    client.lastError(err, sizeof err);
    setError(String("無法連線到 Claude（") + err + "）。請確認網路與時間同步。");
    return;
  }

  Sink counter(nullptr);
  writeBody(counter, turns);
  String head =
      "POST /v1/messages HTTP/1.1\r\n"
      "Host: " API_HOST "\r\n"
      "Content-Type: application/json\r\n"
      "Accept: text/event-stream\r\n"
      "anthropic-version: " API_VERSION "\r\n"
      "anthropic-beta: " API_BETA "\r\n"
      "x-api-key: " + gSettings.apiKey + "\r\n"
      "Content-Length: " + String(counter.total) + "\r\n"
      "Connection: close\r\n\r\n";
  client.print(head);
  Sink out(&client);
  writeBody(out, turns);
  out.flush();
  if (out.failed) { setError("送出留言時連線中斷。"); client.stop(); return; }

  // 狀態列與標頭
  BodyReader hdr(client, false);
  String status = hdr.readLine();
  int code = status.length() > 12 ? status.substring(9, 12).toInt() : 0;
  bool chunked = false;
  for (;;) {
    String line = hdr.readLine();
    if (line.isEmpty()) break;
    line.toLowerCase();
    if (line.startsWith("transfer-encoding:") && line.indexOf("chunked") > 0) chunked = true;
  }
  BodyReader body(client, chunked);

  if (code != 200) {
    String text;
    int b;
    while (text.length() < 2048 && (b = body.read()) >= 0) text += (char)b;
    setError(code == 0 ? String("Claude 沒有回應，請稍後再試。") : apiErrorText(code, text));
    client.stop();
    return;
  }

  // SSE：一行一行讀，只處理 data:
  String line;
  line.reserve(512);
  bool sawStop = false, skipping = false;
  for (;;) {
    int b = body.read();
    if (b == -3) break;  // 使用者按了停止
    if (b == -2) { setError("Claude 太久沒有回應，已中斷。"); break; }
    if (b < 0) break;
    if (b == '\n') {
      if (!skipping && line.startsWith("data: ")) {
        if (!handleEvent(line.c_str() + 6, sawStop)) break;
      }
      line = "";
      skipping = false;
    } else if (b != '\r' && !skipping) {
      if (line.length() < 8192) line += (char)b;
      else skipping = true;  // 太長的事件（不含回覆文字）直接略過
    }
  }
  client.stop();

  Lock l;
  if (gS.stopRequested) gS.error = "已停止回覆。";
  else if (!sawStop && gS.error.isEmpty()) gS.error = "連線中斷，回覆可能不完整。";
  if (gS.stopReason == "refusal") gS.error = "這則留言無法回覆，請調整內容後再試。";
  else if (gS.stopReason == "max_tokens" || gS.replyTruncated)
    gS.error = "回覆達長度上限，可按「繼續下一輪」或留言「繼續」。";
}

static void claudeTask(void*) {
  runRequest();
  {
    Lock l;
    gS.taskDone = true;
    bumpVersion();
  }
  vTaskDelete(nullptr);
}

bool claudeStart() {
  {
    Lock l;
    if (gS.busy) return false;
    gS.busy = true;
    gS.taskDone = false;
    gS.stopRequested = false;
    gS.replyTruncated = false;
    gS.partial = "";
    gS.partial.reserve(4096);
    gS.error = "";
    gS.stopReason = "";
    bumpVersion();
  }
  if (xTaskCreatePinnedToCore(claudeTask, "claude", 16384, nullptr, 1, nullptr, 0) != pdPASS) {
    Lock l;
    gS.busy = false;
    gS.error = "記憶體不足，無法送出。";
    bumpVersion();
    return false;
  }
  return true;
}

int8_t detectRound(const String& reply) {
  // 回覆第一行固定是「**第 N 輪｜…**」
  int nl = reply.indexOf('\n');
  String head = reply.substring(0, nl < 0 || nl > 240 ? 240 : nl);
  int p = head.indexOf("第");
  while (p >= 0) {
    int q = p + 3;  // 「第」是 3 個位元組
    while (q < (int)head.length() && head[q] == ' ') q++;
    static const char* const CN[] = {"零", "一", "二", "三", "四", "五", "六", "七", "八"};
    int n = -1, len = 0;
    if (q < (int)head.length() && head[q] >= '0' && head[q] <= '8') { n = head[q] - '0'; len = 1; }
    for (int i = 0; i < 9 && n < 0; i++)
      if (head.substring(q, q + 3) == CN[i]) { n = i; len = 3; }
    if (n >= 0) {
      int r = q + len;
      while (r < (int)head.length() && head[r] == ' ') r++;
      if (head.substring(r, r + 3) == "輪") return n;
    }
    p = head.indexOf("第", p + 3);
  }
  return -1;
}

void claudeFinalizeIfDone() {
  String reply;
  {
    Lock l;
    if (!gS.busy || !gS.taskDone) return;
    reply = gS.partial;  // 寫檔前先複製，避免持鎖做 I/O
  }
  bool stored = false;
  if (reply.length() > 0) stored = storeAddText('a', reply);
  int8_t r = detectRound(reply);
  {
    Lock l;
    if (reply.length() > 0 && !stored) gS.error = "回覆無法存檔（儲存空間不足），請開新的專案。";
    if (r >= 0) {
      gS.round = r;
      gS.doneMask |= (uint16_t)((1u << (r + 1)) - 1);
    }
    gS.busy = false;
    gS.taskDone = false;
    bumpVersion();
  }
  storeTrim();
  progressSave();
}
