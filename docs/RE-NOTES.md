# 逆向筆記：KeyLab Essential mk3 韌體 1.2.1

這份筆記記錄 KLX 用到的每個位址是怎麼找到的，方便日後官方出新版時重新移植。

## 韌體封裝（.kle3）

- `.kle3` 是一個不壓縮的 ZIP，內含 `info.json` 和 3 個 `.bin`（49／61／88 鍵）。
- `info.json`：`"method": "dfu"`，USB VID `0x1C75`，PID 588／652／716。
- `.bin` 的結構是 64 byte 標頭加上程式本體。三個型號的程式本體完全相同（SHA-256 `c0830432…4927f9`）。

| 標頭位移 | 內容 | 說明 |
|---|---|---|
| 0x00 | `75 1C` | VID |
| 0x02 | `4C 02` 等 | PID |
| 0x06 | u32 LE `0x0002F344` | 程式本體長度（KLX 會改這個值） |
| 0x0A | `D9 01` | 意義不明，KLX 不改動。常見的 CRC16 和各種加總都試過，對不上。 |
| 0x0C | `0x08007800` | 載入位址 |
| 0x10 | `0x0803FFF7` | 應用程式區上限 |
| 0x3F | 1 byte | 標頭校驗碼：64 個 byte 加總後模 256 等於 0（KLX 會重算） |

## 記憶體配置

- Bootloader 在 0x08000000–0x080077FF，更新檔不會碰到這段。
- 應用程式從 0x08007800 到 0x08036B44。
- 原廠的設定存放區（由 `0x080163AC` 和 `0x08032C80` 的表格得知）：
  - 0x0803C800–0x0803DFFF：User 1–6 預設，每個 1KB
  - 0x0803E000、0x0803E800：其他狀態
  - 0x0803F000：出廠資料，USB 序號字串在 0x0803F010
- **0x0803C000（第 120 頁）原廠沒有使用**，KLX 用它來存規則。
- RAM：`.data` 0x20000004–0x2000166C，`.bss` 到 0x2000D208，後面是 heap（`_sbrk` 在 0x0800856C）。stack 頂端是 0x20024000，大小 4KB（`StackWatch<4096>`）。
  - KLX 把 `_sbrk` 的保留值從 0x400 改成 0x4000，heap 上限因此降到 0x20020000，KLX 使用 0x20020000–0x20021DDC。

## MIDI 輸出路由

`0x0800C010` 是 MIDI 子系統的初始化函式。它在 RAM 的 0x20002CDC 建立 7 個 `{object, push()}` 項目：

| # | 物件 | push 函式 | 意義 |
|---|---|---|---|
| 0 | 0x20003EF0 | 0x0800BB89 | DIN 輸出（UART） |
| 1 | 0x20005EFC | 0x0800B8E1 | USB cable 0「MIDI」 |
| 2 | 0x20003DC8 | 0x0800B92D | USB cable 2「MCU/HUI」（DAW 模式專用佇列） |
| 3 | 0x20005F1C | 0x0800B8E1 | USB cable 3「ALV」 |
| 4 | 0x20003FC8 | 0x0800BA63 | Arturia SysEx 佇列 |
| 5 | 0x20005FD4 | 0x0800B979 | 16 byte 結構化訊息 |
| 6 | 0x20003DA8 | 0x0800B8E1 | USB cable 2（一般佇列） |

`0x0800BF8C send(router, msg, mask)` 依遮罩分派：bit0 送到 #0、bit1 送到 #1、bit3 送到 #6、bit4 送到 #3。DAW 模式的程式直接呼叫 #2。

這些函式指標是 init 從自己的 literal pool 載入的（0x0800C25C、0x0800C260、0x0800C268），**改這三個常數就能攔截所有通道訊息，不需要改任何指令**。

## USB 輸出

- `0x0800E69E` 是 USB MIDI 的送出排程，由計時器中斷呼叫。它輪流檢查 6 個串流，透過 vtable 呼叫 `isEmpty()` 和 `read()`，再用 `0x08011D1C`（`HAL_PCD_EP_Transmit`）送出。
- cable 0、3 以及 #6 這三個串流共用 vtable 0x080304E8：`[1]=read 0x0800BB1D`、`[2]=isEmpty 0x0800BA0D`。串流物件的 +0x18 存放 cable 編號。
- 原廠的 3 byte 佇列只能產生通道訊息的封包（F0 會被當成 CIN 0xF 單一 byte 送出），所以 KLX 自己建立 FIFO，直接產生正確的 USB-MIDI SysEx 封包（CIN 4–7）。

## USB 輸入

`0x0800FAC8` 是 USB DataOut callback（中斷內執行），它呼叫 `0x0800BEAC`，再由 `BL 0x0800C3C8`（在 0x0800BEB4）把封包依 cable 分到 4 個 1KB 環形緩衝區。KLX 把這個 BL 換成 `klx_usb_rx`：cable 0 上屬於自己的 SysEx（`F0 7D 4B 4C …`）會被取走，其餘原封不動交給原廠的程式。

## 其他

- 控制元件 ID 對照表在 `0x08028014`（switch 0..0x57）。例如 Play=0x4B、Stop=0x4A、Rec=0x4C、Loop=0x46。
- DAW 模式 MCU 音符表在 0x08035210：`59 56 5B 5C 5D 5E 5F 50 51 52 57 2E 2F 62 63`。
- Flash 驅動的包裝函式：unlock 0x0800E858、lock 0x0800E866、getPage 0x0800E880、erase 0x0800E914、program 0x0800E944；驅動物件在 0x20007D3C。
- Reset_Handler 在 0x08008DEE 執行 `BL __libc_init_array`，KLX 把它換成 `BL klx_init`，`klx_init` 做完自己的初始化後會再呼叫原本的函式。
