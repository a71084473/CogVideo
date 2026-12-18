// 洞察室 UX 顧問 — ESP32-2432S028（Cheap Yellow Display）
// 開機 → 掛載 LittleFS（字型、網頁、對話記錄）→ 連 Wi-Fi（失敗就開設定熱點）
// → 同步時間（TLS 驗證憑證需要）→ 開網頁伺服器，首頁顯示 QR 碼。
#include <LittleFS.h>
#include <WiFi.h>
#include <DNSServer.h>
#include <time.h>
#include "app.h"
#include "config.h"

static bool setupMode = false;
static DNSServer dns;

static bool connectWifi() {
  if (gSettings.ssid.isEmpty()) return false;
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("insight-room");
  WiFi.begin(gSettings.ssid.c_str(), gSettings.pass.c_str());
  uiShowBoot("連線到 Wi-Fi", gSettings.ssid);
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) delay(200);
  return WiFi.status() == WL_CONNECTED;
}

static void syncClock() {
  uiShowBoot("同步時間", "pool.ntp.org");
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  uint32_t start = millis();
  while (time(nullptr) < 1700000000 && millis() - start < 15000) delay(200);
}

static void startSetupAp() {
  setupMode = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP(SETUP_AP_SSID);
  dns.start(53, "*", WiFi.softAPIP());
  webBegin(true);
  uiSetupMode(SETUP_AP_SSID);
}

static void loadLastReply() {
  const auto& turns = storeTurns();
  for (int i = (int)turns.size() - 1; i >= 0; i--) {
    if (turns[i].role == 'a') {
      String text = storeReadTurn(turns[i], REPLY_MAX_BYTES);
      Lock l;
      gS.partial = text;
      return;
    }
  }
}

void setup() {
  Serial.begin(115200);
  gLock = xSemaphoreCreateMutex();
  if (!LittleFS.begin(false)) Serial.println("LittleFS mount failed: run `pio run -t uploadfs`");
  uiBegin();
  settingsLoad();
  storeBegin();
  loadLastReply();

  if (!connectWifi()) {
    startSetupAp();
    return;
  }
  syncClock();
  webBegin(false);
  String url = "http://" + WiFi.localIP().toString() + "/";
  Serial.println("Ready: " + url);
  uiNetworkReady(url);
}

void loop() {
  if (setupMode) {
    dns.processNextRequest();
    webLoop();
    delay(2);
    return;
  }
  webLoop();
  claudeFinalizeIfDone();
  uiLoop();
  static uint32_t lastCheck = 0;
  if (millis() - lastCheck > 10000) {
    lastCheck = millis();
    if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();
  }
  delay(2);
}
