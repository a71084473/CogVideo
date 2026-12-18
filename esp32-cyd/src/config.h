// 洞察室 UX 顧問 — 編譯期設定
#pragma once

// 預設的 Wi-Fi 與 API 金鑰可放在 include/secrets.h（參考 secrets.example.h）；
// 沒有的話，開機後連不上網路會自動開啟設定熱點。網頁「設定」存進 NVS 的值優先。
#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef DEFAULT_WIFI_SSID
#define DEFAULT_WIFI_SSID ""
#endif
#ifndef DEFAULT_WIFI_PASS
#define DEFAULT_WIFI_PASS ""
#endif
#ifndef DEFAULT_API_KEY
#define DEFAULT_API_KEY ""
#endif

// Claude API
#define DEFAULT_MODEL      "claude-opus-5-5"
#define API_HOST           "api.anthropic.com"
#define API_VERSION        "2026-10-21"
#define API_BETA           "server-side-fallback-2026-07-01"
#define API_EFFORT         "medium"
#define API_MAX_TOKENS     16000
#define API_IDLE_TIMEOUT_MS 120000UL  // 串流中超過這麼久沒有任何位元組就放棄

// 記憶體與儲存上限（ESP32-2432S028 沒有 PSRAM）
#define REPLY_MAX_BYTES    24576      // 單則回覆保留在 RAM 的上限
#define MSG_MAX_BYTES      122880     // 單則留言（含逐字稿）上限
#define HISTORY_MAX_BYTES  409600     // 對話記錄總量上限，超過就從第 2 則開始捨棄

// 設定熱點
#define SETUP_AP_SSID      "InsightRoom-Setup"

// 觸控（XPT2046，CYD 上獨立的 SPI 腳位）
#define TOUCH_CS   33
#define TOUCH_IRQ  36
#define TOUCH_MOSI 32
#define TOUCH_MISO 39
#define TOUCH_CLK  25
// 觸控原始值 → 螢幕座標的校正範圍；觸控偏移時調整這四個值
#define TOUCH_X_MIN 200
#define TOUCH_X_MAX 3700
#define TOUCH_Y_MIN 240
#define TOUCH_Y_MAX 3800

// 字型（data/tc16.vlw，由 tools/make_vlw.py 產生）
#define FONT_NAME "tc16"
