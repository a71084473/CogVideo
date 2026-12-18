// 對話記錄：每則留言／回覆是 LittleFS 上的一個檔案（/hist/00012.u、/hist/00013.a）。
// 只在主迴圈（且顧問不忙時）新增或刪除，Claude 工作送出請求時只讀不寫。
#include <LittleFS.h>
#include <algorithm>
#include "app.h"
#include "config.h"

static std::vector<Turn> turns;
static uint16_t nextId = 0;
static const char* DIR = "/hist";

const std::vector<Turn>& storeTurns() { return turns; }

String storePath(const Turn& t) {
  char buf[24];
  snprintf(buf, sizeof buf, "%s/%05u.%c", DIR, t.id, t.role);
  return buf;
}

String storeTmpPath() { return String(DIR) + "/upload.tmp"; }

void storeBegin() {
  if (!LittleFS.exists(DIR)) LittleFS.mkdir(DIR);
  turns.clear();
  File dir = LittleFS.open(DIR);
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    String name = f.name();  // 例如 00012.u
    int dot = name.lastIndexOf('.');
    if (dot == 5 && (name[6] == 'u' || name[6] == 'a')) {
      turns.push_back({(uint16_t)name.substring(0, 5).toInt(), name[6], (uint32_t)f.size()});
    }
  }
  std::sort(turns.begin(), turns.end(), [](const Turn& a, const Turn& b) { return a.id < b.id; });
  nextId = turns.empty() ? 0 : turns.back().id + 1;
  LittleFS.remove(storeTmpPath());
}

static bool addFile(char role, const String& tmp) {
  Turn t{nextId, role, 0};
  if (!LittleFS.rename(tmp, storePath(t))) return false;
  File f = LittleFS.open(storePath(t));
  t.size = f.size();
  f.close();
  turns.push_back(t);
  nextId++;
  return true;
}

bool storeAddText(char role, const String& text) {
  String tmp = String(DIR) + "/write.tmp";
  File f = LittleFS.open(tmp, "w");
  if (!f) return false;
  size_t n = f.print(text);
  f.close();
  if (n != text.length()) { LittleFS.remove(tmp); return false; }
  return addFile(role, tmp);
}

bool storeCommitTmp() { return addFile('u', storeTmpPath()); }

void storeTrim() {
  // 第 1 則通常是訪談資料本身，永遠保留；從第 2 則開始捨棄最舊的
  auto total = [] { uint32_t s = 0; for (auto& t : turns) s += t.size; return s; };
  while (turns.size() > 3 && total() > HISTORY_MAX_BYTES) {
    LittleFS.remove(storePath(turns[1]));
    turns.erase(turns.begin() + 1);
  }
}

void storeReset() {
  for (auto& t : turns) LittleFS.remove(storePath(t));
  turns.clear();
  nextId = 0;
}

size_t storeModePrefixLen(File& f) {
  // 使用者留言以「（模式：…）\n\n」開頭，顯示時要拿掉
  static const char HEAD[] = "（模式：";
  static const char TAIL[] = "）\n\n";
  char buf[320];
  size_t n = f.read((uint8_t*)buf, sizeof buf - 1);
  f.seek(0);
  buf[n] = 0;
  if (strncmp(buf, HEAD, strlen(HEAD)) != 0) return 0;
  char* end = strstr(buf, TAIL);
  return end ? (end - buf) + strlen(TAIL) : 0;
}

String storeReadTurn(const Turn& t, size_t maxBytes) {
  File f = LittleFS.open(storePath(t));
  if (!f) return "";
  size_t skip = t.role == 'u' ? storeModePrefixLen(f) : 0;
  f.seek(skip);
  size_t n = std::min((size_t)f.size() - skip, maxBytes);
  String s;
  s.reserve(n);
  char buf[256];
  while (n > 0) {
    size_t r = f.read((uint8_t*)buf, std::min(n, sizeof buf));
    if (r == 0) break;
    s.concat(buf, r);
    n -= r;
  }
  return s;
}
