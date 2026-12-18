// 2.8 吋觸控螢幕介面（320×240 橫向）
// 首頁：手機掃 QR 碼留言、目前輪次與進度；閱讀：逐頁看顧問回覆（串流時自動跟到最後一頁）；
// 輪次：指定下一則留言的分析模式；指令：繼續下一輪、請顧問追問、整合報告、停止、新的專案。
#include <LittleFS.h>
#include <SPI.h>
#include <WiFi.h>
#include <TFT_eSPI.h>
#include <XPT2046_Touchscreen.h>
#include <qrcode.h>
#include "app.h"
#include "config.h"

static TFT_eSPI tft;
static SPIClass touchSpi(VSPI);
static XPT2046_Touchscreen touch(TOUCH_CS, TOUCH_IRQ);

// ---------- 色彩（與網頁版同一組：紙色、鈷藍、螢光黃）----------
static const uint16_t C_BG = 0xEF7E;      // #eef1f3
static const uint16_t C_SHEET = 0xFFDF;   // #fbfcfc
static const uint16_t C_INK = 0x1905;     // #18202b
static const uint16_t C_MUTED = 0x5B2E;   // #5b6676
static const uint16_t C_LINE = 0xD6DC;    // #d3d9e0
static const uint16_t C_COBALT = 0x2235;  // #2747a8
static const uint16_t C_SOFT = 0xE75F;    // #e2e8f8
static const uint16_t C_MARKER = 0xF6CA;  // #f5dc55
static const uint16_t C_DANGER = 0xB123;  // #b3261e
static const uint16_t C_OK = 0x2CEC;      // #2e9d62

static const int W = 320, H = 240;
static const int HEADER_H = 26, FOOTER_H = 36;
static const int BODY_Y = HEADER_H, BODY_H = H - HEADER_H - FOOTER_H;
static const int PAD = 8;

static bool fontOk = false;
static bool fontSorted = false;
static int lineH = 18;

enum Screen { S_BOOT, S_SETUP, S_HOME, S_READER, S_ROUNDS, S_ACTIONS };
static Screen screen = S_BOOT;
static String homeUrl, apName;
static uint32_t drawnVer = 0xFFFFFFFF;
static uint32_t toastUntil = 0;
static String toastMsg;
static bool confirmReset = false;

// ---------- 文字 ----------

static int glyphAdvance(uint16_t cp) {
  if (!fontOk) return 6;
  if (cp == ' ' || cp < 0x20) return tft.gFont.spaceWidth;
  if (!fontSorted) {
    uint16_t idx;
    return tft.getUnicodeIndex(cp, &idx) ? tft.gxAdvance[idx] : tft.gFont.spaceWidth;
  }
  // make_vlw.py 依碼位排序輸出字型，可用二分搜尋
  int lo = 0, hi = tft.gFont.gCount - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    uint16_t u = tft.gUnicode[mid];
    if (u == cp) return tft.gxAdvance[mid];
    if (u < cp) lo = mid + 1; else hi = mid - 1;
  }
  return tft.gFont.spaceWidth;
}

// 解一個 UTF-8 字元，回傳位元組數（無效位元組當 1 個字元略過）
static int utf8Next(const String& s, int i, uint16_t* cp) {
  uint8_t c = s[i];
  if (c < 0x80) { *cp = c; return 1; }
  if ((c & 0xE0) == 0xC0 && i + 1 < (int)s.length()) { *cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F); return 2; }
  if ((c & 0xF0) == 0xE0 && i + 2 < (int)s.length()) {
    *cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
    return 3;
  }
  if ((c & 0xF8) == 0xF0 && i + 3 < (int)s.length()) { *cp = 0xFFFD; return 4; }
  *cp = 0xFFFD;
  return 1;
}

static int textWidth(const String& s) {
  int w = 0;
  for (int i = 0; i < (int)s.length();) {
    uint16_t cp;
    i += utf8Next(s, i, &cp);
    w += glyphAdvance(cp);
  }
  return w;
}

static void drawText(const String& s, int x, int y, uint16_t fg, uint16_t bg) {
  tft.setTextColor(fg, bg);
  if (fontOk) {
    tft.setCursor(x, y);
    tft.print(s);
  } else {
    tft.drawString(s, x, y + 4, 1);
  }
}

static void drawCentered(const String& s, int cx, int y, uint16_t fg, uint16_t bg) {
  drawText(s, cx - textWidth(s) / 2, y, fg, bg);
}

// 不可出現在行首的標點
static bool closingPunct(uint16_t cp) {
  static const uint16_t P[] = {0xFF0C, 0x3002, 0x3001, 0xFF1B, 0xFF1A, 0xFF1F, 0xFF01, 0x300D,
                               0x300F, 0xFF09, 0x3011, 0x2026, ',', '.', ';', ':', '!', '?', ')'};
  for (uint16_t p : P) if (p == cp) return true;
  return false;
}

struct Line { uint32_t start; uint16_t len; };

// 依寬度斷行：中文逐字斷、英文盡量在空白斷、句讀不落在行首
static void layout(const String& text, int width, std::vector<Line>& out) {
  out.clear();
  int i = 0, n = text.length();
  while (i < n) {
    int start = i, w = 0, lastSpace = -1;
    while (i < n) {
      uint16_t cp;
      int k = utf8Next(text, i, &cp);
      if (cp == '\n') break;
      int a = glyphAdvance(cp);
      if (w + a > width && i > start && !closingPunct(cp)) {
        if (cp < 0x80 && cp != ' ' && lastSpace > start) i = lastSpace + 1;
        break;
      }
      if (cp == ' ') lastSpace = i;
      w += a;
      i += k;
    }
    out.push_back({(uint32_t)start, (uint16_t)(i - start)});
    if (i < n && text[i] == '\n') i++;
  }
}


// Markdown → 小螢幕純文字（標題、引言、清單、表格換成適合 16px 的符號）
static String mdLine(String line) {
  String t = line;
  t.trim();
  if (t.isEmpty()) return "";
  bool sep = t.startsWith("|") || t.startsWith("---");
  for (int i = 0; sep && i < (int)t.length(); i++)
    if (!strchr("|-: ", t[i])) sep = false;
  if (sep) return t.startsWith("|") ? String("\x01") : String("────────────");  // \x01 = 略過
  if (t.startsWith("|")) {
    if (t.endsWith("|")) t.remove(t.length() - 1);
    t.remove(0, 1);
    t.replace("|", "｜");
    t.replace(" ｜ ", "｜");
    t.trim();
  } else if (t.startsWith("#")) {
    int k = 0;
    while (k < (int)t.length() && t[k] == '#') k++;
    t = "■ " + t.substring(k);
  } else if (t.startsWith(">")) {
    t = "│ " + t.substring(1);
  } else if (t.startsWith("- ") || t.startsWith("* ")) {
    int indent = 0;
    while (line[indent] == ' ') indent++;
    t = String(indent >= 2 ? "  ・" : "・") + t.substring(2);
  }
  t.replace("**", "");
  t.replace("__", "");
  t.replace("`", "");
  return t;
}

static String mdToPlain(const String& md) {
  String out;
  out.reserve(md.length());
  bool fence = false;
  int i = 0, n = md.length();
  while (i < n) {
    int e = md.indexOf('\n', i);
    if (e < 0) e = n;
    String line = md.substring(i, e);
    i = e + 1;
    if (line.startsWith("```")) { fence = !fence; continue; }
    if (fence) { out += line; out += '\n'; continue; }
    String t = mdLine(line);
    if (t == "\x01") continue;
    // 連續空行只留一行
    if (t.isEmpty() && (out.isEmpty() || out.endsWith("\n\n"))) continue;
    out += t;
    out += '\n';
  }
  while (out.endsWith("\n")) out.remove(out.length() - 1);
  return out;
}

// ---------- 共用元件 ----------

static void drawHeader(const String& title, const String& right = "", uint16_t rightColor = C_MUTED) {
  tft.fillRect(0, 0, W, HEADER_H, C_SHEET);
  tft.drawFastHLine(0, HEADER_H - 1, W, C_LINE);
  drawText(title, PAD, 5, C_INK, C_SHEET);
  if (right.length()) drawText(right, W - PAD - textWidth(right), 5, rightColor, C_SHEET);
}

static const char* footer[3];
static int footerCount = 0;

static void drawFooter(std::initializer_list<const char*> labels) {
  footerCount = 0;
  for (const char* l : labels) footer[footerCount++] = l;
  int y = H - FOOTER_H;
  tft.fillRect(0, y, W, FOOTER_H, C_SHEET);
  tft.drawFastHLine(0, y, W, C_LINE);
  int w = W / footerCount;
  for (int i = 0; i < footerCount; i++) {
    if (i > 0) tft.drawFastVLine(i * w, y + 6, FOOTER_H - 12, C_LINE);
    drawCentered(footer[i], i * w + w / 2, y + 10, C_COBALT, C_SHEET);
  }
}

static int footerHit(int x, int y) {
  if (y < H - FOOTER_H || footerCount == 0) return -1;
  return constrain(x / (W / footerCount), 0, footerCount - 1);
}

static void drawButton(int x, int y, int w, int h, const String& label, bool active, uint16_t edge = C_LINE) {
  uint16_t bg = active ? C_COBALT : C_SHEET;
  tft.fillRoundRect(x, y, w, h, 6, bg);
  tft.drawRoundRect(x, y, w, h, 6, active ? C_COBALT : edge);
  drawCentered(label, x + w / 2, y + (h - lineH) / 2 + 1, active ? C_SHEET : (edge == C_DANGER ? C_DANGER : C_INK), bg);
}

static void drawQr(const String& text, int x, int y, int scale) {
  QRCode qr;
  uint8_t buf[qrcode_getBufferSize(4)];
  qrcode_initText(&qr, buf, 4, ECC_LOW, text.c_str());
  int size = qr.size * scale + 8;
  tft.fillRect(x, y, size, size, TFT_WHITE);
  for (int my = 0; my < qr.size; my++)
    for (int mx = 0; mx < qr.size; mx++)
      if (qrcode_getModule(&qr, mx, my)) tft.fillRect(x + 4 + mx * scale, y + 4 + my * scale, scale, scale, TFT_BLACK);
}

static void wrapLines(const String& text, int x, int y, int width, int maxLines, uint16_t fg, uint16_t bg) {
  std::vector<Line> lines;
  layout(text, width, lines);
  for (int i = 0; i < (int)lines.size() && i < maxLines; i++)
    drawText(text.substring(lines[i].start, lines[i].start + lines[i].len), x, y + i * lineH, fg, bg);
}

// ---------- 首頁 ----------

static String roundTitle(int8_t r) {
  return r >= 0 ? "第 " + String(r) + " 輪 " + ROUNDS[r].shortName : String("尚未開始分析");
}

static void drawHomeStatus() {
  bool busy;
  int8_t mode, round;
  uint16_t done;
  size_t chars;
  String err;
  bool wifi = WiFi.status() == WL_CONNECTED;
  {
    Lock l;
    busy = gS.busy; mode = gS.mode; round = gS.round; done = gS.doneMask;
    chars = gS.partial.length(); err = gS.error;
  }
  const int x = 124, w = W - x - PAD;
  tft.fillRect(x - 4, BODY_Y, W - x + 4, BODY_H - 26, C_BG);
  drawText("目前輪次", x, BODY_Y + 6, C_MUTED, C_BG);
  drawText(roundTitle(round), x, BODY_Y + 6 + lineH, C_INK, C_BG);
  // 進度格 R0–R8
  int by = BODY_Y + 10 + lineH * 2;
  for (int i = 0; i < 9; i++) {
    int bx = x + i * 21;
    bool isDone = done & (1 << i), isCur = i == round;
    uint16_t fill = isCur ? C_COBALT : (isDone ? C_SOFT : C_BG);
    tft.fillRect(bx, by, 19, lineH + 2, fill);
    tft.drawRect(bx, by, 19, lineH + 2, isDone || isCur ? C_COBALT : C_LINE);
    drawCentered(String(i), bx + 10, by + 1, isCur ? C_SHEET : C_INK, fill);
  }
  int y = by + lineH + 10;
  drawText("模式　" + modeLabel(mode), x, y, C_INK, C_BG);
  y += lineH + 4;
  if (busy) {
    String s = chars == 0 ? String("顧問思考中") + String("...").substring(0, (millis() / 500) % 4)
                          : "回覆中 · " + String(chars / 3) + " 字";
    tft.fillCircle(x + 4, y + 8, 4, C_MARKER);
    drawText(s, x + 14, y, C_INK, C_BG);
  } else if (err.length()) {
    wrapLines(err, x, y, w, 2, C_DANGER, C_BG);
  } else {
    drawText(wifi ? "待命中" : "Wi-Fi 已中斷", x, y, wifi ? C_MUTED : C_DANGER, C_BG);
  }
  drawHeader("洞察室 UX 顧問", wifi ? "● 在線" : "● 離線", wifi ? C_OK : C_DANGER);
}

static void drawHome() {
  screen = S_HOME;
  tft.fillScreen(C_BG);
  drawQr(homeUrl, PAD, BODY_Y + 6, 3);
  drawText("掃描留言", PAD + 20, BODY_Y + 112, C_MUTED, C_BG);
  drawText(homeUrl, PAD, BODY_Y + BODY_H - lineH - 4, C_COBALT, C_BG);
  drawHomeStatus();
  drawFooter({"閱讀回覆", "分析輪次", "快速指令"});
}

// ---------- 閱讀 ----------

static String readerText;
static std::vector<Line> readerLines;
static int readerPage = 0;
static bool readerFollow = true;
static String rowCache[12];
static uint32_t readerUpdatedAt = 0;

static int rowsPerPage() { return BODY_H / lineH; }
static int pageCount() { return max(1, ((int)readerLines.size() + rowsPerPage() - 1) / rowsPerPage()); }

static void readerRebuild() {
  {
    Lock l;
    readerText = mdToPlain(gS.partial);
  }
  layout(readerText, W - PAD * 2 - 4, readerLines);
  if (readerFollow) readerPage = pageCount() - 1;
  readerPage = constrain(readerPage, 0, pageCount() - 1);
}

static void readerDrawRows(bool force) {
  int rows = rowsPerPage();
  int top = BODY_Y + (BODY_H - rows * lineH) / 2;
  for (int r = 0; r < rows; r++) {
    int idx = readerPage * rows + r;
    String s = idx < (int)readerLines.size()
                   ? readerText.substring(readerLines[idx].start, readerLines[idx].start + readerLines[idx].len)
                   : String();
    if (!force && s == rowCache[r]) continue;
    rowCache[r] = s;
    tft.fillRect(0, top + r * lineH, W, lineH, C_SHEET);
    if (s.length()) {
      bool quote = s.startsWith("│");
      drawText(s, PAD, top + r * lineH, quote ? C_MUTED : C_INK, C_SHEET);
    }
  }
}

static void readerDrawHeader() {
  bool busy;
  String head;
  {
    Lock l;
    busy = gS.busy;
    head = gS.partial.substring(0, 240);
  }
  int8_t r = detectRound(head);
  String title = r >= 0 ? roundTitle(r) : (head.indexOf("整合報告") >= 0 ? String("整合報告") : String("顧問回覆"));
  String right = String(readerPage + 1) + "/" + String(pageCount());
  drawHeader(title, right);
  if (busy) tft.fillCircle(W - PAD - textWidth(right) - 10, 13, 4, C_MARKER);
}

static void drawReader() {
  screen = S_READER;
  tft.fillRect(0, BODY_Y, W, BODY_H, C_SHEET);
  readerRebuild();
  if (readerText.isEmpty()) readerText = "還沒有顧問回覆。\n\n用手機掃描首頁的 QR 碼，貼上訪談逐字稿或留言，回覆會出現在這裡。";
  if (readerLines.empty()) layout(readerText, W - PAD * 2 - 4, readerLines);
  readerDrawHeader();
  readerDrawRows(true);
  drawFooter({"‹ 上頁", "首頁", "下頁 ›"});
  readerUpdatedAt = millis();
}

static void readerTurn(int delta) {
  int p = constrain(readerPage + delta, 0, pageCount() - 1);
  if (p == readerPage) return;
  readerPage = p;
  readerFollow = readerPage == pageCount() - 1;
  readerDrawHeader();
  readerDrawRows(true);
}

// ---------- 輪次 ----------

static const int8_t ROUND_MODES[12] = {MODE_AUTO, MODE_FULL, 0, 1, 2, 3, 4, 5, 6, 7, 8, MODE_REPORT};

static void roundCell(int i, int* x, int* y, int* w, int* h) {
  *w = (W - PAD * 2 - 6) / 2;
  *h = 27;
  *x = PAD + (i % 2) * (*w + 6);
  *y = BODY_Y + 3 + (i / 2) * (*h + 2);
}

static void drawRounds() {
  screen = S_ROUNDS;
  int8_t mode;
  uint16_t done;
  { Lock l; mode = gS.mode; done = gS.doneMask; }
  tft.fillRect(0, BODY_Y, W, BODY_H, C_BG);
  drawHeader("下一則留言的分析模式");
  for (int i = 0; i < 12; i++) {
    int x, y, w, h;
    roundCell(i, &x, &y, &w, &h);
    int8_t m = ROUND_MODES[i];
    String label = m >= 0 ? "R" + String(m) + " " + ROUNDS[m].shortName : modeLabel(m);
    if (m >= 0 && (done & (1 << m))) label += " ✓";
    drawButton(x, y, w, h, label, m == mode);
  }
  drawFooter({"首頁"});
}

// ---------- 快速指令 ----------

static void actionCell(int i, int* x, int* y, int* w, int* h) {
  int half = (W - PAD * 2 - 6) / 2;
  *h = 54;
  *y = BODY_Y + 4 + (i / 2) * (*h + 4);
  if (i == 4) { *x = PAD; *w = W - PAD * 2; *h = 50; return; }
  *x = PAD + (i % 2) * (half + 6);
  *w = half;
}

static void drawActions() {
  screen = S_ACTIONS;
  bool busy;
  int8_t round;
  { Lock l; busy = gS.busy; round = gS.round; }
  tft.fillRect(0, BODY_Y, W, BODY_H, C_BG);
  drawHeader("快速指令", busy ? "顧問回覆中" : "");
  String next = round >= 8 ? String("產出整合報告") : "繼續第 " + String(round + 1) + " 輪";
  const String labels[5] = {next, "請顧問追問我", "整合報告", busy ? "停止回覆" : "（未在回覆）",
                            confirmReset ? "再按一次：清除全部對話" : "新的專案"};
  for (int i = 0; i < 5; i++) {
    int x, y, w, h;
    actionCell(i, &x, &y, &w, &h);
    drawButton(x, y, w, h, labels[i], false, i == 4 ? C_DANGER : C_LINE);
  }
  drawFooter({"首頁"});
}

static void sendPreset(const String& text, int8_t mode) {
  if (storeTurns().empty()) { uiToast("請先用手機留言或貼上訪談資料"); return; }
  String why;
  if (!submitMessage(text, mode, &why)) { uiToast(why); return; }
  readerFollow = true;
  drawReader();
}

static void doAction(int i) {
  bool busy;
  int8_t round;
  { Lock l; busy = gS.busy; round = gS.round; }
  if (i != 4) confirmReset = false;
  switch (i) {
    case 0:
      if (round >= 8) sendPreset("請產出整合報告。", MODE_REPORT);
      else sendPreset("請繼續下一輪。", round + 1);
      break;
    case 1: sendPreset("在繼續之前，請列出你最需要我補充的 3 個問題。", MODE_AUTO); break;
    case 2: sendPreset("請產出整合報告。", MODE_REPORT); break;
    case 3:
      if (busy) { Lock l; gS.stopRequested = true; }
      uiToast(busy ? "正在停止…" : "顧問目前沒有在回覆");
      break;
    case 4:
      if (busy) { uiToast("顧問回覆中，請先停止"); break; }
      if (!confirmReset) { confirmReset = true; drawActions(); break; }
      confirmReset = false;
      storeReset();
      {
        Lock l;
        gS.partial = ""; gS.error = ""; gS.round = -1; gS.doneMask = 0; gS.mode = MODE_AUTO;
        bumpVersion();
      }
      progressSave();
      uiToast("已開始新的專案");
      drawHome();
      break;
  }
}

// ---------- 觸控 ----------

static void handleTap(int x, int y) {
  if (toastUntil) { toastUntil = 0; }
  int f = footerHit(x, y);
  switch (screen) {
    case S_HOME:
      if (f == 0) { readerFollow = true; drawReader(); }
      else if (f == 1) drawRounds();
      else if (f == 2) { confirmReset = false; drawActions(); }
      break;
    case S_READER:
      if (f == 0) readerTurn(-1);
      else if (f == 1) drawHome();
      else if (f == 2) readerTurn(1);
      else if (y > BODY_Y) readerTurn(x < W / 2 ? -1 : 1);  // 點內文左右半邊也能翻頁
      break;
    case S_ROUNDS:
      if (f == 0) { drawHome(); break; }
      for (int i = 0; i < 12; i++) {
        int bx, by, bw, bh;
        roundCell(i, &bx, &by, &bw, &bh);
        if (x >= bx && x < bx + bw && y >= by && y < by + bh) {
          { Lock l; gS.mode = ROUND_MODES[i]; bumpVersion(); }
          progressSave();
          drawRounds();
          break;
        }
      }
      break;
    case S_ACTIONS:
      if (f == 0) { confirmReset = false; drawHome(); break; }
      for (int i = 0; i < 5; i++) {
        int bx, by, bw, bh;
        actionCell(i, &bx, &by, &bw, &bh);
        if (x >= bx && x < bx + bw && y >= by && y < by + bh) { doAction(i); break; }
      }
      break;
    default: break;
  }
}

static void pollTouch() {
  static bool down = false;
  static uint32_t lastTap = 0;
  if (touch.tirqTouched() && touch.touched()) {
    TS_Point p = touch.getPoint();
    if (!down && millis() - lastTap > 180) {
      down = true;
      lastTap = millis();
      int x = constrain(map(p.x, TOUCH_X_MIN, TOUCH_X_MAX, 0, W), 0, W - 1);
      int y = constrain(map(p.y, TOUCH_Y_MIN, TOUCH_Y_MAX, 0, H), 0, H - 1);
      handleTap(x, y);
    }
  } else {
    down = false;
  }
}

// ---------- 對外介面 ----------

void uiBegin() {
  tft.init();
  tft.setRotation(1);
  tft.setTextWrap(false, false);
  tft.fillScreen(C_BG);
  touchSpi.begin(TOUCH_CLK, TOUCH_MISO, TOUCH_MOSI, TOUCH_CS);
  touch.begin(touchSpi);
  touch.setRotation(1);
  if (LittleFS.exists("/" FONT_NAME ".vlw")) {
    tft.loadFont(FONT_NAME, LittleFS);
    fontOk = tft.fontLoaded;
  }
  if (fontOk) {
    lineH = tft.gFont.yAdvance + 1;
    fontSorted = true;
    for (int i = 1; i < tft.gFont.gCount; i++)
      if (tft.gUnicode[i] <= tft.gUnicode[i - 1]) { fontSorted = false; break; }
  } else {
    tft.setTextColor(C_DANGER, C_BG);
    tft.drawString("Font file missing on LittleFS.", PAD, 100, 2);
    tft.drawString("Run: pio run -t uploadfs", PAD, 120, 2);
    delay(4000);
  }
}

void uiShowBoot(const String& line1, const String& line2) {
  screen = S_BOOT;
  tft.fillScreen(C_BG);
  drawCentered("洞察室 UX 顧問", W / 2, 70, C_INK, C_BG);
  tft.fillRect(W / 2 - 40, 70 + lineH + 4, 80, 3, C_MARKER);
  drawCentered(line1, W / 2, 120, C_INK, C_BG);
  drawCentered(line2, W / 2, 120 + lineH + 4, C_MUTED, C_BG);
}

void uiSetupMode(const String& apSsid) {
  screen = S_SETUP;
  apName = apSsid;
  tft.fillScreen(C_BG);
  drawHeader("初次設定");
  drawQr("WIFI:T:nopass;S:" + apSsid + ";;", PAD, BODY_Y + 8, 3);
  int x = 124, y = BODY_Y + 8;
  drawText("1. 手機連上熱點", x, y, C_INK, C_BG);
  drawText(apSsid, x + 16, y + lineH, C_COBALT, C_BG);
  drawText("2. 開啟網址", x, y + lineH * 2 + 6, C_INK, C_BG);
  drawText("192.168.4.1", x + 16, y + lineH * 3 + 6, C_COBALT, C_BG);
  drawText("3. 填入 Wi-Fi 與", x, y + lineH * 4 + 12, C_INK, C_BG);
  drawText("   Claude API 金鑰", x, y + lineH * 5 + 12, C_INK, C_BG);
  drawText("儲存後裝置會自動重新開機。", PAD, H - lineH - 12, C_MUTED, C_BG);
}

void uiNetworkReady(const String& url) {
  homeUrl = url;
  drawHome();
}

void uiToast(const String& msg) {
  toastMsg = msg;
  toastUntil = millis() + 2500;
  int y = H - FOOTER_H - lineH - 12;
  tft.fillRoundRect(PAD, y, W - PAD * 2, lineH + 8, 6, C_INK);
  drawCentered(msg, W / 2, y + 4, C_SHEET, C_INK);
}

static void redrawCurrent() {
  switch (screen) {
    case S_HOME: drawHome(); break;
    case S_READER: drawReader(); break;
    case S_ROUNDS: drawRounds(); break;
    case S_ACTIONS: drawActions(); break;
    default: break;
  }
}

void uiLoop() {
  if (screen == S_BOOT || screen == S_SETUP) return;
  pollTouch();
  if (toastUntil && millis() > toastUntil) {
    toastUntil = 0;
    redrawCurrent();
    return;
  }
  uint32_t ver;
  bool busy;
  { Lock l; ver = gS.ver; busy = gS.busy; }
  static uint32_t lastHome = 0;
  if (screen == S_HOME && (ver != drawnVer || (busy && millis() - lastHome > 500)) && millis() - lastHome > 300) {
    drawnVer = ver;
    lastHome = millis();
    drawHomeStatus();
  } else if (screen == S_READER && ver != drawnVer && millis() - readerUpdatedAt > 700) {
    drawnVer = ver;
    readerUpdatedAt = millis();
    int before = readerPage;
    readerRebuild();
    if (readerText.isEmpty()) return;
    readerDrawHeader();
    readerDrawRows(readerPage != before);
  } else if (screen == S_ACTIONS && ver != drawnVer) {
    drawnVer = ver;
    drawActions();
  }
}
