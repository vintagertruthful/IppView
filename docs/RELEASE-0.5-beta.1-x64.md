# IppView 0.5 Beta · Windows x64

IppView 是一款免费开源的 Windows 图片查看器。这一版可以并排放大两张照片检查对焦，直接在压缩包里连续读漫画，也能把刚截的图粘进来，圈出重点再复制回聊天窗口。

**Win11 绿色版约 9.16 MiB，完整解压后约 18.06 MiB。** 图片解码、编辑和二维码扫描都已内置，离线 OCR 可选装。

## 先选对下载包

| 系统 | 安装版，需管理员权限 | 绿色版，解压即用 |
| --- | --- | --- |
| Windows 11 x64 | `IppView-0.5-beta.1-Win11-setup-x64.exe` | `IppView-0.5-beta.1-Win11-portable-x64.zip` |
| Windows 10 x64 | `IppView-0.5-beta.1-Win10-setup-x64.exe` | `IppView-0.5-beta.1-Win10-portable-x64.zip` |

**安装版**默认安装到 `Program Files\IppView-Win11` 或 `Program Files\IppView-Win10`，建立开始菜单快捷方式，可从系统「已安装的应用」卸载。使用过旧 NSIS 安装版的用户，请先卸载旧版。请勿将安装版和绿色版放在同一目录。

选好目录后，向导会显示**关联图片格式**。首次默认选中 24 种常用扩展名，另外 62 种可按需选择。四组共 86 项，支持全选、全不选和恢复常用。选中的格式会将 IppView 加入「打开方式」。要让双击图片直接打开 IppView，请在完成页勾选打开 Windows「默认应用」，再由你确认。覆盖安装时沿用上次安装选择。

**绿色版**请把 ZIP 完整解压到可写目录，保留 `codecs`、`licenses` 和 `portable.flag`，双击 `ippview.exe`。升级时建议先解压到新目录。GitHub 自动生成的 `Source code` 用于查看源码。

安装器未做代码签名。可通过 PowerShell 的 `Get-FileHash` 对照随附的 `SHA256SUMS.txt` 核对下载文件。

## 这版值得试的功能

- **大图与矢量图**　先显示适合窗口的预览，再按格式补充可见区域的细节。SVG 和 SVGZ 跟随缩放重新绘制，导航器可以直接拖到目标位置。
- **手机与相机照片**　内置 [IppStill](https://github.com/vintagertruthful/IppStill)，可直接打开兼容的 HEIC、HEIF、HIF 和 AVIF。RAW 默认先显示相机预览，也可请求 LibRaw 完整解码。
- **对比与挑图**　按 `Ctrl + Shift + A` 固定参考图，翻到另一张后按 `Shift + A` 并排对比。按 `M` 标记，按 `Shift + M` 只看已选。
- **漫画与长截图**　直接打开 ZIP、RAR、7z、TAR、CBZ、CBR 和 CB7。右键「查看与变换 → 条漫连续阅读」可把兼容页面接起来。阅读进度可选保存在本机。
- **编辑与压缩**　支持裁剪、翻转、画笔、文字、箭头、马赛克和吸管取色。按大小压缩会保留原文件，另存为有损 JPEG。透明区域会填白。
- **识图**　二维码扫描已内置。对大图里较小或较密的二维码，主动点击扫描时会用更清晰的图像补扫。文字识别由独立的 IppOCR 在本机完成。

## 可选安装离线 OCR

打开「设置 → 高级与扩展 → 离线 OCR → 配置」，下载 [IppOCR x64 便携包](https://github.com/vintagertruthful/IppOCR/releases/tag/v0.1.0)。点「选择 ZIP 或程序…」选中 `IppOCR-x64.zip`，再点「安装并保存」。程序会在 IppView 目录下建立 `OCR` 文件夹。如果安装目录不可写，请把组件解压到个人可写目录，再选择其中的 `IppOCR.exe`。只用二维码扫描可以跳过这一步。

## 试用前请留意

- 两版已在 Windows 11 上用隔离安装器验证格式选择、安装与卸载。原生 Windows 10 和管理员权限下的全机安装流程尚待实机验证。
- **HDR 直显**需要 Windows 11、支持 HDR 的显示器和已开启的系统 HDR。兼容图片默认先以 SDR 显示，点「HDR」后按住 `H` 可临时对照 SDR。
- **实况图播放**处于测试阶段。部分文件只有画面，没有声音。部分特殊 HEIF 文件仍需系统扩展。
- **RAW 和设计文件**受机型、压缩方式及文件内容影响。部分 RAW 只能读到预览，部分 PSD、PSB 只能显示单个图层或缩略图。可以右键查看「图片信息」确认实际来源。
- **双图对比**目前支持单页 SDR 静图。条漫连续阅读需要至少两张可读取的静态 JPEG、PNG、WebP 或 AVIF。

[查看图文介绍与快捷键](https://github.com/vintagertruthful/IppView#readme) · [反馈问题](https://github.com/vintagertruthful/IppView/issues)

反馈时请附 Windows 版本、下载的包名、操作步骤和实际表现。如果只有某一张图片出错，附上「图片信息」里的解码器、实际分辨率和可公开的脱敏样例，会更容易复现。
