// 分析模式、設定與共用狀態
#include <Preferences.h>
#include "app.h"
#include "config.h"

const RoundInfo ROUNDS[9] = {
  {"資料攝取與證據紀律", "資料攝取"},
  {"STP 市場回推", "STP 市場"},
  {"人物誌 Persona", "人物誌"},
  {"MECE 問題架構", "MECE 架構"},
  {"認知三層分析", "認知三層"},
  {"Sweet Spot 初版", "甜蜜點初版"},
  {"根本原因與批判", "根因批判"},
  {"修正 Sweet Spot × 人性化設計", "人性化設計"},
  {"商業模式假設", "商業模式"},
};

Settings gSettings;
Shared gS;
SemaphoreHandle_t gLock;

static Preferences prefs;

String modeId(int8_t mode) {
  if (mode == MODE_FULL) return "full";
  if (mode == MODE_REPORT) return "report";
  if (mode >= 0 && mode <= 8) return "r" + String(mode);
  return "auto";
}

int8_t modeFromId(const String& id) {
  if (id == "full") return MODE_FULL;
  if (id == "report") return MODE_REPORT;
  if (id.length() == 2 && id[0] == 'r' && id[1] >= '0' && id[1] <= '8') return id[1] - '0';
  return MODE_AUTO;
}

String modeLabel(int8_t mode) {
  if (mode == MODE_FULL) return "全流程逐輪";
  if (mode == MODE_REPORT) return "整合報告";
  if (mode >= 0 && mode <= 8) return "第 " + String(mode) + " 輪 " + ROUNDS[mode].shortName;
  return "顧問判斷";
}

String modeInstruction(int8_t mode) {
  if (mode == MODE_FULL)
    return "（模式：全流程逐輪。依序推進到下一個尚未完成的輪次，一次只做一輪，做完停下來請使用者確認。）";
  if (mode == MODE_REPORT)
    return "（模式：整合報告。依據目前對話中已完成的各輪內容產出整合報告；尚未完成的輪次以精簡版補上並標示。）";
  if (mode >= 0 && mode <= 8)
    return "（模式：只執行第 " + String(mode) + " 輪「" + ROUNDS[mode].name + "」，結尾告知可續接的前後輪次。）";
  return "（模式：顧問判斷。依技能規則自行判斷該跑哪一輪。）";
}

void settingsLoad() {
  prefs.begin("insight", true);
  gSettings.ssid = prefs.getString("ssid", DEFAULT_WIFI_SSID);
  gSettings.pass = prefs.getString("pass", DEFAULT_WIFI_PASS);
  gSettings.apiKey = prefs.getString("key", DEFAULT_API_KEY);
  gSettings.model = prefs.getString("model", DEFAULT_MODEL);
  gS.mode = prefs.getChar("mode", MODE_AUTO);
  gS.round = prefs.getChar("round", -1);
  gS.doneMask = prefs.getUShort("done", 0);
  prefs.end();
  if (gSettings.model.isEmpty()) gSettings.model = DEFAULT_MODEL;
}

void settingsSave() {
  prefs.begin("insight", false);
  prefs.putString("ssid", gSettings.ssid);
  prefs.putString("pass", gSettings.pass);
  prefs.putString("key", gSettings.apiKey);
  prefs.putString("model", gSettings.model);
  prefs.end();
}

void progressSave() {
  int8_t mode, round;
  uint16_t done;
  {
    Lock l;
    mode = gS.mode; round = gS.round; done = gS.doneMask;
  }
  prefs.begin("insight", false);
  prefs.putChar("mode", mode);
  prefs.putChar("round", round);
  prefs.putUShort("done", done);
  prefs.end();
}

void bumpVersion() { gS.ver++; }

bool submitMessage(const String& text, int8_t mode, String* why) {
  {
    Lock l;
    if (gS.busy) { if (why) *why = "顧問還在回覆上一則留言"; return false; }
    gS.mode = mode;
  }
  if (!storeAddText('u', modeInstruction(mode) + "\n\n" + text)) {
    if (why) *why = "儲存空間不足，請開新的專案";
    return false;
  }
  storeTrim();
  progressSave();
  if (!claudeStart()) { if (why) *why = "無法送出"; return false; }
  return true;
}
