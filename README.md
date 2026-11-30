# KLX：KeyLab Essential mk3 自訂韌體擴充

這是給 Arturia KeyLab Essential mk3（49／61／88）用的非官方韌體擴充，以官方韌體 1.2.1 為基礎。它讓鍵盤在送出 MIDI 之前先經過一組你自訂的轉換規則，規則可以用網頁（WebMIDI）即時編輯，也可以存進鍵盤，斷電後仍然有效。

可以做到的事：

- DAW 模式的 Play／Stop／Rec／Loop／Rewind／Forward 鍵改送 **MMC**（例如控制 Yamaha SEQTRAK），或改送 MIDI Start／Stop／Continue。
- 任何按鈕、打擊墊、旋鈕、推桿送出的訊息，都可以換成（或加送）**任意 MIDI 位元組，包含 SysEx**，而且能把原本的值、CC 編號、頻道代入 SysEx 裡。
- 指定送到 USB 的「MIDI」、「MCU/HUI」、「ALV」埠，或 5-pin DIN，可以複選。
- 擋掉不想要的訊息。

> ⚠️ **這份韌體沒有在實機上測試過。** 所有測試都是在模擬器上，用原廠韌體的程式碼實際執行。刷機前請先讀完下面的「風險與救援」。

## 檔案

| 路徑 | 內容 |
|---|---|
| `webapp/index.html` | 一頁式網頁工具：產生韌體、編輯規則、監看 MIDI（用 Chrome／Edge 直接打開） |
| `firmware/src/klx.c` | 擴充程式本體（C，約 3KB） |
| `firmware/src/fw121.h` | 官方 1.2.1 內各個切入點的位址 |
| `firmware/patch_kle3.py` | 用 Python 從官方 `.kle3` 產生 KLX 版 |
| `firmware/test/` | Unicorn 模擬測試（37 項）和瀏覽器端對端測試（19 項） |
| `docs/RE-NOTES.md` | 逆向筆記：每個位址是怎麼找到的 |

## 線上版網頁

存放庫啟用 GitHub Pages 後，網頁工具會自動發布到 `https://ghjob360-tmp.github.io/keylab_essential_61_mk3_cfw/`。`webapp/index.html` 每次推送到 `main` 都會自動更新（見 `.github/workflows/pages.yml`）。

第一次要手動開啟：到 Settings → Pages，把 Source 設成「GitHub Actions」。

## 使用方式

### 1. 產生韌體

1. 從 Arturia 官網下載 KeyLab Essential mk3 韌體 **1.2.1**（`Keylab_Essential_3__1_2_1.kle3`）。
2. 用 Chrome 或 Edge 打開 `webapp/index.html`，切到「韌體」頁，選擇剛下載的檔案，按「產生韌體」。
   - 網頁會先檢查 SHA-256，確認是未修改的官方 1.2.1，才會進行修改。檔案完全在瀏覽器裡處理，不會上傳。
   - 也可以用命令列：`python3 firmware/patch_kle3.py Keylab_Essential_3__1_2_1.kle3`

### 2. 刷入

1. 先在 MIDI Control Center 匯出 User 1–6 預設做備份。
2. 在 MIDI Control Center 選擇從檔案更新韌體，選 `…_klx.kle3`。
3. 更新完成後打開網頁按「連線」。右上角出現 `KLX 1.0.0` 就代表成功了。

### 3. 設定 SEQTRAK 運送鍵

1. 鍵盤切到 DAW 模式，DAW 協定選 MCU。
2. 在網頁的「規則」頁，從「加入範本」選「SEQTRAK：DAW 模式運送鍵 → MMC」。
3. 按「寫入並套用」，試試看有沒有作用；確認沒問題再按「儲存到鍵盤」。
4. 也可以在「裝置」頁的「直接送出測試」先送一個 MMC，確認 SEQTRAK 有沒有反應。

注意：SEQTRAK 和 KeyLab 都是 USB 裝置，兩台不能直接用 USB 線對接，中間需要一台 USB host（電腦、iPad，或 USB MIDI host 盒）。KLX 可以同時把訊息送到 DIN 輸出，如果你的路由有經過 DIN 也能用。

### 規則怎麼寫

每條規則的組成：

- **來源埠**：原本的訊息要從哪個埠送出。
- **比對條件**：訊息類型、頻道、Data 1、Data 2。
- **輸出位元組**：十六進位，可以包含好幾則訊息。代換字有 `v`（值）、`d1`、`ch`、`st`。
- **送到**：要送到哪些埠。
- **選項**：「同時送出原訊息」、「到此為止」。

按「學習」後在鍵盤上動一下控制器，網頁會自動填好來源埠和比對條件。

## 架構

KLX 對原廠程式只動了 **8 個地方**，其餘位元組都和官方韌體相同（測試有逐位元組比對）：

1. MIDI 輸出路由的 3 個函式指標（初始化程式的 literal pool）→ 換成 KLX 的包裝函式，用來比對規則。
2. USB 輸出串流 vtable 的 `read()` 和 `isEmpty()` → 換成 KLX 版本，讓 KLX 能插入自己的 USB-MIDI 封包（正確的 SysEx 封包格式）。
3. USB 接收路徑上的 1 個 `BL` → 換成 KLX 版本，接收設定用的 SysEx，其他訊息原封不動往下傳。
4. Reset_Handler 裡的 1 個 `BL` → 換成 `klx_init`，它做完自己的初始化後會再呼叫原本的函式。
5. `_sbrk` 的 1 個常數 → heap 上限降到 0x20020000，讓出 8KB RAM 給 KLX。

擴充程式放在 0x08036C00（原廠程式結束之後），規則存在 flash 0x0803C000（2KB，原廠沒有使用）。還沒設定任何規則時，行為和原廠韌體相同。

### SysEx 設定協定

格式是 `F0 7D 4B 4C <cmd> <data…> F7`。`7D` 是保留給非商業用途的製造商 ID。只在 cable 0（鍵盤的「MIDI」埠）接收。

| cmd | 功能 | 回覆 |
|---|---|---|
| `01` | HELLO | `41` 版本(3)、規則上限、規則大小、設定大小(2)、flags、規則數、bypass、比對次數(3)、flash 是否有效 |
| `02 i` | 讀取第 i 段（共 32 段，每段 64 byte） | `42 i 狀態 + 128 個 nibble` |
| `03 i + 128 nibble` | 寫入暫存區第 i 段 | `43 i 狀態` |
| `04` | 驗證暫存區後套用到 RAM | `44 狀態` |
| `05` | 把目前生效的設定寫入 flash | `45 狀態` |
| `06 0/1` | 暫停／恢復所有規則 | `46 狀態` |
| `07 dst + nibble` | 立刻送出指定位元組 | `47 狀態` |
| `08` | 把生效中的設定複製回暫存區 | `48 狀態` |

狀態碼：0 成功、1 參數錯誤、2 設定校驗失敗、3 flash 忙碌、4 flash 寫入失敗。

設定是 2048 byte：16 byte 標頭（`KLX1`、版本、規則數、flags、sum16），後面是 31 條規則，每條 64 byte（12 byte 比對與路由資料 + 52 byte 輸出範本）。

## 風險與救援

- **Bootloader 不會被修改。** 更新檔只寫 0x08007800 之後的區域。
- **如果新韌體開機就當掉，MIDI Control Center 無法自動讓它進入更新模式**。這時要手動進入 bootloader。根據 Arturia 支援文件，KeyLab Essential mk3 的方法是開機時按住螢幕下方的情境按鈕 **3 和 4**，進入後所有 LED 和螢幕都會熄滅。接著用 MIDI Control Center 刷回官方 1.2.1。這個按鍵組合我沒能直接開啟 Arturia 的頁面核對，請在刷機前自己確認。
- 標頭 0x0A 那個 16-bit 欄位的意義不明，KLX 沒有改動它。如果 bootloader 會用它來驗證程式本體，MIDI Control Center 會拒絕更新（只是更新失敗，不會寫入）。論壇上有人刷入修改過的韌體成功，所以這種情況的可能性不高，但沒有辦法排除。
- 規則存放的 flash 分頁是獨立的。之後刷回官方韌體不會影響原廠的使用者預設。
- KLX 在 USB 和計時器中斷裡會多用大約 500 byte stack（模擬實測），原廠設定的 stack 是 4KB。
- 儲存到 flash 時會暫停大約 50ms（擦除加寫入 2KB），只在你按「儲存」時發生。

## 開發

需要 `arm-none-eabi-gcc`、Python 3（`capstone`、`unicorn`），以及 Node.js 加 Playwright（跑瀏覽器測試用）。

```bash
cd firmware
./run_tests.sh /path/to/Keylab_Essential_3__1_2_1.kle3
```

這個指令會依序編譯、修改、重新產生網頁，然後跑 37 項模擬測試和 19 項瀏覽器端對端測試。瀏覽器測試會把網頁的 WebMIDI 接到模擬器裡執行中的修改版韌體。
