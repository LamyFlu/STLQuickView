# STL Quick View

[English](#english) | [English user guide](docs/GUIDE.en-US.md)

輕巧、開啟快速的 Windows 3D 模型檢視器，支援 STL、3MF、OBJ 和 PLY。安裝後，檔案總管也能直接預覽模型並顯示縮圖，不必另外開啟切片軟體。

適用於 Windows 10（1607 以上）與 Windows 11 x64，介面提供繁體中文與英文。

**[下載最新正式版](https://github.com/LamyFlu/STLQuickView/releases/latest)**：下載 MSI 後雙擊安裝即可。想先試用新介面，可下載 **[2.0.0 Beta](https://github.com/LamyFlu/STLQuickView/releases/tag/v2.0.0-beta)**。

![STL Quick View 2.0.0 Beta 深色主題](docs/images/viewer-dark.png)

## 主要功能

- **快速檢視模型**：拖入檔案或按 `Ctrl+O` 開啟。多物件的檔案可在左側清單逐一查看，底部會顯示尺寸與三角面數。
- **模型顏色**：可顯示 Bambu Studio、OrcaSlicer 與 PrusaSlicer 的耗材分配和塗色，也支援 STL、OBJ、PLY 內含的顏色。顏色在按下「載入顏色」時才讀取，開檔更快；也可在設定中指定哪些格式自動載入。
- **類似 Cura 的透視效果**：預設使用透視投影，按 `P` 可切換回正交投影。
- **介面主題**（2.0 Beta）：自動（跟隨系統）、深色、淺色與自訂背景，切換時不會改變模型顏色。
- **檔案總管預覽與縮圖**：按 `Alt+P` 開啟預覽窗格即可看到模型；3MF 會優先使用切片軟體存入的盤面圖片當作縮圖。
- **大型檔案**：最多可開啟 3,000 萬個三角面的模型，載入前會提醒預估的記憶體用量。

![淺色主題與物件清單](docs/images/viewer-light.png)

![檔案總管縮圖與預覽窗格](docs/images/explorer-preview.png)

## 操作方式

| 操作 | 方式 |
| --- | --- |
| 旋轉 | 按住左鍵拖曳 |
| 平移 | 按住右鍵或中鍵拖曳 |
| 縮放 | 滾輪 |
| 切換視角 | 點右上角的視角立方體 |
| 重設視角 | `Home` 或在模型上按兩下 |
| 座標軸／格線／透視 | `A`／`G`／`P` |

介面主題、模型色、尺寸單位、語言與繪圖引擎可在「設定」中調整。完整說明見 [使用說明](docs/GUIDE.zh-TW.md)。

## 安裝

安裝程式第一頁可選擇中文或英文。首次安裝時可選擇：

- **只為我安裝**：不需要系統管理員權限。
- **為所有使用者安裝**：需要系統管理員權限，安裝到 `C:\Program Files`。

之後有新版時直接執行新的 MSI 即可更新，安裝程式會自動關閉正在使用中的檢視器與預覽。若想讓雙擊 STL 時用本程式開啟，可在安裝完成頁按「開啟預設應用程式設定」。

移除請到 Windows「設定 → 應用程式 → 已安裝的應用程式」。

## 自行建置

需要 Visual Studio C++ Build Tools 與 Windows SDK。在原始碼目錄執行 `.\build.ps1`，成品會輸出到 `dist`。若要建置 MSI，另外安裝 WiX Toolset 7 後執行 `.\build-msi.ps1`。

## English

STL Quick View is a lightweight, fast 3D model viewer for Windows 10 (1607 or later) and Windows 11 x64. It opens STL, 3MF, OBJ and PLY files and adds model previews and thumbnails to File Explorer.

The app and the installer are available in English and Traditional Chinese. The language follows your Windows display language, and you can change it in Settings.

- **[Download the latest release](https://github.com/LamyFlu/STLQuickView/releases/latest)** and run the MSI. To try the new interface, download **[2.0.0 Beta](https://github.com/LamyFlu/STLQuickView/releases/tag/v2.0.0-beta)**.
- Drag a file into the window or press `Ctrl+O`. Left-drag to rotate, right- or middle-drag to pan, and scroll to zoom.
- Shows filament and paint colors from Bambu Studio, OrcaSlicer and PrusaSlicer 3MF files, and colors stored in STL, OBJ and PLY files.
- In File Explorer, press `Alt+P` to open the preview pane.

See the [English user guide](docs/GUIDE.en-US.md) for details.

## 授權

本專案採用 [MIT 授權](LICENSE)，第三方元件的授權見 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
