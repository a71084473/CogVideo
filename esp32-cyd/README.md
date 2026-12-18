# 洞察室 UX 顧問 · ESP32-2432S028 版

把「洞察室 UX 顧問」放進 ESP32-2432S028（俗稱 Cheap Yellow Display，2.8 吋 320×240 觸控螢幕）。
裝置直接連 Claude API，用「訪談到策略：八輪分析法」回覆留言：

- **手機留言**：螢幕首頁有 QR 碼，手機掃描後開啟裝置提供的對話頁，可貼上或上傳訪談逐字稿（.txt / .md / .csv）。
- **螢幕閱讀**：顧問的回覆會即時串流到 2.8 吋螢幕，以繁體中文逐頁顯示；點左右半邊或下方按鈕翻頁。
- **分析輪次**：在螢幕上指定下一則留言要跑哪一輪（R0–R8、全流程、整合報告），進度格會標出做完的輪次。
- **快速指令**：不用手機也能「繼續下一輪」「請顧問追問我」「整合報告」「停止回覆」「新的專案」。
- **對話記錄**存在裝置的快閃記憶體，斷電後還在。

## 需要的東西

- ESP32-2432S028（ILI9341 版本；ST7789 版本見下方「常見問題」）
- Micro-USB 線
- 電腦裝好 [VS Code + PlatformIO](https://platformio.org/install/ide?install=vscode)，或命令列 `pip install platformio`
- Claude API 金鑰（到 platform.claude.com 的 API Keys 頁面建立）

## 燒錄

```bash
cd esp32-cyd
pio run -t upload        # 燒錄韌體
pio run -t uploadfs      # 燒錄字型與網頁（data/ 資料夾），第一次一定要做
pio device monitor       # 看序列埠訊息（選用）
```

VS Code 裡對應的是 PlatformIO 側欄的 **Upload** 與 **Upload Filesystem Image**。
`uploadfs` 會清掉裝置上的對話記錄，之後只更新韌體時用 `upload` 就好。

## 第一次設定

1. 裝置開機後連不上 Wi-Fi，會開出熱點 **InsightRoom-Setup**，螢幕上有加入熱點的 QR 碼。
2. 手機連上熱點，開啟 `http://192.168.4.1`。
3. 填入家裡的 Wi-Fi 名稱、密碼與 Claude API 金鑰，按「儲存並重新開機」。
4. 裝置連上 Wi-Fi 後，首頁會顯示網址與 QR 碼。手機（同一個 Wi-Fi）掃描即可開始留言。

也可以把 `include/secrets.example.h` 複製成 `include/secrets.h` 填好再燒錄，就不用走熱點。
之後要換金鑰或模型，按手機對話頁右上角的「設定」。

## 使用方式

1. 手機貼上訪談逐字稿與研究目標，送出。
2. 顧問依技能規則先做「顧問初談」或第 0 輪，每輪做完會停下來等你確認。
3. 回覆會同時出現在手機和螢幕上。按「繼續下一輪」往下推進，或點左欄／螢幕「分析輪次」指定某一輪。
4. 做完幾輪後可以按「整合報告」，顧問會用 Markdown 整理成完整報告（在手機上閱讀最清楚）。

## 設計重點

| 項目 | 做法 |
| --- | --- |
| 模型 | 預設 `claude-opus-5-5`，effort `medium`，可在設定中更換 |
| 串流 | 使用 SSE 串流，回覆邊寫邊顯示；一次留言最長等候 2 分鐘無資料才放棄 |
| 成本 | 系統提示（八輪方法論）與對話歷史都設了 prompt caching，連續留言時大部分輸入以快取價計費 |
| 拒答 | 啟用 `fallbacks: "default"`（server-side fallback beta），被安全分類器擋下時由伺服器自動改用備援模型 |
| 記憶體 | 沒有 PSRAM，所以請求內容直接從 LittleFS 串流寫進 TLS 連線；單則回覆在 RAM 中最多 24 KB |
| 歷史 | 對話記錄上限約 400 KB，超過時保留第 1 則（通常是訪談資料），從第 2 則開始捨棄最舊的 |
| TLS | 以 7 張常見根憑證驗證 api.anthropic.com，開機時先用 NTP 對時 |
| 字型 | `data/tc16.vlw`：文泉驛正黑 16px，收錄 Big5 常用字 5401 字與常用符號（共 6104 字）|

## 常見問題

**觸控位置對不準**：調整 `src/config.h` 的 `TOUCH_X_MIN/MAX`、`TOUCH_Y_MIN/MAX`。
**畫面顏色反相或全白**：有些批次的 CYD 用 ST7789。把 `platformio.ini` 的 `-DILI9341_2_DRIVER=1` 換成 `-DST7789_DRIVER=1`，必要時加 `-DTFT_INVERSION_ON=1`。
**螢幕顯示 “Font file missing”**：還沒執行 `pio run -t uploadfs`。
**「無法連線到 Claude」**：確認 Wi-Fi 能上網、時間同步成功（開機畫面「同步時間」那一步）。
**「API 金鑰無效」**：到手機頁的「設定」重新輸入。
**罕見字顯示成方框**：字型只收 Big5 常用字。要更多字，可改 `tools/make_vlw.py` 的字集後重新產生：

```bash
python3 tools/make_vlw.py --font /path/to/wqy-zenhei.ttc --size 16 --out data/tc16.vlw
pio run -t uploadfs
```

字型檔約 1.7 MB；LittleFS 分區 2.6 MB（見 `partitions.csv`），加字時注意留空間給對話記錄。

## 安全提醒

- API 金鑰存在裝置的 NVS 中，網頁永遠不會回傳金鑰本身。
- 對話頁沒有登入機制：**同一個 Wi-Fi 裡的任何人都能留言並花用你的 API 額度**。請只在家用或可信任的網路使用。
- 每則留言都會把整段對話送到 Anthropic API。

## 檔案

```
esp32-cyd/
├── platformio.ini        板子、函式庫、TFT_eSPI 腳位設定
├── partitions.csv        1.31 MB 韌體 + 2.6 MB LittleFS
├── src/
│   ├── main.cpp          開機流程、Wi-Fi、設定熱點
│   ├── claude.cpp        Claude Messages API 串流請求
│   ├── ui.cpp            觸控螢幕介面、繁中斷行、Markdown 轉純文字
│   ├── web.cpp           手機對話頁的 API 與設定頁
│   ├── store.cpp         對話記錄（LittleFS）
│   ├── modes.cpp         分析模式、設定（NVS）
│   ├── method_prompt.h   八輪分析法系統提示（與 ux-consultant/index.html 同源）
│   └── ca_roots.h        TLS 根憑證
├── data/
│   ├── index.html        手機對話頁
│   └── tc16.vlw          繁中字型
└── tools/make_vlw.py     字型產生器
```

字型取自文泉驛正黑（GPL v2，附字型嵌入例外條款）。
