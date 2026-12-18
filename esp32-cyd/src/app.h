// 各模組共用的狀態與介面
#pragma once
#include <Arduino.h>
#include <FS.h>
#include <vector>

// ---- 分析模式 ----
// 0..8 = 指定第 N 輪；以下為特殊模式
enum : int8_t { MODE_AUTO = -1, MODE_FULL = -2, MODE_REPORT = -3 };

struct RoundInfo { const char* name; const char* shortName; };
extern const RoundInfo ROUNDS[9];

String modeId(int8_t mode);             // "auto" / "full" / "report" / "r0".."r8"
int8_t modeFromId(const String& id);
String modeLabel(int8_t mode);          // 顯示用
String modeInstruction(int8_t mode);    // 加在留言前面給 Claude 的模式說明

// ---- 設定（NVS） ----
struct Settings {
  String ssid, pass, apiKey, model;
};
extern Settings gSettings;
void settingsLoad();
void settingsSave();

// ---- 共用執行狀態（以 gLock 保護）----
struct Shared {
  bool busy = false;          // 送出到收尾完成前都是 true
  bool taskDone = false;      // Claude 工作已結束，等待主迴圈收尾
  bool stopRequested = false;
  String partial;             // 串流中的回覆（Markdown 原文）
  String error;               // 最近一次錯誤，空字串代表沒有
  String stopReason;
  bool replyTruncated = false;
  uint32_t ver = 0;           // 任何可見狀態改變就 +1，網頁與螢幕據此重繪
  int8_t mode = MODE_AUTO;
  int8_t round = -1;          // 目前所在輪次
  uint16_t doneMask = 0;      // 已完成輪次
};
extern Shared gS;
extern SemaphoreHandle_t gLock;
struct Lock {
  Lock() { xSemaphoreTake(gLock, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(gLock); }
};
void bumpVersion();             // 需在持有 gLock 時呼叫
void progressSave();            // 把 mode/round/doneMask 存進 NVS

// ---- 對話記錄（LittleFS /hist）----
struct Turn { uint16_t id; char role; uint32_t size; };  // role: 'u' 或 'a'
void storeBegin();
const std::vector<Turn>& storeTurns();
String storePath(const Turn& t);
bool storeAddText(char role, const String& text);       // 整段文字寫成一則
String storeTmpPath();                                  // 上傳中的留言暫存檔
bool storeCommitTmp();                                  // 暫存檔 → 新的使用者留言
void storeTrim();                                       // 超過上限時捨棄較舊的對話
void storeReset();
String storeReadTurn(const Turn& t, size_t maxBytes);   // 讀出一則（去掉模式前綴）
size_t storeModePrefixLen(File& f);                     // 檔頭模式前綴的長度

// ---- Claude ----
bool claudeStart();             // 以目前的對話記錄送出請求；忙碌中回傳 false
void claudeFinalizeIfDone();    // 主迴圈呼叫：把完成的回覆寫入記錄
int8_t detectRound(const String& reply);

// ---- 留言 ----
// 由裝置按鈕送出的短留言；網頁的長留言走上傳路徑
bool submitMessage(const String& text, int8_t mode, String* why);

// ---- 介面 ----
void uiBegin();
void uiLoop();
void uiShowBoot(const String& line1, const String& line2);
void uiSetupMode(const String& apSsid);
void uiNetworkReady(const String& url);
void uiToast(const String& msg);

// ---- 網頁 ----
void webBegin(bool setupMode);
void webLoop();
